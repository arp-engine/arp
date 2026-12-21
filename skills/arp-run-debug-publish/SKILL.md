---
name: arp-run-debug-publish
description: Diagnose ARP Editor run and export status, export a scene package, and verify whether an independent game publish is supported by the installed ARP build.
---

# ARP 运行、调试与发布

Windows 原生项目先在本包执行 `cmake "-DEXE=$Workspace/Game/release/MyGame.exe" -P scripts/check_release.cmake`，通过后在干净环境独立启动。需要定位可复现的原生异常时使用 `python scripts/trace_release.py --output "$Workspace/trace.log" "$Workspace/Game/release/MyGame.exe"`。只运行可信程序；日志包含本机路径。[独立复验与故障样本](examples/diagnostics.md) · [诊断范围](references/native.md)。解释器错误按 [arp-gameplay](../arp-gameplay/SKILL.md) 的 mixed 一节定位。

项目约定所有 ArpScript 都嵌入程序时，运行 `cmake "-DEXE=$Workspace/Game/release/MyGame.exe" -DEMBEDDED_ARPSCRIPT=ON -P scripts/check_release.cmake`。应同时得到 ARP-RELEASE-NO-LOOSE-SCRIPTS 和 ARP-RELEASE-IMPORTS-OK。把任意 .arp 放到测试副本的 assets 子目录，复现 ARP-RELEASE-LOOSE-SCRIPT。检查报告的相对路径，在干净目录重装再跑。此检查仅排除程序目录树中残留的 .arp 文件，不证明程序已嵌入正确版本，也不能替代重编后的独立玩法回放。

用 `state` 查看 Editor 会话和任务状态，通过 MCP `tools/list` 查当前运行命令。发现非零退出、失败任务或诊断时，记录诊断 ID 和项目文件位置。

`scene.export` 输出独立场景资源包，`scene.export.task.get` 查询任务。安装版 Skill 的 `tools/arp_player.exe` 是配套示例宿主。用 `--check-boot` 验证示例包的身份与指纹。可复用引擎接口编写自己的游戏宿主。[场景导出示例](examples/export-scene.md) · [启动预检参考](references/boot-preflight.md)

完整游戏发布应验证场景及其所有游戏资产能从发布包按身份取用，缺失、错误类型或过期引用有明确诊断。涉及绘制时核对 RenderGraph 的资源声明和目标后端捕获。当前 Window2D 快照的渲染与资产闭包范围见 [arp-rendering](../arp-rendering/SKILL.md)。

2D 游戏使用文字 HUD、菜单或场景标签时，从 UI Skill 获取 ARP 字体制作和组件绑定流程。发布时验证运行时字体与图集 UUID、字号和必要字符。[UI 与字体](../arp-ui/SKILL.md)

- [独立脚本示例](examples/scripted-headless/README.md)构建一个封闭包并验证组件回调。
- [窗口化 2D 示例](examples/window2d/README.md)验证方向键、渲染及独立发布。
- [瓦片关卡](examples/tile-room/README.md)验证静态墙体阻挡和独立发布。双房间模式使用动态刚体和传感器切换关卡，可在 Editor 修改落点并保存重开。用 `Continue.cmd` 体验跨房间步数与单次检查点，用 `--save-dir` 验证跨进程恢复、坏档和版本不匹配。
- 需要脚本自定义任务或道具进度时，双房间发布增加 `--source` [quest.arp](examples/tile-room/quest.arp) 和 `--state` [quest.json](examples/tile-room/quest.json)。用 `--hud` [quest-hud.json](examples/tile-room/quest-hud.json) 绑定金币、钥匙和任务阶段，复用 Resource 字体与 RenderGraph。按瓦片关卡配方校验初值、过门状态、最终状态和恢复结果。
- 区域任务在 [portal.json](examples/tile-room/portal.json) 的 objective 绑定目标 Sprite，在 `room.objective` 中检查目标 id 和任务阶段。不要在方向键回调直接消耗道具。用瓦片关卡的绕路验收确认撞墙不触发任务。
- [点击拾取制作流程](examples/pickup2d/README.md)从空 Editor 项目制作鼠标与键盘拾取、字体计分 HUD、图集序列帧、拾取粒子和音效，并验证独立发布与 RenderDoc 固定帧回放。
- [Copperlight Survivors 第一课](examples/survivors/README.md)：创建 Editor 项目，跟踪配置与 ArpScript 波次组件，修改刷怪数量，发布到新目录，用 `smoke --expect-wave 5` 验证玩法并识别误跑旧包。再按制作入口表查地图、动画、粒子、HUD、声音和 RenderGraph。
- [Copperlight 第二课](examples/survivors/README.md#第二课换掉开局提示音)：保留资源 ID 和玩法脚本，替换 WAV、Cook、重新发布，核对清单与实际文件；复现解码错误。
- [从游戏里找到物理查询](examples/survivors/README.md#从游戏里找到物理查询)：从制作项目追踪世界、范围查询、移动扫掠和场景对象解析，再在独立项目验证。
- [Copperlight 性能专项](references/copperlight-performance.md)：仅在需要帧采样、脚本诊断或满载预算验收时使用。
- [Editor Play 与 Stop](references/editor-play.md)发布 Window2D 练习快照，复现资源包指纹错误，读取示例宿主诊断并修复后重试。
