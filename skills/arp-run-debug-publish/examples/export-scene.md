# 验证场景资源包导出

在 Editor 中创建并打开新 2D 项目。执行 `arp_editor_cli scene.new` 创建无外部依赖的制作态场景，再用 `scene.save publishable.arp.yaml` 保存并等待任务成功。配置当前会话的 `ARP_EDITOR_REMOTE_URL` 和 `ARP_EDITOR_REMOTE_TOKEN`，在本 Skill 根目录执行以下命令。

```powershell
python scripts/export_scene.py "<ARP 安装根目录>" published-scene --headless-boot "<项目根目录>/boot.arp.yaml"
& "$ArpRoot/skills/arp-run-debug-publish/tools/arp_player.exe" --run-headless "<项目根目录>/boot.arp.yaml"
```

脚本查询 `scene.export.task.get`，输出最终回执并生成预检用启动文件。Player 从启动文件加载实际场景资源包，创建独立 Runtime Scene 并步进一次。期望输出 `PLAYER-HEADLESS-VALIDATED ticks=1`。重复导出到同一路径应以非零退出码结束。

含 ScriptComponent 的场景可在本地原生项目中以单模块 Interpreter 配置导出。关闭已保存的 source workspace，通过绝对项目路径打开原生项目，再加载保存的场景。生成启动文件时附上 `--script-module "<JSON 文件>"`，其字段与[启动预检参考](../references/boot-preflight.md)一致，源码指纹由脚本读取实际字节计算。项目的外部资源依赖须在导出阶段闭合。
