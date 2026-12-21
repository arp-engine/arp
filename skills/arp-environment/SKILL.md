---
name: arp-environment
description: Detect, install, and verify the Windows x64 MinGW and Vulkan toolchain before building or authoring with ARP.
---

# 准备 Windows 开发环境

AI 在 PowerShell 执行以下命令。将 `$ArpSource` 指向含 `CMakePresets.json` 的源码根目录。只使用已安装 SDK 时，将 `$ArpSource` 改为安装根并移除最后的 `-SourceRoot "$ArpSource"`。

```powershell
$ArpEnv = & "$ArpSource/skills/arp-environment/scripts/prepare.ps1" -SourceRoot "$ArpSource"
$ArpEnv | ConvertTo-Json
```

脚本优先复用可用工具。缺失时通过 WinGet 安装 x64 Python、CMake、Ninja、WinLibs MinGW、Vulkan SDK 或 RenderDoc，并重新探测。源码构建默认从 `win-vulkan-release` 读取 Vulkan SDK 版本和路径，选择 Debug 时两个脚本都传入 `-Preset win-vulkan-debug`。Python 依赖缺失时安装到 ARP 的虚拟环境。默认准备 RenderDoc，源码模式也检测 Vulkan 设备。纯 CPU 项目可用 `-SkipVisual`，只探测时使用 `-CheckOnly`。

保留返回的绝对路径，后续 SDK 和项目命令使用同一套工具。只有成功返回工具列表才继续。由 AI 处理安装诊断并重试。遇到 WinGet 缺失、权限拦截或 Vulkan 设备不可用时报告实际诊断和受影响的步骤。

- 源码构建和 SDK 校验见 [arp-deploy-sdk](../arp-deploy-sdk/SKILL.md)。
- 已安装 SDK 的 ABI 检查见 [arp-native-sdk](../arp-native-sdk/SKILL.md#模板查询与建项)，务必使用与 SDK 清单匹配的编译器。
- 软件来源见 [WinGet 软件包仓库](https://github.com/microsoft/winget-pkgs)和 [LunarG Windows SDK 安装说明](https://vulkan.lunarg.com/doc/view/1.4.350.0/windows/getting_started.html)。
