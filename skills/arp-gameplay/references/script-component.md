# ScriptComponent 公开制作接口

运行时接入先做 [原生 SDK](../../arp-native-sdk/SKILL.md) 的 component 模板。它从空场景创建对象、注册脚本组件并检查位移与生命周期。此模板的模块导出可在本 Skill 目录执行 `python scripts/api.py query arp_scene GameObject.set_local_xy --host component` 核对。查询只说明引擎接口已注册；Drift 是项目脚本类，由项目在场景上调用 bind 后才能挂载。不要用普通 mixed 的检查器代替组件加载。

```arp
class Counter(ScriptComponent):
    value: int
```

给项目注册该模块和组件的明确身份。用 `scene.hierarchy.get` 查询对象，`scene.select` 选中后用 `scene.inspector.selection.get` 查询挂载结果。挂载参数中的 `fieldsYaml` 可使用 `value: 0`。Inspector 只能验证制作数据，运行时行为需要在注册了该模块的项目宿主中验证。Player 仅用于对应示例。

如果模块校验失败，读取任务诊断并修正项目脚本文本。原模块身份和字段类型仍由项目契约决定。

## 组件事件

在 [原生 SDK](../../arp-native-sdk/SKILL.md) 的 component 项目运行 --events 5。C++ 先启动两个挂有 Mailbox 的对象，给其中一个入队；其 on_event(self, name: string, payload: any) 再向另一个对象转发。首次派发后接收方仍是 0，再派发才是 5。消息发给对象上已启动且启用的组件，不会广播给所有同类型实例。目标被销毁后，事件不转移给同名对象。

在本包运行 `python scripts/api.py query arp_scene GameObject.send_event --host component` 核对签名。项目应检查布尔结果并处理容量不足，不能在回调内递归调用 dispatchEvents。payload 的类型由项目协议约定，按明确的类型转换和验证。

## 运行时回调

在项目宿主的 Runtime Scene 上调用更新。每次派发先处理激活变化，再处理首次启动，最后执行对应的更新阶段。各阶段按场景顺序完成，不是对单个组件依次调用所有方法。脚本只声明需要的钩子，包含从脚本基类继承的钩子。

| 入口 | 脚本钩子与检查 |
|---|---|
| 首次激活 | `on_enable(self)`，首次启动时再调 `on_start(self)`。重新启用不重复启动。 |
| `Scene::fixedUpdate` | `on_fixed_update(self, dt: float)`，每模拟步一次，适合物理和移动。一个显示帧可能有多个固定步。 |
| `Scene::update` | `on_update(self, dt: float)` 后进入 `on_late_update(self, dt: float)`，适合普通逻辑及跟随。不要在两种更新中重复推进同一个计时器。 |
| 停用或销毁 | 停用时 `on_disable(self)`，销毁时 `on_destroy(self)`。在回调里禁用后续组件或其父对象会阻止该组件继续更新；不要假设停用钩子在修改属性时同步执行。 |

碰撞和触发不是普通更新。脚本声明 `def on_collision_enter(self, other: GameObject):`，离开用 on_collision_exit；传感器用 on_trigger_enter 和 on_trigger_exit，参数相同。项目宿主须显式收集和派发本步物理事件。见 [原生 SDK](../../arp-native-sdk/SKILL.md) 的 mixed2d 碰撞与触发回调；仅注册脚本类型不会触发这些方法。

用 [Counter](../examples/attach-component/counter.arp) 区分两种入口：从 `value: 0` 开始，保持启用，连续两次固定步后仍为 0，再调用一次普通更新应为 1。只将方法名改成 `on_fixed_update`，重建并从同一初始状态重跑，两次检查都应为 2。缺少更新时先查实际入口、父对象状态和组件启用状态，再查脚本签名；更新参数不是 float 或使用生成器会触发 `ARP-SCRIPT-COMPONENT-HOOK-SIGNATURE`。

每次检查 `SceneUpdateResult::ok()`。失败时记录 `diagnostic().message`、模块身份和脚本回溯并停止推进该世界。失败组件会保留失败状态，下一步不会自动恢复。被动制作场景不能运行脚本，`ARP-SCENE-PASSIVE-EXECUTION` 需要切换到独立运行时场景，不能用重试解决。

## 实例与字段诊断

同一类型的不同实例各自保存字段值。基类提供 `game_object` 和 `component`，不要在派生类中重声明，也不要在存档中保存字段下标或运行时对象引用。重新打开场景后按对象和组件身份重新查询。可把同一类型挂到两个不同对象上，只修改其一，保存重开后检查另一个对象的值未变。

- `ARP-SCRIPT-COMPONENT-FIELD-LAYOUT`：Interpreter 加载时，组件声明（含继承字段）与当前已验证程序的字段表不一致。停止挂载，核对安装版本、模块身份和脚本源，重新构建该模块。若同一输入仍失败，保留诊断及最小继承链报告 SDK 问题，不要手工重排字段或改写资源标识。
- `ARP-SCRIPT-COMPONENT-STALE-INSTANCE`：读取已销毁的实例，包括连续访问的中间对象。移除组件或切换场景时释放引用，在新场景中重新获取并检查对象和组件是否存在。
