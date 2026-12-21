# 检查移动和跳跃

从本 Skill 目录执行。

```powershell
& ./tools/arp_input_preview.exe arrows press
& ./tools/arp_input_preview.exe wasd hold
& ./tools/arp_input_preview.exe wasd release
& ./tools/arp_input_preview.exe arrows consumed
& ./tools/arp_input_preview.exe arrows focus-lost
```

两个预设将左右方向键或 A/D 映射为 `moveX`，空格映射为 `jump`。按下右键与空格时预期 `moveX=1`、`pressed=true`、`held=true`。持续帧的 `pressed=false`。释放或失焦后预期 `moveX=0`、`held=false`、`released=true`。UI 消费键盘时，游戏动作得不到按下事件。

传入 `gamepad press` 会得到 `ARP-INPUT-PREVIEW-ARGUMENT`。示例用确定性事件验证 InputSystem，真实键盘送入和游戏反应由 Window2D 项目的运行验证覆盖。
