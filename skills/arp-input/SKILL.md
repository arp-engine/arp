---
name: arp-input
description: Bind and remap ARP input actions, handle UI routing and focus, read Windows gamepads and Windows or Web canvas touch contacts, and drive a 2D physics body.
---

# ARP 输入管理

角色持续移动、空格只触发一次脚本、相机晚更新跟随：在[原生 SDK](../arp-native-sdk/SKILL.md) 选 component 的 --drive right，再读[场景里的角色和跟随对象](references/devices.md#场景里的角色和跟随对象)。切换菜单时若报 INPUT-ACTION-MAP-MISMATCH，先检查玩家槽当前的动作表。

已有 Windows component 发布目录时，从本包执行 `python scripts/verify_window.py --component --exe "$game/release/MyGame.exe"`。按钮隐藏后，原空格的重复与释放仍是 consumed=1；下一次新按下才会触发脚本。附加 --wrong-key 复现 ARP-INPUT-PROBE-STATE mark。此路径检查隐藏窗口的事件归属，不检查绘制。

要让确认键启动回合，先运行[菜单到场景的回放](examples/controls.md)的 --route。看 RoundInput::onEvent 实际收到的次数；--route-full 用来区分场景队列满和控件截获按键。

排查切出游戏后角色仍在走：在安装版本包运行 `python scripts/verify_window.py`，按[窗口消息与焦点](examples/controls.md)对照失焦前后的动作状态。移植时保留窗口 ID、事件桥和逐帧更新，不需要把测试脚本或标准输入同步带进游戏。

运行后要保留玩家设置，参考[原生 SDK](../arp-native-sdk/SKILL.md)中 Sky Relay 的“保存方向键设置”。先对照游戏绑定和回放发送的原始键，再测窗口输入。按键设置用单独的版本化用户文件，不改素材和最高分存档。

检查 UI 漏键时看 controls.cpp 的 routeClick：先点击聚焦按钮，将 Enter 的 eventConsumption 原样传给 beginFrame，玩法 start 不应触发。取消 UI 焦点后，同一输入应能触发 start。dispatchFrame 的第一个参数字段是 windowId，必须匹配事件；第二个是本帧事件容量。ARP-INPUT-KEY-LEAK 与 ARP-INPUT-KEY-RESUME 分别指向消费和恢复阶段。

项目 C++ 从 [动作与设备验收](examples/controls.md) 开始。输入为按窗口排序的事件、玩家动作映射、设备容量和 UI 消费结果；输出为动作边沿、轴值、活动触点及刚体位置。按 [公开输入契约](references/devices.md) 区分真实设备探测和回放，编译项目时选 [原生 SDK](../arp-native-sdk/SKILL.md) 的 controls 模板。上述接口不自动加入 ArpScript 宿主。

点击拾取项目支持将 `window.json` 中的 `collectKey` 设为 `Space` 或 `Enter`。Window2D 用 InputActionMap 把按下边沿映射为 `player.collect`，发给 `keyboardTarget` 对象的 ArpScript `on_event`。将 smoke 的 clicks 换成同名物理键 `"key":"Space"` 或 `"key":"Enter"` 验证计分；不匹配的键应导致验收失败。[发布与验收](../arp-run-debug-publish/SKILL.md)

先定义游戏动作，再将物理键绑定到动作，按玩家槽读取按下、持续、释放和轴值。UI 获取输入时，将消费结果交给输入系统。焦点丢失时验证持续状态已清零。[动作映射示例](examples/action-map.md)

Window2D 向 `keyboardTarget` 发送 `player.key` 方向键事件及鼠标左键的 `player.click.x`、`player.click.y` 世界坐标事件。点击事件的坐标为 `float`，按 X、Y 顺序到达。参阅[发布入口](../arp-run-debug-publish/SKILL.md)的点击拾取流程。键位、持有与焦点处理的 ActionMap 示例运行在原生 InputSystem。接入任意重绑、手柄或触摸前，检查目标 Player 公布的绑定方式与平台测试。
