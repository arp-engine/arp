---
name: arp-performance
description: Profile native ARP game frames, locate Windows MinGW CPU hotspots, compare static sprite packet reuse and rebuilds, budget CPU and GPU time, memory and draws, and measure example host startup separately.
---

# ARP 性能调优

CPU 帧耗时高而原因不明时，用 [Windows 原生热点](examples/sprite-profile.md#原生热点) 定位本项目宿主里的高频指令，再按 [指标边界](references/metrics.md#原生热点) 复查。使用未剥离符号的 MinGW x64 可执行文件、同工具链的 nm.exe、64 位 Python 和新的报告目录。只启动获准执行的本地游戏；不附加已有进程。

## 持续帧与预算

在本安装包目录执行以下命令。第一条仅需本包；第二条输入为通过 [arp-native-sdk](../arp-native-sdk/SKILL.md) 的 sprite2d 模板发布的项目，不能换成任意可执行文件。

```powershell
python scripts/profile_sprites.py --frames 120 --instances 1024 --max-draws 1
python scripts/profile_sprites.py --host "$Workspace/Grid Project/release/MyGame.exe" --frames 120 --instances 1024 --max-draws 1 --output "$Workspace/profile.json"
```

检查 before 和 after 都有 120 个 CPU 样本、非零 gpuSamples、maxDraws=1，exceeded=[]。改为 --instances 256 比较低负载，追加 --max-core-bytes 1 或 --max-gpu-bytes 1 必须返回 1 并报 ARP-PERF-BUDGET。复测时另取新输出名。[工作负载与 RenderDoc](examples/sprite-profile.md)；[计时、预算和诊断](references/metrics.md)。

## 启动与整游戏

示例 Player 启动回归需冻结版本、启动清单、发布资产、机器及场景。采集启动到退出的耗时分布，按固定负载设置 p95 预算。[Player 性能采样](examples/player-baseline.md)

稳定帧的问题分别检查 CPU 更新、GPU pass 与资源加载。GPU 部分用目标后端的 RenderDoc 时间及事件验证，资源部分对照加载代际、解码预算和常驻内存。启动脚本输出的进程时间用于启动和短程 smoke 的回归门槛。持续帧的 CPU/GPU 耗时与分项内存需要对应的运行时采集证据。

Copperlight Survivors 的 `profile` 以固定种子执行真实计时战斗，报告 `frameP95Ms`、`frameP99Ms`、`cpuP95Ms`、`gpuP95Ms` 及核心、物理、GPU 内存计数。检查 `samples`、`gpuSamples` 和 `catchupDebtSeconds` 后再比较百分位。两次运行使用同一编译配置、战斗时长与音频模式，采样期间关闭捕获工具。[完整游戏采样入口](../arp-run-debug-publish/SKILL.md)

分析已经导出的 `arp.copperlight-stress/3` 回执时，按[固定步对照](references/metrics.md#固定步对照)核对工作量、追赶步数、主线程 CPU 时间、各段经过时间和分配。旧版 /1、/2 仅可对照共有字段。只读取用户提供的报告，不需要打开其他 Skill 的脚本。
