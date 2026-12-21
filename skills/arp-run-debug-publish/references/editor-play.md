# 在 Editor 中运行已发布的 2D 快照

此课只演示 **Windows 示例宿主** 的发布、Play、Stop 和错误恢复。它运行的是脚本示例的发布快照，不会自动导出当前场景或运行任意项目 C++。项目宿主使用[原生发布流程](native.md)。

在一个新的 PowerShell 窗口中进入本 Skill 目录。设 `$ArpRoot` 为安装根，`$ProjectRoot` 为已保存的练习项目绝对路径，`$ProjectId` 取其 `project.arp.yaml` 顶层 `id`。以下命令要求 Published 尚不存在：

```powershell
python scripts/run_scripted_example.py "$ArpRoot" --window --application-id "$ProjectId" --output "$ProjectRoot/Published"
if ($LASTEXITCODE -ne 0) { throw "Publish failed" }
$env:ARP_PLAYER_EXECUTABLE = "$ProjectRoot/Published/arp_player.exe"
$env:ARP_PLAYER_BOOT = "$ProjectRoot/Published/boot.arp.yaml"
& "$ArpRoot/bin/arp_editor.exe" --installed-data "$ArpRoot/share/arp" --project-root "$ProjectRoot"
```

在 Editor 中打开该项目，点 Play，在独立窗口用方向键操作，再点 Stop。已启用 CLI 的会话对应 `activate run_play` 和 `activate run_stop`。只看本次操作之后的整行输出：Play 应出现 `EDITOR-PLAYER-READY`，Stop 应出现 `EDITOR-PLAYER-EXITED 0`。发布时的 `PLAYER-WINDOW2D-READY` 是独立试运行，不能拿来判断 Editor 已启动。

## 练习：定位一次失败的 Play

1. 只在练习副本上操作。Stop 后备份 `Published/scripted-scene/manifest.arpkg.yaml` 原始字节，在文件末尾多加一个换行。
2. 再次 Play。应有 `PLAYER-STDERR:` 行包含 `PLAYER-BOOT-PACKAGE-FINGERPRINT`，随后是 `EDITOR-PLAYER-EXIT-ERROR 1`。这表示启动清单记录的摘要与实际资源包不符，脚本还没有开始执行。
3. 原样恢复文件，重试两次 Play、Stop。每次都应重新收到两条成功记录，项目清单不应改变。实际制作中应从同一次导出重新部署整个发布目录，不能手改摘要跳过校验。更改脚本后使用 `--source` 和新的输出目录重新发布，并同步更新两个环境变量、重启 Editor。

若在启动子进程前报 `EDITOR-PLAYER-PUBLISHED-SCENE-REQUIRED`，先检查保存状态、绝对路径、启动清单是否在项目内、应用 UUID 和 Window2D 类型。若启动后退出，查看退出码前的 `PLAYER-STDERR:`（最近 4096 字节，可能为空）。`EDITOR-PLAYER-READY-TIMEOUT` 和 `EDITOR-PLAYER-STOP-TIMEOUT` 都是失败，不能按前缀判成功。
