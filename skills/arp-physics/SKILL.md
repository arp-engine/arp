---
name: arp-physics
description: Read ARP 2D rigid body positions into reusable vectors, test overlaps and sweeps, diagnose snapshot ownership and quota failures, or bind 3D terrain, raycast, simulate a falling body and verify contact events.
---

# 物理查询

## 2D 多边形与列表

参考[原生 SDK](../arp-native-sdk/SKILL.md)的 mixed2d 凸多边形练习。用 set_points 输入局部顶点，--polygon compare 对比重叠、射线和扫掠；filtered 改过滤掩码，miss 验证正常空结果。winding、short 和 zero 都必须报错。要保留多次查询的结果，使用 *_hits；只读本次结果可复用 PhysicsQueryBuffer。

## 2D 关节与姿态

距离约束、旋转马达和滑动限位，转到[原生 SDK](../arp-native-sdk/SKILL.md)的 mixed2d 关节练习。先跑 --joint free，再试 distance、hinge、slider。脚本通过 set_pose 改变姿态，使用 body_state 和 position_into 核对结果。零轴负例检查 ARP-PHYSICS2D-JOINT-AXIS。

## 3D 刚体与地形

在已安装的本包目录运行。制作工具、封包工具和验证程序都在本包中，已有同契约地形包时跳过第一条并换用实际资源 UUID。

```powershell
python scripts/author_terrain.py "$Workspace/Ridge"
$id = "38d2a4fd-41f7-475f-9e23-7f63a96eff3e"
./tools/arp_terrain_drop.exe --terrain "$Workspace/Ridge/terrain.arpkg" --terrain-id $id --drop 1
./tools/arp_terrain_drop.exe --terrain "$Workspace/Ridge/terrain.arpkg" --terrain-id $id --drop 3
```

两次均须返回 grid=33、contact=true、cleared=true；后一次 ticks 更大。示例中心点 surfaceY 和 rayY 差值应小于 0.002 米。改成 --drop nan 或 5 报 ARP-DROP-HEIGHT，传入不合法的 UUID 报 ARP-DROP-TERRAIN-ID。见[项目实现](examples/physics3d.cpp)与[生命周期](references/queries.md)。发布时使用 [arp-native-sdk](../arp-native-sdk/SKILL.md) 的 physics3d 模板。仅验证原生物理，不创建窗口或提供自动脚本绑定。

## 2D 查询

动态模拟入口是 [原生 SDK](../arp-native-sdk/SKILL.md) 的 mixed2d 刚体与接触事件。项目程序加 --contact 4 和 --contact -2，比较首次接触与无接触两条路径。只安装脚本模块不会注册刚体组件。先设置场景姿态，再初始化刚体；每步同步后在当前事件列表中查找碰撞双方，结束遍历后再调用游戏规则。

组件需要收到进入/离开时，用同一项目的 --hooks collision 或 --hooks trigger。前者脚本反向，后者传感器允许穿过。步进成功后用 physics2d::SceneContactBatch 收集双向事件，再调用 Scene::dispatchPhysicsEvents。未绑定场景对象的地图碰撞体仍可阻挡，但没有可传给脚本的 other，因此不派发该对。

要从脚本调用 C++ 宿主持有的物理世界，选 [原生 SDK](../arp-native-sdk/SKILL.md) 的 mixed2d。宿主用 install2D 注册服务；脚本用 physics_world.overlap_into 写入 PhysicsQueryBuffer。先固定类别只改 x，再固定位置只改 mask，比较命中数。

检查路径时看同一模板的“射线与形状扫掠”。视线检测用 raycast_into，移动圆的通过性用 shape_cast_into，传入位移而不是终点。用 --cast pick 0 取最近命中，--cast stale 检查命中对象已删除的情况。下面是独立的原生查询，不需要脚本域。

只读模拟位置时，见[复用位置输出](references/queries.md#复用位置输出)。运行 `./tools/arp_physics_probe.exe --position live`，应得到 x=3、y=-2、readAllocations=0。将 live 改为 stale，在初始化前读取，必须退出 1 并报 ARP-PHYSICS2D-BODY-STALE。该计数只包含原生位置读取，不包括解释器或整帧。

在本包运行 `./tools/arp_physics_probe.exe 0`，应输出 overlaps=1、sweepHits=1。将位置改为 2，应为 0、1。改为 nan 或 11 必须非零退出，报告 ARP-PROBE-POSITION。

[原生示例](examples/probe.cpp) 将静态圆、重叠检测和扫掠组合在同一 PhysicsWorld2D。将输入替换为角色的目标位置时，先检查整段位移，再推进世界，最后按句柄处理碰撞事件。见[查询边界](references/queries.md)。本例不验证 3D 物理和脚本自动导入。

## 扫掠快照与内存

需要跨查询保存命中、排查脚本列表分配或确认限额时，使用本包同一个探针。以下命令只需要已安装的 Windows 工具。

```powershell
$sample = ./tools/arp_physics_probe.exe --snapshot 0 | ConvertFrom-Json
./tools/arp_physics_probe.exe --snapshot $sample.peakBytes
./tools/arp_physics_probe.exe --snapshot ($sample.peakBytes - 1)
```

前两次返回 `snapshotHits=1`、`nextHits=0`、`released=true`，且峰值相同。最后一次应非零退出并报告 `ARP-PROBE-QUOTA`。零代表不设限，负值报 `ARP-PROBE-BYTES`。这是原生调用脚本投影接口的限额，不包括 VM 或完整游戏的预算。具体字段、数据寿命和错误处理见[结果快照](references/queries.md#结果快照)。

固定步内反复查询时，使用 [PhysicsQueryBuffer](references/queries.md#复用命中缓冲区)。将上述三条命令中的 `--snapshot` 都改为 `--buffer`，重新测量峰值。探针在一次预热后重复 100 轮原生扫掠和空查询，成功输出还应含 `warmedAllocations=0`。若出现 ARP-PROBE-REALLOCATION，先确认预热命中数与后续负载相同。此测量不包含脚本调用和返回值的分配。
