---
name: arp-native-sdk
description: Create and build an independent MinGW C++ ARP game host from the installed ArpGame SDK, including an ArpScript Interpreter example.
---

# 项目级 C++ 开发

## 从安装根运行完整游戏

在包含 skills 和 share 的 Windows SDK 安装根打开 PowerShell。准备环境并保留 `$ArpEnv`，或复用部署阶段的结果。项目工具使用返回的绝对路径，并检查 MinGW 是否与 sdkTarget 匹配。[arp-environment](../arp-environment/SKILL.md)

```powershell
$ArpRoot = (Get-Location).Path
$native = Join-Path $ArpRoot "skills/arp-native-sdk"
$tool = Join-Path $native "scripts/project.py"
$toolchain = @("--cmake", $ArpEnv.CMake, "--ninja", $ArpEnv.Ninja, "--compiler", $ArpEnv.Gxx)
$work = Join-Path $HOME ("ARP Games/" + [guid]::NewGuid().ToString("N"))
$game = Join-Path $work "Sky Relay"
$check = & $ArpEnv.Python "$tool" "$ArpRoot" --check @toolchain | ConvertFrom-Json
if ($LASTEXITCODE -or $check.linkedProfile -ne "minimal") { throw "SDK check failed" }
& $ArpEnv.Python "$tool" "$ArpRoot" "$game" --profile skyrelay @toolchain
if ($LASTEXITCODE) { throw "Build failed" }
& "$game/release/MyGame.exe" --record "$work/test.yaml" --replay clear --offline
if ($LASTEXITCODE) { throw "Replay failed" }
$game
```

