# 输入到物理

先单独验证菜单与游戏的交界。在本包运行 `./tools/arp_input_controls.exe --route`，应输出 `{"menu":0,"down":1,"held":1,"up":1}`。这些值是场景组件累计收到的 Begin 次数。先点击按钮再按 Enter，不启动回合；取消焦点后重新按下才启动，随后按住和松开都不重复触发。运行 `./tools/arp_input_controls.exe --route-full` 故意占满场景队列，预期退出 1，报 ARP-INPUT-SCENE-QUEUE。修改方法见[原生 SDK](../../arp-native-sdk/SKILL.md)的“从菜单焦点到场景事件”。

在安装版 arp-input 目录运行，不需要其他 Skill 或工程资源：

```powershell
./tools/arp_input_controls.exe --check
./tools/arp_input_controls.exe --devices
```

第一条回放 A/D 到左右键重绑定、按钮点击、两个触点、手柄断开与失焦。预期 JSON 为 walk=1、stick=-0.5、x=0.1、y=-0.05、uiConsumed=true、contactsAfterCancel=0、disconnected=true。位置来自零重力、速度系数 6 的 2D 刚体推进 1/60 秒。修改 [controls.cpp](controls.cpp) 的 speed 或摇杆采样后，按新的速度与步长核对两个分量。UI 按钮不提交绘制，只检查事件消费。

第二条使用真实 Windows 隐藏窗口，轮询四个 XInput 槽并查询触控能力。window=true、slots=4 表示探测流程成功；connected 和 touchCapacity 为当前设备值，零表示无对应设备可用。非零也不证明摇杆、按键或触摸序列已通过人工或硬件在环测试。

用同一可执行文件把 --check 替换为以下参数，预期退出 1：

| 参数 | 报错 | 修复 |
|---|---|---|
| --bad-binding | INPUT-BINDING-KIND | 轴动作必须重绑到轴，不用单个按键代替 |
| --bad-routing | INPUT-CONSUMPTION-COUNT-MISMATCH | UI 分发后保持原始帧顺序和事件数量 |
| --bad-axis | INPUT-GAMEPAD-AXIS | 拒绝非有限值，按设备规格归一化 |
| --bad-touch | INPUT-TOUCH-CAPACITY | 包括 UI 持有的触点在内，显式配置总容量 |

项目接入和每帧顺序见 [设备参考](../references/devices.md)。

## 窗口消息与焦点

在安装版 arp-input 目录运行（Windows，Python 3 标准库）：

```powershell
python scripts/verify_window.py
python scripts/verify_window.py --wrong-key
```

第一条返回 `arp.window-input/1`。对照 [controls.cpp](controls.cpp) 的 windowProbe，把以下顺序移到游戏主循环：

1. 初始化一次 WindowSystem，创建窗口，以它的 ID 构造 InputSystem。注册动作表，绑定到玩家 0，再用 rebindAction 把 right 从 D 换到 ArrowRight。不要每帧重建输入系统，否则会丢失上一帧的持续状态。
2. 每帧清空事件批次，调用 pumpEvents 和 applyWindowInputToInputFrame。不要只转发按键，失焦消息必须一起传入。若有 UI，先分发并把消费结果交给 beginFrame。
3. 在 beginFrame 成功后读 actionState(0)。一次性操作看 pressed，连续移动看 held，结束操作看 released。失焦后停止移动，恢复焦点本身不算按键。

| frames 中的阶段 | 预期 |
|---|---|
| original / pressed | D 不触发；右方向键 pressed=1、held=1 |
| repeat | pressed=0、held=1 |
| lost / regained | released=1、cancelled=1；恢复时 focusGained=1、held=0 |
| newPress / released | 再按触发新的 pressed，松开只产生 released |

第二条故意继续发 D，预期非零退出并报 `ARP-INPUT-PROBE-STATE pressed`。换键时要一起修改 rebindAction 和验证脚本投递的键码；若丢失 released，检查窗口 ID 和事件桥。脚本只向自己启动的隐藏窗口投递 Win32 消息，标准输入只控制步进，不会切换桌面焦点。此测试不验证实体键盘或系统切窗。
