---
name: arp-gameplay
description: Develop ARP C++ gameplay with component lifecycles, events, state transitions, timers and saves, or query host bindings, validate ArpScript and attach ScriptComponents.
---

# ARP 玩法

项目 C++ 先跑 [回合结算与跨场景恢复](examples/round.md)，再按 [生命周期、事件、状态、计时和存档](references/runtime.md) 接入项目。输入为场景对象、更新预算、时间增量和存档位置；输出为状态、事件、结算值和提交结果。可用包内工具独立验证；需要编译自己的宿主时选 [原生 SDK](../arp-native-sdk/SKILL.md) 的 gameplay 模板。示例不注册自定义脚本类型。

## ArpScript 与宿主

从菜单确认到回合开始：先看[输入](../arp-input/SKILL.md)的 --route，再对照本包 [gameplay.cpp](examples/gameplay.cpp) 中的 runRound。把一次未被消费的 start 按下转换成发给 Round 的 Begin，代替固定回放中的主动入队。状态机只接收场景事件；不要每帧读取 held 重发。此路径是项目 C++，不表示脚本自动获得输入服务。

冷却与暂停选[原生 SDK](../arp-native-sdk/SKILL.md)的 mixed2d 计时器练习。用 start_timer 发送同对象事件，在每个固定步后派发。对照 --clock pause 和 --clock interrupt 看帧开始暂停与事件中途暂停的区别。菜单补间通过 update 的未缩放增量推进。

脚本更新场景文字：在[原生 SDK](../arp-native-sdk/SKILL.md)选 mixed2d 计分牌。创建时挂载 SpriteTextComponent，分数改变时调用 set_text 和 set_tint；用 --font-characters 导出文案和十个动态数字，不能只导出当前画面里的字符。

用脚本给场景对象挂音效，参见[原生 SDK](../arp-native-sdk/SKILL.md)的 mixed2d 声音练习。宿主注册 AudioResourceSourceComponent 工厂和播放登记表，脚本用 play_resource 播放、stop_playback 停止，宿主确认混音完成后再释放资源。

切换运行中的主场景见 [原生 SDK](../arp-native-sdk/SKILL.md) 的 component --scenes roundtrip。脚本 request_main_scene 只申请，宿主在帧边界 commit。用显式传入的场景引用判断 is_main_scene()，不要假设模块导入的 main_scene 自动改变。

初次写脚本先做[五步回放：语法、状态与规则修改](references/language.md)。从本包运行 `./tools/arp_check_mixed.exe examples/rules.arp`，在无场景对象的条件下先验证一次输入只推进一步。再接目标宿主的调用约定，不能把 mixed 的入口套到任意脚本上。

先查[项目函数与静态引用](references/runtime.md)：`./tools/arp_check_mixed.exe examples/logic.arp --describe` 读取项目脚本的实际签名；`python scripts/api.py usage --script examples/logic.arp` 区分注册模块、编译导入和绑定位置。

**改过项目，如何找到实际调用行？** 在 Windows 安装版的本包目录执行。第一条可独立运行；第二条的 $game 是你的 mixed2d 项目目录。

```powershell
python scripts/api.py sites --host mixed --script examples/logic.arp --symbol arp_scene.Scene.create_object_ref
python scripts/api.py sites --host mixed2d --script "$game/logic.arp" --symbol arp_scene2d.GameClock.setPaused
python scripts/api.py sites --host component --script "$game/logic.arp" --symbol arp_scene.Scene.get_component
python scripts/api.py sites --host component --script "$game/logic.arp" --symbol arp_scene.deriveLocalTransform
python scripts/api.py sites --host component --script "$game/logic.arp" --symbol arp_scene.ScriptBehaviorComponent.failure_hook
python scripts/api.py sites --host component --script "$game/logic.arp" --symbol arp_scene.CameraTemporalComponent.previous_position
python scripts/api.py sites --host mixed2d --script "$game/logic.arp" --symbol arp_scene2d.SeededRandom.unit
python scripts/api.py sites --host mixed2d --script "$game/logic.arp" --symbol arp_scene2d.quat_slerp
```

sites 只编译，不运行入口或改变游戏。按创建时的 mixed、component 或 mixed2d 选择 --host。省略 --symbol 列出已绑定的全部调用。对照 sourceSha256（文件原始字节）和 calls 中从 1 开始的行号；已扣除组件宿主注入的前缀。同一方法同一函数同一行只列一次，不统计注释、字符串或运行次数。

