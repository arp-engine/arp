# PhysicsWorld 3D

1. 冷加载阶段先用 InternalAssetPackageReader::load 载入整个 .arpkg 目录，按 UUID 查询 Ready 的 TerrainAssetResource。使用 bounds 的中心点和 sample 的状态；非 Ready 不得按高度零处理。项目只用高度场，不把植被、材质或可见网格当作碰撞体。
2. 用 physicsGridResolution() 读取方形物理网格分辨率，取较长轴格点数；示例预算 256×256 个 float、8 个刚体、32 对候选、16 个接触约束。超限报 ARP-DROP-GRID-BUDGET。createPhysicsWorld 失败报 ARP-DROP-BACKEND，init 失败报 ARP-DROP-INIT，不能用手算位置代替。
3. 世界必须比 TerrainPhysicsBinding 活得更久。绑定 asset.snapshotSurface() 得到的有代际快照，使用资源显式边界。仅在模拟和查询之外 bind、clear。一个世界只有一个地形槽；若报 ARP-DROP-BIND，检查原始诊断中是否有所有权冲突、代际与范围不符或原生构建失败。替换失败不得丢弃当前有效碰撞体。
4. 示例从中心点上方 1 到 4 米沿 -Y 发出仅限 Static 层的射线，确认命中地形句柄。raycast 返回 false 时必须检查 lastDiagnostic()，Code::None 才表示没有命中。地形碰撞体可量化高度，0.002 米是 Ridge 回归的比较容差，不是预设的通用高度修正。
5. 创建半径 0.2 米的动态球，监听 ContactBegin 且 other 等于地形句柄。回调可能在物理线程上，只置原子标志，不修改世界。用 1/60 秒步进，最多 120 步，读取第一次接触时的位置。ARP-DROP-NO-CONTACT 检查碰撞层、初始高度和步进预算；ballY 是球心，不能当作接触点或静止高度。
6. 先注销监听器，再销毁刚体，clear 地形后重新发射同一射线。仍命中或发生查询错误报 ARP-DROP-STILL-BOUND。需要驱动场景时，在 step 返回后读取动态刚体变换，不能在物理回调中提交 GPU 工作。

# PhysicsWorld2D

在世界所属线程显式指定 WorldConfig 的刚体、碰撞体、事件及查询容量。此探针固定步长 1/60 秒、零重力。静态圆位于原点，半径 0.5；半径 0.25 的查询圆位于 (x,0)，探针允许有限 x ∈ [-10,10]。独立扫掠从 (-2,0) 向右移动 4 个世界单位。

overlap 与 shapeCast 返回操作是否成功，命中数由 queryResults() 提供。下一次查询前取走结果。查询失败应读取 diagnostic()，不得视为无碰撞。世界拥有句柄，步进期间不修改碰撞体集合。

## 复用位置输出

在物理世界所属线程、模拟步之外，调用 `RigidBody2DComponent.position_into(output)` 将当前世界位置写入调用者持有的 Vec2，返回 void。它读取物理世界，不是 GameObject 局部变换或插值显示位置。需要速度、角度等完整快照时仍使用 `body_state()`。原生调用见 [probe.cpp](../examples/probe.cpp)。

在注册了 arp_scene2d 的 Interpreter 宿主（如 survivors）中，先查询 `RigidBody2DComponent.position_into` 的绑定，确认参数是可写的 `core::Vec2&`。组件初始化时创建一次 `self.motion = Vec2()`，成员声明为 `motion: Vec2`，然后在固定更新内使用：

```python
var position: Vec2 = self.motion
self.body.position_into(position)
self.x = position.x
self.y = position.y
```

输出是覆盖写入而非持久绑定。保留历史时先复制坐标值，不要把同一个向量当成两次采样。每个同时使用结果的组件要有自己的输出。示例在读完坐标后复用该向量计算速度，`set_velocity` 按值接收向量。初始化前或失效句柄报 ARP-PHYSICS2D-BODY-STALE，编辑模式报 ARP-PHYSICS2D-AUTHORING-NOT-SIMULATED；失败不改写输出，不能把旧值当作成功读取。脚本宿主若只报告 HostError，应同时检查绑定、组件模式和初始化结果。

## 结果快照

原生宿主只在本次查询中处理命中时，直接遍历世界的 `queryResults()`。结果是借用的；后续任一次查询都可能覆盖或清空它。跨查询保存必要的数据时，先验证句柄，再按值复制，不能缓存 vector 元素地址。

