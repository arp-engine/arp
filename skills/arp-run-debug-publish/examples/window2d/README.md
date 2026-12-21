# 方向键移动 2D 精灵

在本 Skill 根目录生成并启动示例。

```powershell
python scripts/run_scripted_example.py "<ARP 安装根目录>" --window
```

方向键移动精灵，Esc 正常退出。把 `demo.arp` 复制到你的项目，修改后用 `--source "<修改后的文件>"` 重新生成。保留脚本组件类型 `DemoBehaviour`，示例会编译 ArpScript、导出场景并运行。

加上 `--smoke` 时，Player 在隐藏窗口发送一次向右事件，检查脚本更新后的位置和实际呈现的精灵。通过时退出码为 0，输出包含 `PLAYER-WINDOW2D-READY sprites=1`。如果脚本没有响应向右事件，退出码为 1 并报告 `PLAYER-WINDOW2D-SMOKE-INPUT-OR-SPRITE`。

用 `--window --output "<新目录>"` 生成发布目录。要从已有项目进入 Editor Play，可用 `--application-id <项目 UUID>` 把启动文件绑定到项目。交付整个目录。运行目录里的 `arp_player.exe --run-window <绝对 boot.arp.yaml 路径>` 可独立启动。

使用 [reach_goal.arp](reach_goal.arp) 体验包含胜利条件的小游戏。用方向键把居中的移动棋子送到右上方目标。抵达后目标消失，棋子停止响应。关闭后重新运行可开始下一局。