遇到生命周期异常时，查看[原生 SDK](../arp-native-sdk/SKILL.md)的“定位脚本组件运行错误”。宿主传递场景持有的 ScriptBehaviorComponent 原生引用，脚本检查 failed() 与 failure_hook()，原始异常从场景更新结果取。get_component 返回的自定义脚本实例不能直接代替原生引用。

随机方向和移动插值见[原生 SDK](../arp-native-sdk/SKILL.md)的“按种子生成方向并移动”。mixed2d 的 steer 借用宿主创建的 SeededRandom；同一种子只在采样顺序相同时可复现。先处理重合目标，再求方向和弧度，行程比例限制在零到一之间。

同一项目的 turn_mount 展示 quat_slerp 和 quat_mul，project_tip 用矩阵复核父子坐标。按[原生 SDK](../arp-native-sdk/SKILL.md)的“四元数插值与挂点旋转”检查旋转顺序和局部偏移。使用混合宿主传入的 Quat 和 Mat4，不在脚本里手写矩阵布局。

例如在[原生项目](../arp-native-sdk/SKILL.md)的 component 旋转平台练习中，查询 deriveLocalTransform 应定位到 setup_pose 函数内的世界转局部调用，而不是 import 行。直接导入、别名导入和模块限定写法均使用公开全名查询。只取函数值或同名变量可能被重新赋值时，不能把它算成已确定的调用；空结果不代表接口未注册，用 query 核对。

组件查询要区分接收者。在 component 模板中，主场景根节点的 get_component 对应 arp_scene.Scene.get_component，replace_token 中有两处；普通对象上的同名方法对应 arp_scene.GameObject.get_component。模块别名不改变已注册的类型。脚本改名或更换宿主后应重新查询，不能按方法名推断调用对象。

在项目副本中给 clock_input 前加两行空行再查，只有后面的调用行会移动。已注册但未使用返回空列表；换成 component 查询同一 2D 方法应返回 ARP-API-SYMBOL-NOT-REGISTERED。ARP-API-PROJECT-BUILD 时先核对文件、宿主与编译诊断 details；ARP-API-PROJECT-REGISTRATION 表示工具与随包注册表不符。自定义宿主更换了注册项时不能套用模板结果。

定位 mixed 项目的解释器错误，在安装版本包执行：

```powershell
./tools/arp_check_mixed.exe examples/invalid.arp
./tools/arp_check_mixed.exe examples/division.arp
./tools/arp_check_mixed.exe examples/logic.arp
```

依次预期 ARP-GAME-SCRIPT-BUILD、ARP-GAME-SCRIPT-CALL、ARP-GAME-READY mixed value=42 objects=1。前两条为故意失败。用实际项目的 logic.arp 替换样本路径；只执行可信脚本。见[行列号、调用栈与修复](references/runtime.md)。检查工具只对 mixed 模板的注册环境有效。

需要 C++ 宿主先执行一次同步初始化，再调用有返回值的入口时，运行 `./tools/arp_check_mixed.exe examples/setup.arp --setup`，应得到 `ARP-GAME-READY mixed value=42 objects=1`。去掉参数复现未初始化错误；换成 `examples/division.arp --setup` 复现初始化异常。见[按模块解析入口及修复](references/runtime.md)。

先在安装版 Skill 目录查询目标宿主的模块、类型和成员，不要猜方法名或参数顺序。mixed 是原生 SDK 的混合模板，预装 arp_scene；改过注册流程的项目需要重新核对。Editor 字段反射不代表组件工厂注册，制作组件时另查 scene.component.catalog.get。

场景配置挂在 main_scene，相机历史挂在 View 对象。使用 [arp-native-sdk](../arp-native-sdk/SKILL.md) 的 component 模板运行 --world local 和 --history move。component 通过 ScriptWorldBindings::installWithCore 注册 arp_scene 和 arp_core；从 arp_core 导入 Vec3 后，可读取 previous_position() 返回的 x、y、z。若出现 field lookup failed: x，先核对宿主注册、模块依赖和导入；只有 arp_scene 的 mixed 宿主不能直接套用。

