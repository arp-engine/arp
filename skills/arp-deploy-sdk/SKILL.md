---
name: arp-deploy-sdk
description: Build and install a Windows ArpGame SDK from the ARP checkout and verify that an independent game host can link against it.
---

# 从源码部署 ArpGame SDK

AI 在 PowerShell 中将 `$ArpSource` 指向源码根。先执行环境准备并保留 `$ArpEnv`。已有完整安装包时，从包内执行安装检查和独立链接检查即可。[arp-environment](../arp-environment/SKILL.md) · [arp-native-sdk](../arp-native-sdk/SKILL.md)

```powershell
$ArpEnv = & "$ArpSource/skills/arp-environment/scripts/prepare.ps1" -SourceRoot "$ArpSource"
$sdkOutput = Join-Path $env:LOCALAPPDATA ("arp/sdk/" + [guid]::NewGuid().ToString("N"))
$deployment = & "$ArpSource/skills/arp-deploy-sdk/scripts/deploy.ps1" -SourceRoot "$ArpSource" -InstallRoot "$sdkOutput" -Tools $ArpEnv
$ArpRoot = $deployment.InstallRoot
```

部署脚本默认使用 `win-vulkan-release` 和 `arp_game_development` 目标，也可显式选择 `-Preset win-vulkan-debug`。它将 `GameDevelopment` 安装到独立目录，运行安装版 `check_install.py`，再用安装版 `project.py --check` 编译并链接最小宿主。仅这些步骤全部完成后才返回 SDK 根和目标清单。安装目录已有内容时使用新路径。已有构建缓存绑定了其他工具链时用 `-BuildDirectory` 指定独立构建目录。可用 `-Parallel` 控制构建并发。

完成后使用返回的 `$ArpRoot` 和原来的 `$ArpEnv` 创建项目，构建后执行玩法回放。需要渲染验收时捕获和回放 RenderDoc 帧，检查目标画面后记录捕获路径与结论。独立宿主链接检查属于部署验收，游戏验收继续使用项目的测试与运行结果。[arp-native-sdk](../arp-native-sdk/SKILL.md) · [arp-run-debug-publish](../arp-run-debug-publish/SKILL.md)