使用已注册 `arp_scene2d` 且已绑定物理世界的脚本宿主时，`world.shape_cast_hits(shape, origin, angle, translation, filter)` 返回独立列表。origin 与 translation 是 Vec2，后者是位移，不是终点；角度以弧度表示。将各项作为 PhysicsQueryHit 读取 objectId、point、normal 和 fraction。保存的命中仅描述查询时刻，访问当前场景对象前必须重新按 ID 查询并处理对象不存在的情况。调用失败与返回空列表是两种结果，不能混用。未注册该模块的宿主不能据此调用。

探针比较原生扫掠与 `shape_cast_hits` 的全部返回字段，再在另一位置执行空查询，确认旧命中仍在。用实测 peakBytes 重跑，不能将某个平台的字节数写死。只计入扫掠调用期间的 CPU 配额；快照离开作用域后再验释放。ARP-PROBE-SNAPSHOT 表示查询结果数、类型或保活异常，ARP-PROBE-HIT 表示快照与原生字段不一致，ARP-PROBE-LEAK 表示退出时仍有配额占用。ARP-PHYSICS2D-QUERY-STALE 表示命中绑定的碰撞体已失效。

## 复用命中缓冲区

项目 C++ 使用 `physics/2d/physics_world_2d.h`，链接 `ARP::Game`。在物理世界的所属线程上，用同一世界两次 `world.telemetry().completedShapeCasts` 的差值核对实际扫掠量。该计数在形状查询成功完成时递增，包含零命中，不含 overlap、raycast 或失败查询。它不统计命中数，后续将命中转换为脚本记录时仍可能失败。重建世界后重新取基线。

`arp_physics_probe.exe --buffer 0` 验证一次预热和 100 次循环共完成 101 次扫掠，交替 overlap 不增加计数。出现 `ARP-PROBE-SHAPE-CAST-COUNT` 时检查是否在同一世界取差值、漏查或重复查询。升级 SDK 后重新编译读取 PhysicsTelemetry 的所有目标。

在已绑定 `arp_scene2d` 的宿主中，每个需要独立结果的组件在初始化时构造一次 `PhysicsQueryBuffer()`。调用时传入该实例，不要每步重建。下面的函数接收已设置半径、位移和碰撞层的输入，返回最近命中的对象 ID，空结果返回 -1。

```python
from arp_scene2d import PhysicsWorld2D, PhysicsQueryBuffer, PhysicsQueryHit, ShapeDesc, Vec2, CollisionFilter

def nearest_id(world: PhysicsWorld2D, shape: ShapeDesc, origin: Vec2, delta: Vec2, mask: CollisionFilter, hits: PhysicsQueryBuffer) -> int:
    world.shape_cast_into(shape, origin, 0.0, delta, mask, hits)
    var count: int = hits.count()
    if count == 0:
        return -1
    var first: PhysicsQueryHit = hits.hit(0)
    return first.objectId as int
```

上面的 ID 转换适用于项目保证对象 ID 可表示为脚本 int 的场景。C++ 使用 `arp::physics2d::PhysicsQueryBuffer`，同名调用见 [probe.cpp](../examples/probe.cpp)。形状重叠使用 `world.overlap_into(shape, origin, angle, mask, hits)`，射线使用 `world.raycast_into(origin, delta, mask, hits)`。三种调用都完整填充结果，按 fraction、碰撞体索引排序，不按 objectId 去重。

- 新查询只替换传入的缓冲区。若回调会嵌套查询，使用另一个缓冲区。要保留单条命中，保存 `hit(i)` 的值；要保留多个独立列表，可继续使用原有 `*_hits` 接口。C++ 的 `records()` 只借用到下一次写入。
- 只访问 `0 <= i < count()`，越界报 ARP-PHYSICS2D-QUERY-INDEX。查询失败清空目标并报告错误。ARP-PHYSICS2D-QUERY-CONFIG 检查形状、有限坐标和射线位移；ARP-PHYSICS2D-QUERY-CAPACITY 检查创建世界时的 maxQueryResults，不要截断结果。
- 遍历时先用 `var count: int = hits.count()` 接收反射返回值，再用 `for i in range(count):`。直接把未定型的调用结果交给 range 会触发 `range arguments must be int`。
- 容量随实际命中高水位增长；零命中不释放容量。分配失败时不返回部分结果，原有容量仍计入预算，缓冲区销毁时释放。多组件总预算应按每个组件自己的高水位计算。