```powershell
python scripts/api.py modules --host reflection
python scripts/api.py modules --host mixed
python scripts/api.py modules --host mixed2d
python scripts/api.py query arp_scene2d PhysicsWorld2D.overlap_into --host mixed2d
python scripts/api.py query arp_scene2d PhysicsWorld2D.shape_cast_into --host mixed2d
python scripts/api.py query arp_scene2d PhysicsQueryBuffer.hit --host mixed2d
python scripts/api.py query arp_scene2d ParticleEmitter2DComponent.configureEffect --host mixed2d
python scripts/api.py query arp_scene Scene.create_object_ref --host mixed
python scripts/api.py modules --host skyrelay
python scripts/api.py query arp_scene GameObject.set_local_xy --host skyrelay
python scripts/api.py query arp_scene3d Bounds3D --host reflection
python scripts/api.py query arp_resources ResourceAliasResult --host reflection
python scripts/api.py query arp_network NetworkResult --host reflection
python scripts/api.py query arp_editor_component_properties AudioSourceEditorProperties --host reflection
python scripts/api.py query arp_scene --host window2d
python scripts/api.py query arp_scene GameObject --host window2d
python scripts/api.py query arp_scene2d PhysicsWorld2D.shape_cast_into --host survivors
python scripts/api.py query arp_scene2d PhysicsQueryBuffer.hit --host survivors
python scripts/api.py query arp_scene GameObject.add_component --host window2d
python scripts/api.py query arp_core Vec3 --host component
python scripts/api.py query arp_scene SceneRuntimeProfileComponent.creature_name --host component
python scripts/api.py query arp_scene CameraTemporalComponent.setPreviousPose --host component
python scripts/api.py query arp_scene GameObject.local_transform --host window2d
python scripts/api.py query arp_scene GameObject.set_local_transform --host window2d
python scripts/api.py query arp_scene GameObject.set_local_xy --host window2d
python scripts/api.py query arp_scene2d RigidBody2DComponent.add_collider --host survivors
python scripts/api.py query arp_scene2d BodyType --host survivors
```

返回 JSON。方法的 `parameters` 按调用顺序排列，不含接收对象；`cppType`、`returnType` 是原生绑定类型，不是直接粘贴到脚本里的语法。按 `nullableReturn` 处理空结果。类型条目列出直接声明的字段和方法。使用 `from arp_scene import GameObject, main_scene` 等明确导入。项目的 authoring.imports 也必须允许该模块。

**2D 游戏不一定注册了 2D 物理。** 原版 skyrelay 安装的是 arp_scene。上面的方法应是 `registered-callable`，参数依次为 x、y；改查 `python scripts/api.py query arp_scene2d PhysicsQueryBuffer --host skyrelay` 应退出 1 并返回 ARP-API-MODULE-NOT-IMPORTED。要用这组物理查询，先由项目宿主创建并持有物理世界、安装 install2D 并允许脚本导入 arp_scene2d。换成 survivors 查询只会改变参考环境，不能为项目注册模块。skyrelay 的 create 返回脚本对象，不能用 mixed 的整数返回值检查器执行。

独立项目用 [原生 SDK](../arp-native-sdk/SKILL.md) 的 mixed2d 模板。上面的 mixed2d 查询应显示注册了 arp_scene、arp_scene2d，overlap_into 为 registered-callable。改用 --host mixed 查同一方法应报 ARP-API-MODULE-NOT-IMPORTED。位置参数模式调用 count_targets(x: float)；--contact 模式另外注册刚体工厂，调用 setup_contact(speed: float, hooks: bool, sensor: bool)，首次接触后再调用 contact_points(tick: int)。请在该项目构建并运行。arp_check_mixed 和 usage 仍只针对普通 mixed。

`--host reflection` 只查反射。目录 v2 的 availability 区分 registered-callable（实际注册的调用契约，核对 binding.arity、signatureHash 与生命周期版本）、registered-export（类型、枚举或实例，不能据此推断可构造）和 reflection（仅反射信息，包括未逐项验证的字段）。registration.requiredServices 为服务名与版本，实际对象生命周期、组件工厂和资源就绪状态仍由宿主负责。目录不含脚本自定义类型和回调。

**区分字段和方法。** ArpScript 中 `GameObject.local_transform` 是 `kind=field` 的值属性，读取不加括号；写回使用 `kind=method`、`binding.arity=1` 的 `set_local_transform`。例如在 window2d 中导入 arp_scene 的 Transform 后：

```python
var t: Transform = self.game_object.local_transform
t.set_translation(t.translation.x + 1.0, t.translation.y, t.translation.z)
self.game_object.set_local_transform(t)
```