原版回放预期 score=8、missed=0、chimes=8；--offline 不验证扬声器。使用 `& "$game/release/MyGame.exe" --record "$work/pilot.yaml"` 自己玩，上下方向键移动，空格暂停。工程的 logic.arp 定义规则，skyrelay.cpp 接入各模块。先按 [Sky Relay](examples/project/README.md#sky-relay) 调整 route 或替换资源，再在同一个 PowerShell 窗口发到新目录：

```powershell
$out = Join-Path $work "Delivery"
$receipt = Join-Path $work "Delivery.json"
$json = & $ArpEnv.Python "$tool" "$ArpRoot" "$game" --profile skyrelay --publish "$out" --receipt @toolchain
if ($LASTEXITCODE) { throw "Publish failed" }
$json | Set-Content -Encoding utf8 -LiteralPath $receipt
& $ArpEnv.Python "$native/scripts/verify_release.py" "$out" "$receipt"
if ($LASTEXITCODE) { throw "Package mismatch" }
& "$out/MyGame.exe" --record "$work/published.yaml" --replay clear --offline
if ($LASTEXITCODE) { throw "Published replay failed" }
```

AI 用新的存档复跑修改后的接取与漏接用例，检查退出码和 JSON 字段。对 Sky Relay 的画面验收，使用下方项目指南的 RenderDoc 流程，把可执行路径指向发行目录，使用 `$ArpEnv.RenderDoc` 和它同目录的 `qrenderdoc.exe`，把分析器目录指向 `$native/scripts`。按当前玩法和资源配置确认 JSON 与 BMP 的预期，再交付实际捕获路径。[Sky Relay 画面验证](examples/project/README.md#sky-relay)

只分发整个 Delivery 目录。回执和存档放在包外。交付目录移动后更新 $out 再校验并启动。ARP-PROJECT-LOCATION 表示目标在 SDK 或 Skill 内，换到外部工作区；ARP-PROJECT-EXISTS 表示已建项，使用 --publish 发到新的空路径。其他模板和命令以下均从本 Skill 目录运行。

## 模板查询与建项

在本 Skill 目录运行，$ArpRoot 是含 share/ArpGame/target.json 的安装根。查询不创建文件，也不要求编译器就绪：

```powershell
python scripts/project.py "$ArpRoot" --list-profiles
python scripts/project.py "$ArpRoot" --list-profiles --profile mixed2d
```

读取 arp.project-profiles/1 的 sdkTarget 和 profiles。模板的 required 列出额外必填选项，host 是项目 C++ 源文件，script 为 null 时没有项目脚本，entry 相对工程根。清单用于选型，不验证工具链或素材。ARP-PROJECT-PROFILE-TARGET 表示目标不支持该模板；ARP-PROJECT-LIST 表示查询与建项参数混用。Web 或 Apple 目标继续看[目标平台](examples/project/README.md#目标平台)，不要直接套用 Windows 启动命令。

Windows 快速验证：$game 为新的绝对路径。先检查工具链，再创建脚本组件工程。--check 在临时目录用安装包的 CMake 契约检查 ABI，实际编译、链接 minimal，成功输出 status=ok、linkedProfile=minimal。它不运行游戏。--compiler 指向不存在的 g++.exe 可复现 ARP-PROJECT-TOOLCHAIN；用 --list-profiles 查 sdkTarget，按该版本恢复 MinGW 后重试。

```powershell
python scripts/project.py "$ArpRoot" --check
if ($LASTEXITCODE) { throw "SDK check failed" }
python scripts/project.py "$ArpRoot" "$game" --profile component
& "$game/release/MyGame.exe" --motion replace
```

预期 positions=1,1,2,1 live=0。改用 --motion transform 可复现 ARP-MOTION-REQUIRED。按[组件停用与重新挂载](examples/project/README.md#组件停用与重新挂载)修改 logic.arp，用 `cmake --build "$game/build"` 和 `cmake --install "$game/build" --prefix "$game/changed"` 发布到新目录，再运行 changed 下的程序。发布整个目录，不能只拿单个 exe。

需要机器可读的实际结果，或要在另一台机器上从自己的项目重发时，见[建项回执与干净重发](examples/project/README.md#建项回执与干净重发)。建项加 --receipt；已有可信模板项目用相同 --profile 加 --publish 和新目录，不带原始素材导入选项。

交付前把原始回执保存在包外，移动后用 `python scripts/verify_release.py "$out" "$receipt"` 核对文件。见[独立包校验与启动](examples/project/README.md#独立包校验与启动)。通过后再做目标机启动与回放；文件一致不能证明依赖齐全。

## 按任务选用

Windows 建项与重发会核对运行库和程序导入表。ARP-PROJECT-RUNTIME-* 或 ARP-RELEASE-MISSING 见[运行时依赖](examples/project/README.md#运行时依赖)。普通文件的回执校验不需要编译器。

Windows 发行后要替换图集或模型并保留整包校验能力，见[替换后的整包回执](examples/project/README.md#替换后的整包回执)。用 reimport.py --base-receipt 指定外部可信回执。成功时标准输出是新版整包回执；未指定则仅返回素材变更记录。

Windows 同骨架角色换色：[角色外观与材质绑定](examples/project/README.md#角色外观与材质绑定)。用 --pbr-rig 读取区段对应的材质，建项和发行包替换可分别传 --require-material。不要把材质索引、区段编号和挂点索引混用。

Windows 替换动作或同骨架角色：先按[重发骨架与挂点](examples/project/README.md#重发骨架与挂点)查场景 0 的关节名。skinned 和动画版 pbr3d 建项可重复传 --require-joint。保留项目的 rig.binding.json，换资源后用 --publish 检查骨架和所需动作。

Windows 发布 levels、levelpack 或 cooked：见[重发关卡与资源包](examples/project/README.md#重发关卡与资源包)。--publish 在新目录用暂存程序验证关卡切换、材质依赖或逐项加载。只对可信项目执行。--catalog 只查询元数据，不能证明 payload 完整。

Windows 地形制作与碰撞：按[重发地形与落地检查](examples/project/README.md#重发地形与落地检查)在本包制作 Ridge 和材质。建项时用 --terrain 传资源包；多地形时必须传 --terrain-id。pbr3d 和 physics3d 共享 terrain.binding.json 契约，重发时用相同的 UUID 对暂存包做真实加载。只对可信项目执行 --publish。

Windows 3D 项目换模型、贴图或动作后，先读[重发模型与骨骼动画](examples/project/README.md#重发模型与骨骼动画)。pbr3d 把场景 0 的动作名与地形选择保存到项目的 model.binding.json。--publish 会运行可信暂存宿主，scene3d 用 --scene，pbr3d 和 dock3d 用 --check-model。

Windows 下重发 sprite2d、mixed2d 或 skyrelay，--publish 会运行可信的暂存宿主 --check-sprites，核对已编译的精灵切片、序列帧和粒子资源。按[独立检查粒子和动画](examples/project/README.md#独立检查粒子和动画)复现错绑、修复旧工程或检查已移动的包。

换文案、改字库、换音乐后，先读[重发时检查字体和声音](examples/project/README.md#重发时检查字体和声音)。Windows 的 --publish 会检查绑定和暂存文件，ui、mixed2d、skyrelay 还会调用刚编译的项目程序 --font-characters。只对可信工程执行。

Windows 的 ui、sprite2d、mixed2d 和 skyrelay 重新发布前，保留项目根的 atlas.baseline.yaml。按[重发项目图集](examples/project/README.md#重发项目图集)核对切片身份、替换图片和迁移旧工程。--publish 会验证 Resource 输入和暂存包中的实际图集。

使用自己的 PNG 做按钮旁的图标，见[自有 PNG 制作菜单图标](examples/project/README.md#自有-png-制作菜单图标)。本包的 author_atlas.py 将 RGBA8 图片和显式切片清单送入 Resource，ui 模板用 --atlas 绑定，运行时用 --icon 选切片。替换同一图标不必重编宿主。

异步结果可能在对象替换后到达时，见[晚到的计分回调](examples/project/README.md#晚到的计分回调)。gameplay 演示在场景线程按弱引用和代次句柄重新确认接收者。

要固定 HUD 标记的逻辑像素距离，用 mixed2d 的[画布标记与相机同步](examples/project/README.md#画布标记与相机同步)。比较 --canvas 100 120 160 与 --canvas 50 120 160，再用 rotate 检查地图朝向。

需要在生成角色前判断场景是否适合当前宿主时，用 component 模板的[关卡启动检查](examples/project/README.md#关卡启动检查)。比较 --world zone、physics 和 shadows，按真实宿主服务填写 SceneRuntimeProfileComponent。

已有 Windows 发行目录，要更换图集或五贴图 GLB，见[重新导入发行素材](examples/project/README.md#重新导入发行素材)。使用 scripts/reimport.py 在新目录验证，原包保持不变。

给完整游戏换中文 HUD，见 [Sky Relay 中文计分](examples/project/README.md#sky-relay-中文计分)。从项目导出 --font-characters，复现缺字，按原绑定制作字体并独立发布。

需要可回放的随机目标和移动方向时选[按种子生成方向并移动](examples/project/README.md#按种子生成方向并移动)。用 mixed2d 的 --steer 对比相同种子、不同距离和零半径诊断。

用脚本组合旋转和计算跟随点时选[四元数插值与挂点旋转](examples/project/README.md#四元数插值与挂点旋转)。用 --turn 0.5 核对半程位置，追加 reverse 复现矩阵顺序错误。

要从 3D 动作读取挂点，选[查询骨骼挂点](examples/project/README.md#查询骨骼挂点)。先查 jointNames，再用 pbr3d 的 --time 与 --joint-point 比较两帧模型坐标。

已知骨骼位置，但角色移动或转身后挂点错位，选[从模型挂点到世界坐标](examples/project/README.md#从模型挂点到世界坐标)。用 --place 对照 modelPoint 和 worldPoint。

窗口缩放后点不到按钮时，先做[按窗口像素点击菜单](examples/project/README.md#按窗口像素点击菜单)，用 --click 对照命中边缘；运行时改分与中文标签仍使用模板的 Resource 字体。

处理菜单按键穿透、重复开始或场景收不到输入，选 [从菜单焦点到场景事件](examples/project/README.md#从菜单焦点到场景事件)。controls 的 --route 直接观察接收组件，--route-full 检查队列满。再用 gameplay 追踪回合事件、计时器和存档。

从脚本接口找用法，先看[总入口](../arp-start/SKILL.md)的“按脚本接口查项目”。在本包按返回的 section 和 create 创建项目，先读 entry.hostFile 里的 hostFunction，再根据 sites 修改项目的 logic.arp。mixed 的 setup 练习另用 setup.arp 替换默认脚本；不要在默认脚本上套用它的行号。已修改的项目用[玩法](../arp-gameplay/SKILL.md)的 sites 重查，再按对应练习重新发布运行。

给场景对象挂 ArpScript 行为时选 [脚本组件的挂载与更新](examples/project/README.md#脚本组件的挂载与更新)。用 --profile component，比较启用、停用、恢复、销毁时的位移与回调顺序。普通 mixed 是模块函数示例，不会自动更新组件。

组件能挂载但场景更新失败时，选[定位脚本组件运行错误](examples/project/README.md#定位脚本组件运行错误)。用 --diagnose invalid 复现并按钩子、行号追查输入，--diagnose valid 验证修复。

从场景读取出生点和名单，选[按场景配置生成角色](examples/project/README.md#按场景配置生成角色)。比较 component 的 --world local 和 --world server；这两个模式都不启动网络。

把输入传给角色、跟随相机和脚本，选[动作表驱动角色与脚本](examples/project/README.md#动作表驱动角色与脚本)。运行 component 的 --drive right，再用 focus 和 wrong-map 排查失焦及动作表切换。

从菜单恢复后误触发一次玩法，选[从窗口输入到脚本标记](examples/project/README.md#从窗口输入到脚本标记)。用本包 verify_window.py 的 --component 模式检查 UI 消费、长按、失焦和新按键。

需要跟随目标或切换视角时，选[相机移动与切镜历史](examples/project/README.md#相机移动与切镜历史)。用 --history move、pan、cut 和 resize 检查何时可以复用上次的位姿；示例只读写组件数据。

同一模板的 [脚本组件之间的事件](examples/project/README.md#脚本组件之间的事件) 使用 --events 5，验证目标 ID、延后派发、转发失败和同名新对象不会收到旧消息。

[换父节点与层级激活](examples/project/README.md#换父节点与层级激活) 也用 component。让标牌跟随升降台，对照 --hierarchy local 和 --hierarchy world。用 --hierarchy cycle 检查循环挂接拒绝。

要在旋转过的父对象上定位，选[旋转平台上的局部与世界姿态](examples/project/README.md#旋转平台上的局部与世界姿态)。用 component 的 --pose local 指定相对偏移，--pose world 指定世界目标；--pose wrong-space 复现坐标系混用。

[组件停用与重新挂载](examples/project/README.md#组件停用与重新挂载) 用 --motion replace 暂停、恢复再替换移动行为。对象一直激活，只有重新挂载时组件身份和状态才重置。

[主场景切换与取消](examples/project/README.md#主场景切换与取消) 用 component --scenes roundtrip 演示脚本请求与宿主帧边界提交。用 cancel 验证提交前取消，missing 检查工厂缺失。

要从项目文件加载关卡，选择 [levels 文件关卡](examples/project/README.md#从资源文件切换关卡)。用 --profile levels，修改第二关的出生点，验证文件损坏或项目校验失败时仍能更新原场景。

场景引用外部材质时，使用 [levelpack 场景与材质依赖封包](examples/project/README.md#场景与材质依赖封包)。由组件字段生成依赖，发布到新目录后从独立游戏读回材质参数。

需要异步读包时用 [levelpack 异步加载与取消](examples/project/README.md#异步加载与取消)。比较 --async、--cancel-retry 和 --reject 的回调次数与提交状态。

同一关卡整包更新时，按 [levelpack 更新场景资源包](examples/project/README.md#更新场景资源包) 用项目的 PackLevel.exe --roughness 制作候选包，再运行 --update。资源提交后仍需校验对象与材质绑定；候选失败时应继续使用旧场景。

更换项目中的音乐或音效时，选 audio 模板，按[在项目中重新制作音效](examples/project/README.md#在项目中重新制作音效)使用项目自带的 CookAudio，区分带循环点的 PCM 和保留原始数据的提示音包。

独立 2D 地图选 [TileMap 地图加载与碰撞](examples/project/README.md#tilemap-地图加载与碰撞)。用 `--profile tilemap` 从本包创建工程，编辑 map.yaml 和 room.yaml，对照原版墙格和改版通道的碰撞结果。

带动画的地图选[从 Copperlight 提取动画地图](examples/project/README.md#从-copperlight-提取动画地图)。在安装版中加 `--tile-room examples/dungeon`，或提供自己制作的五文件目录。修改循环帧时长，对照同一时刻的切片和碰撞。

绘制同一地图见 [TileMap 的 RenderGraph 绘制](examples/project/README.md#tilemap-的-rendergraph-绘制)。用 --show 看地图，--render 跑隐藏窗口，再用本包的 RenderDoc 分析器验证两个图集切片。

需要从 ArpScript 查询 C++ 物理世界时做 [mixed2d 脚本物理查询](examples/project/README.md#mixed2d-脚本物理查询)。用 `--profile mixed2d`，分别改变位置与过滤掩码，比较两份独立发布包的命中数。

要由脚本挂精灵、播放动作和发射资源特效，做 [mixed2d 脚本精灵与粒子](examples/project/README.md#mixed2d-脚本精灵与粒子)。`--profile mixed2d --lesson sprites` 用默认素材运行七个对照，末行 JSON 标出脚本函数和 API。用 `--sprites world --show` 查看定格画面；换自有图集时去掉 --lesson。

动作结束后触发一次特效，选[序列帧结束后发射粒子](examples/project/README.md#序列帧结束后发射粒子)。对照 --sprites front 和 behind，检查同层遮挡；用 loop 复现循环动作永远等不到完成的问题。

要让脚本控制自己的素材，做 [mixed2d 换角色图集和粒子](examples/project/README.md#mixed2d-换角色图集和粒子)。用 --atlas 和 --timed-frame 绑定动作，用 --particle-slice 单独绑定特效，再按图集与相机的像素单位调整位置。

要判断路线是否可通行并找出挡路对象，做 [mixed2d 射线与形状扫掠](examples/project/README.md#mixed2d-射线与形状扫掠)。对照 `--cast ray` 和 `--cast sweep`，用 `--cast pick 0` 选最近的命中，缩小查询圆再试。

同一项目加 `--contact 4` 做 [mixed2d 刚体与接触事件](examples/project/README.md#mixed2d-刚体与接触事件)。脚本创建对象，C++ 按固定步同步姿态并派发首次接触，改变脚本计分后比较两次发布。

要让两个对象各自处理进入和离开，做 [mixed2d 碰撞与触发回调](examples/project/README.md#mixed2d-碰撞与触发回调)。比较 `--hooks collision` 折返与 `--hooks trigger` 穿过，改脚本速度再发布。

查询项目 ArpScript 函数及 C++ 带参调用见 [mixed 带参调用](examples/project/README.md#mixed-带参调用)。核对已安装宿主的 --describe，再通过 --reward 复现实参错误和脚本回溯。

已有 Windows 工程或不使用项目生成器，先看[直接接入 CMake](examples/project/README.md#直接接入-cmake)。用自有目标链接 ARP::Game，明确随游戏一起交付的模型、Shader 和运行库。

从零组合 3D 游戏用 [Dock Shift](examples/project/README.md#dock-shift) 的 `--profile dock3d`。用抵达与跌落两条输入路径追踪甲板的渲染、物理与判定。它是纯项目 C++ 示例，未绑定 Interpreter；单独诊断外部 GLB 用 `pbr3d`。

替换带骨骼的角色，先做[角色换动作](examples/project/README.md#角色换动作)。用本包的 `arp_skinned_sample.exe --input model.glb --inspect 0` 查看动作目录，按名称重新绑定。编译独立 `skinned` 模板后也可用 `MyGame.exe --inspect 0` 查询随项目发布的 rig.glb。

用项目自己的 GLB 创建关卡，见[外部角色与脚底对齐](examples/project/README.md#外部角色与脚底对齐)。`--profile dock3d --rig` 必须同时提供场景、片段、比例和脚底锚点；项目在生成的 pilot_binding.h 中维护它们。场景和片段可查，比例与脚底位置要由作者或项目明确声明。

独立 3D 项目改过构图或物体数量后，可用本包 scripts/analyze_pbr.py 的 `ARP_PBR_PROFILE=project` 分析标准 ScenePbr 帧。按 [3D Skill](../arp-3d/SKILL.md) 的项目级截帧步骤读各段投影和材质；本包的脚本与依赖可独立运行。

修改静态模型看[甲板换模与相机对照课](examples/project/README.md#甲板换模与相机对照课)。本包 `scripts/author_rig.py --deck signal` 生成四分段甲板，内置的 Resource 检查工具核对贴图绑定，再比较三份发布包的物理回放和截帧。

贴图只显示一种颜色、方向错误或法线光照异常时做[四色贴图与 UV 排查](examples/project/README.md#四色贴图与-uv-排查)。先确认 GLB 贴图，再检查顶点 UV0、切线方向和投影后的纹理采样。

第一次用 C++ 调 ArpScript，先做[初始化与再发布练习](examples/project/README.md#初始化与再发布练习)。`--profile mixed --lesson setup` 生成两个可独立运行的版本；对照 `before.arp` 和 `logic.arp`，区分没发布、没调用和入口不存在。

从零组合 2D 游戏用 [Sky Relay](examples/project/README.md#sky-relay) 的 `--profile skyrelay`。运行胜负回放，再改项目 `logic.arp` 的最后一条航道，追踪分数、提示音、粒子与存档。按[调用约束](references/api.md)检查资源、输入、字体与渲染。只需图形基线用 `sprite2d`。

查询这个模板里 ArpScript 能调用的原生方法，转入[玩法](../arp-gameplay/SKILL.md) 选择 `--host skyrelay`。模板只注册 arp_scene，绘制、声音和输入由项目 C++ 驱动。自定义脚本入口和返回列表的顺序见模板中的 Flight::step。

要学习在实际游戏中使用序列帧、粒子和字体，另建原航线项目，按[动画、粒子与字体对照课](examples/project/README.md#动画粒子与字体对照课)制作两个版本。用 `scripts/verify_feedback.py` 比较回放，追加 RenderDoc 参数验证画面。

中文游戏的界面优先参考[中文暂停菜单](examples/project/README.md#中文暂停菜单)。使用 `--profile ui` 和本包的字体工具，修改 ArpUI、动态得分、Cook 字集并独立发布。需要项目提供覆盖目标字符的 TTF/OTF，安装包不内置中文字体。

需要多边形碰撞体、比较射线和角色宽度或保留多次查询结果，用 [mixed2d 凸多边形与命中列表](examples/project/README.md#mixed2d-凸多边形与命中列表)。先跑 --polygon compare，再改半径验证。

关节、固定步同步和姿态读回，用 [mixed2d 关节与刚体姿态](examples/project/README.md#mixed2d-关节与刚体姿态)。比较 --joint free 和 slider，改限位并重新发布；--joint hinge --show 显示角度快照。

冷却、周期事件、菜单暂停与时间缩放，用 [mixed2d 计时器与补间](examples/project/README.md#mixed2d-计时器与补间)。先比较 --clock pause 和 --clock slow，再运行 --clock interrupt 看事件中断后的剩余步数。

脚本显示得分、飘字或场景文字，用 [mixed2d 脚本计分牌与中文字体](examples/project/README.md#mixed2d-脚本计分牌与中文字体)。先跑 --label 17 --show，再改 logic.arp 文案，用 --font-characters 导出字符域，复用 Resource 字体工件。

脚本创建声音组件、调音量或卸载音效，用 [mixed2d 脚本音效与停止](examples/project/README.md#mixed2d-脚本音效与停止)。对照 --sound stop、destroy 和 unload，改 logic.arp 看离线峰值变化。

循环音乐、音量组、位置音效和事件用 `--profile audio`。默认离线，`--device` 才尝试实际播放。Windows 可在 [WAV 制作与发布](examples/project/README.md#用自己的-wav)中用同一组素材创建 audio 与 skyrelay 工程。见[声音 Skill](../arp-audio/SKILL.md)。

暂停菜单、计分 HUD、键盘焦点和分辨率适配用 `--profile ui`。模板包含 ArpUI 文档、已 Cook 字体、授权和 gui_overlay 工件，按[UI Skill](../arp-ui/SKILL.md)验收。

TCP/HTTP 双人本地联机、状态快照和断线重连用 `--profile network`。项目自带 match.py，测试脚本不进 release。见[网络 Skill](../arp-network/SKILL.md)。

透视相机、受光网格和深度附件选 `--profile lit3d`，支持 `--shaders` 指定完整的 basic_forward 套件。见[模板运行与诊断](examples/project/README.md)。

要理解 2D 碰撞过滤，选 [physics2d](examples/project/README.md)，对同一个刚体分别执行 --query-layer actor 和 --query-layer terrain。先看查询是否成功，再读命中列表；零命中不是加载失败。

要模拟动态刚体落地并查询地形碰撞，使用 physics3d 和 --terrain，按[3D 物理项目](examples/project/README.md)部署高度场包。

单地块高度场使用 pbr3d，--model 提供一个五贴图材质，--terrain 指向独立的 terrain.arpkg 目录。运行时传 --terrain-id 和地形 UUID，详见[发布命令](examples/project/README.md)。

已有嵌入五贴图的静态或蒙皮 GLB 时，选 `--profile pbr3d --model "$Workspace/Five.glb"`。角色换为 Wave.glb，建项时追加 `--model-clip Wave` 验证场景 0 片段与材质，运行时传 `--clip Wave`，见[独立项目](examples/project/README.md)。该模板从包内复制项目宿主、资源接入代码和 Shader，通过 Resource 和 RenderGraph 在 Vulkan 窗口绘制。素材要求见 [arp-3d](../arp-3d/SKILL.md)，运行不依赖其他 Skill。只检查静态模型数据用 scene3d，CPU 姿态用 skinned。

自有 PNG 与切片清单用[从外部图集创建项目](examples/project/README.md#从外部图集创建项目)。`--profile sprite2d --atlas` 通过本包的 Resource 导入器检查切片，用 `--frame` 指定顺序与事件；不必改宿主或重画图集。

要单独调整某帧的停留时间，做[逐帧时长与音画联动](examples/project/README.md#逐帧时长与音画联动)。用 --timed-frame 逐条声明切片、事件和秒数，对照声音和粒子的触发时刻。

已有 sprite2d 项目时，在[总入口](../arp-start/SKILL.md)按“在自己的 C++ 项目里找调用”定位动画事件的两个消费者。回到上面的练习，把第二帧事件从 26 改成 126，验证只修粒子绑定时为何仍然没有声音。

脚步、落地或动作提示音用[动画事件触发音效](examples/project/README.md#动画事件触发音效)。sprite2d 可同时导入图集和一次性 WAV，用同一个或不同的帧事件驱动粒子和声音，离线比对采样位置后再试设备。

独立精灵项目可传入 `--profile sprite2d --shaders <目录>`，使用[渲染 Skill](../arp-rendering/SKILL.md)离线生成的完整 scene_2d_sprites 套件。

在 macOS 打包或验证独立应用，使用[Sky Relay 应用包](examples/project/README.md#macos-应用包)。此路径需要带制作资源的 Darwin SDK；目录检查和实际启动分开报告，目前尚无 Apple 实机证据。

安装包的 `share/ArpGame/target.json` 标识目标系统。Emscripten 与 Darwin 使用[目标平台示例](examples/project/README.md#目标平台)的 minimal 和 mixed。Web 包在 `webExceptions=wasm` 且带已制作素材时还支持 [Sky Relay 浏览器发布](examples/project/README.md#浏览器-webgpu)。它们不依赖 Editor 或 Player，不把一份 Windows 静态库复用于其他目标。

检查 Sky Relay 发行副本时，从本包运行 `node scripts/verify_skyrelay.cjs "$game/release" --check`。按[Web 发布预检](examples/project/README.md#web-发布预检)核对清单和 SHA-256，成功后再使用 Chrome 验收游戏。

使用 Windows MinGW 开发包、同版本 g++、CMake 3.24+、Ninja、Python 3.11+。从本包目录执行：

```powershell
python scripts/project.py "$ArpRoot" --check
python scripts/project.py "$ArpRoot" "$Workspace/My Game" --profile mixed
& "$Workspace/My Game/release/MyGame.exe"
```

用 --check 核对[公开头文件清单](references/public.json)、编译工具和安装路径。缺件时先修复安装；预检不等同于 ABI、链接或后端验证。

升级或搬迁后执行 `python scripts/project.py "$ArpRoot" --check --compile-headers`，在临时工程逐个编译清单内的头文件。成功返回 JSON 的 compiledHeaders；缺头文件报 ARP-PROJECT-HEADER-MISSING，配置或编译失败报 ARP-PROJECT-HEADERS-COMPILE，附 CMake 或编译器诊断。此检查不运行游戏，链接验证仍需构建并运行对应模板。

需要独立窗口与 Vulkan 精灵绘制时选 sprite2d，含图集与 Shader 部署、自定义 RenderGraph 清屏和 RenderDoc 捕获。其他模板有 minimal、physics2d、scene3d、mixed、skinned、cooked、gameplay 和 controls。使用 skinned 时通过 --rig 指定自己的动画 GLB；cooked 通过 --delivery 指定已封包的纹理目录；gameplay 用于生命周期、事件、状态转换、双时间域与跨场景存档；controls 用于键鼠重绑、设备输入、UI 消费与物理联动。脚本只向新目录创建项目。后续编辑和发布见[消费项目](examples/project/README.md)。[公开入口](references/api.md)限定各模板的依赖和生命周期。
