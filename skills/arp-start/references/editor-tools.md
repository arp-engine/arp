# 查询当前版本的公开命令

以用户指定的项目目录启动安装包中的 Editor。把安装根目录、项目目录和本地端口替换为实际值。

```powershell
$env:ARP_EDITOR_REMOTE_TOKEN = [guid]::NewGuid().ToString("N")
$env:ARP_EDITOR_REMOTE_URL = "http://127.0.0.1:8765"
& "$ArpRoot/bin/arp_editor.exe" --installed-data "$ArpRoot/share/arp" --project-root "$ProjectRoot" --remote-port 8765
```

从继承相同环境变量的终端运行 `& "$ArpRoot/bin/arp_editor_cli.exe" --help` 和 `& "$ArpRoot/bin/arp_editor_cli.exe" state`。MCP 客户端连接该地址的 `/mcp`，使用同一 Bearer token，按 `2025-11-25` 初始化后查询 `tools/list`。以该接口公布的输入 Schema 为准。项目、对象、组件及资源标识从项目数据或命令结果中获取。

状态为 pending 的命令需要查询该命令对应的任务记录。任务成功后再读取场景或项目验证结果。