连续调用两次应沿局部 X 轴移动 2，保留缩放和旋转。若报告 `NotCallable` / `property 'local_transform' is not callable`，删除读取端的括号。旧编译器可能把该误写当成构造新值，丢失先前的位置；迁移后重新编译并验证连续输入。C++ SDK 的同名 getter 仍使用括号。

从本包执行 `./tools/arp_script_catalog.exe mixed`，在空世界重建对应注册流程，读取 arp_scene.callables 中的 arp_scene.Scene.create_object_ref。把 mixed 改成 survivors 可核查额外的物理服务与 arp_scene2d。工具不连接正在运行的游戏。未知宿主退出 2，报 ARP-API-UNKNOWN-HOST。用 `python scripts/api.py query arp_scene2d BodyType --host mixed` 应退出 1 并返回 ARP-API-MODULE-NOT-IMPORTED。未知成员返回 ARP-API-SYMBOL-NOT-FOUND；目录缺失或签名不一致返回 ARP-API-CATALOG-INVALID，重新安装同版开发包。

**2D 局部位置。** 只改父级局部坐标中的 X、Y 时，先确认当前宿主注册了 `GameObject.set_local_xy`，签名为 x、y 两个 float，返回 void。将 `self.game_object.set_local_xy(x, y)` 放在脚本固定更新中，写入绝对位置，保留当前 Z、旋转与缩放。不要传入 Vec2 或第三个参数，也不要在提交后写回旧 Transform。需要同时改变朝向时用完整变换；物理驱动对象应通过刚体更新并同步。

## 2D 碰撞与范围查询

先用[关卡制作 Skill](../arp-project-scene/SKILL.md)检查静态墙与通道。运行时仅当宿主提供 arp_scene2d、physics_world 和刚体组件工厂时使用下列流程。Copperlight 的项目资产 `assets/scripts/foundation.arp` 有实际接线。

1. 先设置对象初始位置，挂载 RigidBody2DComponent。用 BodyDesc.type 明确 Static、Kinematic 或 Dynamic，检查 `initialize_body(desc)` 成功。
2. 对圆形碰撞设置 ShapeDesc.radius、sensor 和 CollisionFilter 的 category、mask。按项目约定设置双向过滤。调用 `body.add_collider(shape)`，返回 nil 表示创建失败，不能当作可通过的地板。
3. 查询 `python scripts/api.py query arp_scene2d PhysicsWorld2D.overlap_hits --host survivors`。在 Copperlight 中 `world.overlap_hits(shape, v2(x, y), 0.0, filter)` 返回命中列表。world 是该游戏持有的物理世界，v2 是其脚本函数，不是所有宿主的全局符号。验证目标在范围内、移出范围以及过滤掩码排除三种情况。Editor 制作态不等同于步进模拟。

要从命中找到场景对象，运行 [原生 SDK](../arp-native-sdk/SKILL.md) 的 mixed2d 射线与形状扫掠。用 --cast sweep 对照 --cast stale。检查序号在 [0, count) 内，再用 `main_scene.find_object(hits.hit(index).objectId)` 解析。命中是快照，解析结果可能是 nil；不要用同名对象替代。

## 挂载脚本

只停用一个行为时，用 Component.set_enabled；要清空实例状态，按 component_id 移除并重挂。见 [原生 SDK](../arp-native-sdk/SKILL.md) 的 component --motion replace。不要通过停用整个 GameObject 来暂停单个组件。

换父节点时要保持位置、随父节点停用或检查循环挂接，见 [原生 SDK](../arp-native-sdk/SKILL.md) 的 component 层级示例。换父默认保留局部变换。保持世界位置要先读 world_transform()，换父成功后调用 set_world_transform 并检查结果。

项目开发使用明确选择的 Interpreter 模式。先检查项目的 `scriptModules`，查询场景对象身份，编写脚本。模块 ID、资源 UUID 和 schemaVersion 来自当前项目的显式注册信息。

在支持脚本制作的 source workspace 中，通过 `scene.script.prepare` 准备 v4 制作文档。查询 `state` 等待 projectIoTask 成功，再用 `scene.script.add` 提交对象 ID、模块资源 UUID、类型、schemaVersion、enabled 和完整 YAML 初始字段。保存前查询 `scene.inspector.selection.get` 确认组件和字段。脚本准备与冷重载会清除场景历史，先保留必要的制作修改。

- [挂载 ScriptComponent 的参考](references/script-component.md)
- [挂载、保存与重载示例](examples/attach-component/README.md)
- [独立脚本校验示例](examples/validate-script/README.md)
