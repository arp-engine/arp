---
name: arp-start
description: Take an ARP game request from a source checkout or installed SDK through environment setup, project creation, automated verification, and delivery.
---

# ARP 游戏开发入口

## 从游戏需求到交付

AI 负责执行命令和处理结果。从用户描述中提取核心玩法、输入、胜负和交付目标，选择模板并记录可验证的结果。选择工作区时将源码、安装包、项目和发行目录分开。

1. 判断入口。源码根有 `CMakePresets.json`，安装根有 `share/ArpGame/target.json`。Windows 源码入口先准备环境，再编译、部署并验证 SDK。[arp-environment](../arp-environment/SKILL.md) · [arp-deploy-sdk](../arp-deploy-sdk/SKILL.md)
2. 已有 Windows SDK 时检查安装清单，准备缺失工具，用同一编译器跑 `project.py --check`。将环境阶段解析出的 Python、CMake、Ninja 和 MinGW 绝对路径用于后续命令。其他目标根据 SDK 清单进入对应平台流程。[arp-native-sdk](../arp-native-sdk/SKILL.md)
3. 查询模板并在新目录建项，按任务读领域 Skill，修改项目代码和素材。运行一轮原版回放，再用可重复的输入验证修改。用有效与无效输入检查关键规则，涉及画面时由 AI 捕获并回放 RenderDoc 帧。[arp-gameplay](../arp-gameplay/SKILL.md) · [arp-rendering](../arp-rendering/SKILL.md)
4. 发布到新目录，校验发布文件，从发布目录独立启动并复跑关键验收。交付项目与发行目录、启动入口和结果证据。[arp-run-debug-publish](../arp-run-debug-publish/SKILL.md)

## 检查已安装的 SDK

从安装根开始时，在包含 skills 和 share 的目录打开 PowerShell。安装包移到新位置后重新执行：

```powershell
$ArpRoot = (Get-Location).Path
$kit = python ./skills/arp-start/scripts/check_install.py "$ArpRoot" | ConvertFrom-Json
if ($LASTEXITCODE -or $kit.status -ne "ok") { throw ($kit | ConvertTo-Json) }
$kit.sdkTarget
Join-Path $ArpRoot $kit.nativeSkill
```

Windows 首次使用接着读[从安装根运行完整游戏](../arp-native-sdk/SKILL.md#从安装根运行完整游戏)。nativeSkill、projectTool 是相对安装根的导航信息，切换到目标 Skill 后再执行它的流程。ARP-INSTALL-MISSING 的 paths 指出缺件；缺少 share/ArpGame/target.json 时先核对所选目录，不能仅凭 editor 可启动判断 SDK 齐全。ARP-INSTALL-TARGET 表示清单缺版本、编译器或平台契约不符，换用同一版本的完整安装包。

先看安装包类型。运行 `python scripts/check_install.py "<安装根目录>"`。若返回 `profile=target-sdk`，这是专用目标 SDK，按 `sdkTarget.system` 进入[原生 SDK](../arp-native-sdk/SKILL.md) 的目标平台流程，不启动 Editor 或示例 Player。它与 Windows 制作工具分目录安装；不同平台的同名接口需要分别验收。

需要独立 C++ 宿主或已有示例不支持的项目逻辑时，使用 [arp-native-sdk](../arp-native-sdk/SKILL.md) 和安装版 ARP::Game；不要修改示例宿主或读取引擎实现。

## 第一次建项

1. 只在本包目录执行 `python scripts/check_install.py "$ArpRoot"`。先确定安装根和目标平台，失败时先处理返回的 diagnostic。后续操作使用用户工程目录，保留安装包原样。
2. 进入[原生 SDK 的模板查询与建项](../arp-native-sdk/SKILL.md#模板查询与建项)，用 --list-profiles 读取当前目标可选模板、必需素材和发布入口。Windows 下，空宿主选 minimal，ArpScript 行为选 component，脚本精灵和物理选 mixed2d，可玩的完整参考选 skyrelay 或 dock3d。
3. Windows 原生项目先在原生 SDK 包按建项指南执行 --check，确认 linkedProfile=minimal。安装检查和模板查询不能证明工具链与静态库兼容。
4. 需要具体调用时，回到本包用 `python scripts/coverage.py --profile component --feature set_enabled` 查项目位置。把模板名和 API 换成当前任务对应的值。核对平台和宿主，修改项目副本后重新发布，独立启动整份发布目录。

## 先选一条制作流程

把 Demo 当作引擎用法示范。先找到目标功能的输入资源、公开 API 和可验证的输出，在项目副本里改一处，再用相同输入比较结果。记录项目自己的规则和限制。除非需求有性能预算或已观察到卡顿，完成基本运行验证后就进入下一个制作环节；压力测试与优化单独走性能 Skill。

项目宿主发布前检查资产入口。模型、纹理、音频等游戏资产由 Resource 导入加载；渲染资源由 RenderGraph 管理。作为项目代码的 ArpScript 可以按 [原生 SDK](../arp-native-sdk/SKILL.md) 示例在构建时嵌入，由 Interpreter 执行。不要把裸读 assets 下的脚本当成资源系统的替代方案。每次在新的发布目录检查依赖，避免旧文件掩盖漏装。

| 要学什么 | 示例与修改位置 | 怎么确认 |
|---|---|---|
| 在脚本里挂精灵、播动画和发射粒子 | [原生 SDK](../arp-native-sdk/SKILL.md) → `--profile mixed2d --lesson sprites`。检查末行 cases，再用 `--sprites local --show` 打开定格画面。 | 对象移动时局部粒子跟随，世界粒子不动。暂停时只有角色切片改变。比较 front 和 behind 区分没发射与被遮挡。 |
| 用自己的角色图集与独立粒子切片 | [原生 SDK](../arp-native-sdk/SKILL.md) → mixed2d 换角色图集和粒子。导入素材，再改 logic.arp 中的位置。 | 同一切片可出现多次，粒子不必是动画帧。对照局部与世界坐标检查遮挡。 |
| 调整序列帧节奏，让音效和粒子同步延后 | [原生 SDK](../arp-native-sdk/SKILL.md) → 逐帧时长与音画联动。--timed-frame 为每个切片指定事件和秒数。 | 第一帧从 0.125 秒改为 0.25 秒，firstCueFrame 从 6000 变为 12000，音效和粒子各触发一次。 |
| 修改游戏键位并持久化 | [原生 SDK](../arp-native-sdk/SKILL.md) → Sky Relay 保存方向键设置。分开配置玩家按键与回放输入。UI 消费见[输入](../arp-input/SKILL.md)。 | 同一航线用旧键得 2 分，改投 W/S 得 8 分。冲突设置不覆盖旧档。 |
| 从存档继续一局 | [玩法](../arp-gameplay/SKILL.md) → 回合事件与存档。观察 Results 初始化、下一场景接收事件和条件保存。 | 保存 83 分，续局增加 14 分，重开应为 97。越界或坏档不得改写原文件。 |
| 拿到封包但不知道资源 UUID | [资源](../arp-resources/SKILL.md) → 查询发行目录。用 [原生 SDK](../arp-native-sdk/SKILL.md) 的 cooked 模板查询同一份发行资源。 | 先核对类型与依赖，再按实际 UUID 加载并比较内容版本和释放结果。 |
| 用自己的 WAV 做循环音乐与提示音 | [原生 SDK](../arp-native-sdk/SKILL.md) → 用自己的 WAV。先接到 audio，再用同样的素材制作 Sky Relay。 | 比较循环点、静音前后的事件峰值与两个发行包内音频哈希。设备回调另验。 |
| 用逐帧 PNG 做动画和特效 | [资产](../arp-assets/SKILL.md) → 散图制作。修改 frames.json，声明名字、轴心、像素单位和列数，再用[原生 SDK](../arp-native-sdk/SKILL.md)的外部图集流程。 | 改列数只改变图集中的位置，不改变项目的动作次序。分别核对帧事件、粒子与截帧切片。 |
| 已有 CMake 工程接入 3D | [原生 SDK](../arp-native-sdk/SKILL.md) → 直接接入 CMake。沿用自己的目标名和 main，部署 SDK 运行库与离线 Shader。 | 不依赖项目生成器。移出发布目录，验证模型加载、片段采样和错误诊断。 |
| 从零写 ArpScript 规则 | [玩法](../arp-gameplay/SKILL.md) → 五步回放。学会定义状态、逐步输入和结算，不需要窗口或美术素材。 | 改连击奖励，始终走完五步、命中四次，得分从 8 变到 10。 |
| 第一次用 C++ 调用 ArpScript | [原生 SDK](../arp-native-sdk/SKILL.md) → `--profile mixed --lesson setup`。比较两个脚本，给场景增加一个检查点。 | 先定位缺失的入口，再比较两次发布；只在新包调用 setup 后出现第二个对象。 |
| 给场景对象挂脚本 | [原生 SDK](../arp-native-sdk/SKILL.md) → component。用场景固定步与普通更新推进对象，第二帧停用，第三帧恢复。 | 位移 1,1,2，start 只一次。改速度后位移 2,2,4；销毁后 live=0。 |
| 按场景配置生成角色 | [原生 SDK](../arp-native-sdk/SKILL.md) → component。比较 --world local 和 server，再改宿主的 facts.spawnPoint。 | 两种模式分别生成 1 和 2 个角色；改出生点只改变坐标。 |
| 按住 D 持续移动，空格只触发一次 | [原生 SDK](../arp-native-sdk/SKILL.md) → component，运行 --drive right。用[输入](../arp-input/SKILL.md)核对角色与菜单的动作表。 | 角色 X 为 1,2,2，脚本标记留在 1；改为 focus 时角色停在 1。 |
| 从菜单恢复时防止空格穿透 | [原生 SDK](../arp-native-sdk/SKILL.md) → 从窗口输入到脚本标记。用 verify_window.py --component 检查同一按键的归属。 | 菜单消耗按下、重复和松开；再次按键才触发 DropPin.on_event。 |
| 区分跟随、转向和切镜 | [原生 SDK](../arp-native-sdk/SKILL.md) → component。用 --history move 和 pan 对照位置与目标；用[玩法](../arp-gameplay/SKILL.md)查 arp_core.Vec3。 | 改相机位置时只有 current 改变；cut 和 resize 均报告 valid=0。 |
| 在脚本组件间发送事件 | [原生 SDK](../arp-native-sdk/SKILL.md) → component，运行 --events 5。 | 第二次派发接收方才得到 5，发送方和同名新对象均为 0。 |
| 切换或取消主场景，管理临时场景引用 | [原生 SDK](../arp-native-sdk/SKILL.md) → component，运行 --scenes roundtrip 和 --scenes cancel。 | 往返时代次依次为 1,2,3，取消时保持 1,1,1。 |
| 从 Resource 加载关卡文件并切换 | [原生 SDK](../arp-native-sdk/SKILL.md) → levels，改 garden.yaml 再发布。 | 第二关出生点从 6 改为 9。无有效出生点时保留第一关并报告原因。 |
| 场景与材质一起封包 | [原生 SDK](../arp-native-sdk/SKILL.md) → levelpack，用项目工具 PackLevel.exe 生成新包。 | 读取绑定材质的粗糙度；缺少材质文件时拒绝加载。 |
| 异步加载资源包、取消与重试 | [原生 SDK](../arp-native-sdk/SKILL.md) → levelpack，运行 --async、--cancel-retry 与 --reject。 | 已接收的请求各完成一次，提交拒绝没有回调，取消不留下半套资源。 |
| 更新整份场景资源包并保留旧版直到验证通过 | [原生 SDK](../arp-native-sdk/SKILL.md) → levelpack --update。 | 新包损坏或组件约定不符时仍可使用原场景；成功后旧场景与材质均释放。 |
| 单独暂停、恢复、移除并重挂行为 | [原生 SDK](../arp-native-sdk/SKILL.md) → component，运行 --motion replace。 | 对象持续激活，位移依次为 1,1,2,1，验证恢复保留状态、重挂清空状态。 |
| 给对象换父节点、保持世界位置、随父节点停用 | [原生 SDK](../arp-native-sdk/SKILL.md) → component，比较 --hierarchy local 与 --hierarchy world。 | 标牌移到升降台时，保留局部偏移则世界 x 从 12 到 32，保留世界位置则仍是 12。 |
| 了解脚本用了哪些引擎接口 | [玩法](../arp-gameplay/SKILL.md) → 项目函数与静态引用。查询 logic.arp，在项目副本中删掉 `actor.set_active(false)` 再查。 | 仍注册并导入 arp_scene，两个调用位置只剩创建对象一处。对照纯计算的 division.arp，应为零处。 |
| 从脚本查询 2D 物理世界 | [原生 SDK](../arp-native-sdk/SKILL.md) → mixed2d 脚本物理查询。宿主创建静态圆，脚本定义查询范围和类别。 | x 从 0 改为 2，命中数从 1 变为 0。将脚本的 mask 改为 4 再发布，原点也不命中。 |
| 检查路线并找到挡路对象 | [原生 SDK](../arp-native-sdk/SKILL.md) → mixed2d 射线与形状扫掠。比较 --cast ray、--cast sweep 和 --cast pick 0。 | 线段只碰到 Far，圆先碰到 Near。删除并重建同名对象后，旧命中无法解析。 |
| 让脚本处理首次碰撞 | [原生 SDK](../arp-native-sdk/SKILL.md) → mixed2d 刚体与接触事件。分别用 --contact 4、2、-2 启动。 | 快速接触 7 分，慢速 3 分，反向 0 分。只改脚本奖励，接触时刻应不变。 |
| 撞墙折返或穿过触发区 | [原生 SDK](../arp-native-sdk/SKILL.md) → mixed2d 碰撞与触发回调。比较 --hooks collision 和 --hooks trigger。 | 双方各记录一次进入和离开。只改脚本反向速度，观察碰撞后的落点。 |
| 把瓦片地图装入独立项目 | [原生 SDK](../arp-native-sdk/SKILL.md) → tilemap。把一格墙改为地板，验证探针，移动视口。 | 墙格命中从 1 变为 0；移出区块后碰撞体数量归零。 |
| 绘制地图并验证切片 | [原生 SDK](../arp-native-sdk/SKILL.md) → TileMap 的 RenderGraph 绘制。复用上面的工程及资源，运行 --render 或 --show。 | 一次绘制两个实例。对比两版 RenderDoc 回放，只有第二格的切片与碰撞改变。 |
| 在自己的项目中使用 Copperlight 动画地图 | [原生 SDK](../arp-native-sdk/SKILL.md) → 从 Copperlight 提取动画地图。用 --profile tilemap --tile-room examples/dungeon，改 room.yaml 中第一帧时长。 | 0.20 秒时第一帧由 0 个实例变为 4 个；两版都是 128 个碰撞体。 |
| 把 2D 游戏发到浏览器 | [原生 SDK](../arp-native-sdk/SKILL.md) → 浏览器 WebGPU。使用带 Wasm 异常支持和已制作素材的 Emscripten SDK，生成 Sky Relay。 | 本地 HTTP 验证触摸、胜负回放、存档重开、音乐静音与得分音效。Node 无窗口测试不证明浏览器绘制或播放。 |
| Web 更新后仍显示旧资源或启动失败 | [原生 SDK](../arp-native-sdk/SKILL.md) → Web 发布预检。先检查本地发行清单，排除缺文件和版本混用。 | 对比原发布目录与部署副本的 manifestSha256，再检查同源缓存和浏览器错误。 |
| 用自己的 C++ 宿主做 2D 游戏 | [原生 SDK](../arp-native-sdk/SKILL.md) → Sky Relay。跟踪 `logic.arp` 的得分事件怎样更新字体 HUD、声音、动画和粒子，改一条航线并调整回放输入。 | 先在原航线用新档跑 clear 和 idle，验证胜负和最高分；重编安装后重测。 |
| 只修改 2D 游戏表现 | [原生 SDK](../arp-native-sdk/SKILL.md) → Sky Relay 动画、粒子与字体对照课。调整帧时长、得分火花和计分文字。 | 同一航线仍得 8 分，事件数与发射量减半。用 RenderDoc 对照具体帧、火花和字形。 |
| 给游戏制作或替换字体 | [UI](../arp-ui/SKILL.md) → 字体替换与缺字练习。用 TTF/OTF 和实际文本生成字体资源，保留动态数字和空格。 | 先验证源字体覆盖范围，再验证发布后的字集、菜单和 HUD；不要手写字形图集。 |
| 制作中文菜单和动态得分 | [原生 SDK](../arp-native-sdk/SKILL.md) → 中文暂停菜单。使用项目的中文字体，分别改 UI 文档和 C++ 数据绑定。 | 用缺字负例、新包分数和重置焦点验证。不要把 Sprite 的 ASCII 文字路径当成中文 UI。 |
| 在 Editor 制作、修改、独立发布 | [运行与发布](../arp-run-debug-publish/SKILL.md) → Copperlight 第一课。从配置找到波次脚本，发布两份不同的游戏。 | 第 20 帧存活数从 3 变成 5，用新预期检查旧包必须失败。 |
| 在游戏中替换一份资源 | [运行与发布](../arp-run-debug-publish/SKILL.md) → Copperlight 第二课。沿着开局事件追到音频资源 ID，替换 WAV 并重新发布。 | 新包内的音频和清单都与独立 Cook 一致，旧包不同，玩法回执不变。 |
| 用物理和渲染共同构建 3D 关卡 | [原生 SDK](../arp-native-sdk/SKILL.md) → Dock Shift。跟踪 `dock3d.cpp` 的 route 怎样同时决定甲板外观与碰撞，再改动一段路线。 | 先验证 cross 抵达和 fall 跌落；改路线时同步修改转向输入，重跑两条路径。 |
| 换角色后找不到动作 | [原生 SDK](../arp-native-sdk/SKILL.md) → 角色换动作。用 `--inspect` 查询导入后的片段，再绑定项目实际使用的名称。 | 复现旧片段被拒绝；修正后对比同一帧的手臂姿态和两条物理回放。 |
| 外部 GLB 缺贴图或材质被拒绝 | [3D](../arp-3d/SKILL.md) → 五贴图 PBR 材质预检。静态用 --pbr，带骨骼用 --pbr-rig。 | 读 material 和 missing，按材质的槽位索引找到实际纹理与图片，再修复导出。 |
| 外部角色悬空或陷地 | [原生 SDK](../arp-native-sdk/SKILL.md) → 外部角色与脚底对齐。声明模型比例和导入空间锚点。 | 分开检查物理回放和蒙皮网格的屏幕投影，不能用通关代替对齐证明。 |
| 换 3D 模型和相机 | [原生 SDK](../arp-native-sdk/SKILL.md) → 甲板换模与相机对照课。重制静态 GLB，核对 PBR 材质后调整视点。 | 先只换模型，再只移动相机。比较分段数和截帧，两条物理回放应各自保持不变。 |
| 3D 贴图变成纯色或镜像 | [原生 SDK](../arp-native-sdk/SKILL.md) → 四色贴图与 UV 排查。生成方向校准图并重新发布 GLB。 | 检查顶面 UV、切线和实际呈现的四色次序，不能仅以加载成功判断。 |

先运行原版，记录输入和输出。一次只改一个制作目标，重建或重新发布，再复现一次错误并修复。迁移到新游戏时保留公开接口与资源约束，替换示例自己的规则、输入记录和成功条件。性能专项仅在有预算或具体问题时进入。

## 从 Demo 找可移植的做法

从 Copperlight 的 physics_area.arp 和 foundation.arp 学习多边形和物理查询，转到[原生 SDK](../arp-native-sdk/SKILL.md)的 mixed2d 凸多边形练习。用 --polygon compare 对照射线和有宽度的圆形扫掠。

参考 Copperlight 的 physics_area.arp 建立 2D 关节，在[原生 SDK](../arp-native-sdk/SKILL.md)选 mixed2d 关节练习。比较 --joint free 和 --joint slider，核对脚本状态与场景终态。

在 Copperlight 的 flow.arp 和 waves_hud.arp 中看到暂停和补间，选[原生 SDK](../arp-native-sdk/SKILL.md)的 mixed2d 计时器练习。对照 --clock run、pause、slow 和 interrupt 的每帧输出。

参考 Copperlight 的 waves_hud.arp 制作动态场景文字，转到[原生 SDK](../arp-native-sdk/SKILL.md)的 mixed2d 计分牌。用 --label 17 --show 显示，再从脚本导出字集并重发中文字体。屏幕控件选[界面](../arp-ui/SKILL.md)。

想从 Copperlight 的 flow.arp 学声音？在[原生 SDK](../arp-native-sdk/SKILL.md)选 mixed2d 的 --sound，分别验证脚本停止、销毁对象和播放中卸载。要监听设备或做空间混音，转到[声音](../arp-audio/SKILL.md)。

在本 Skill 目录查询[制作任务矩阵](references/coverage.json)。先看 `lessons` 的修改建议和 `boundary` 的适用条件，再按 `skill` 打开对应包的 `workflow` 和 `example.guide`。例如：

```powershell
python scripts/coverage.py --demo skyrelay --scope project --module animation
python scripts/coverage.py --demo skyrelay --profile sprite2d
python scripts/coverage.py --demo copperlight --scope sample
python scripts/coverage.py --demo copperlight --profile mixed2d
python scripts/coverage.py --demo copperlight --feature shape_cast_into
python scripts/coverage.py --demo copperlight --feature play_resource --scope project
python scripts/coverage.py --demo copperlight --feature SpriteTextComponent.set_text
python scripts/coverage.py --demo copperlight --feature TimerComponent.start_timer
python scripts/coverage.py --demo copperlight --feature Joint2DComponent.initialize_joint
python scripts/coverage.py --demo copperlight --feature ShapeDesc.set_points
python scripts/coverage.py --demo copperlight --feature dungeon.tilemap.yaml
python scripts/coverage.py --demo skyrelay --feature sprite_binding.h
python scripts/coverage.py --demo dockshift --feature Character::bind
python scripts/coverage.py --demo dockshift --scope tool
```

手上已有 API 或文件名时，组合 `--demo` 和 `--feature`。除任务 ID、标题外，还会匹配该游戏的教学说明、公开接口、项目章节、编辑文件、头文件和脚本调用。先看 `lessons` 里对应游戏的说明，再看 `project` 中的独立练习。例如搜 shape_cast_into，从 Copperlight 的 combat.arp 找到 mixed2d 扫掠练习。这里只查随包索引，不扫描游戏源码，不能由命中推断宿主已注册接口。

`--host` 是操作所在的宿主，`--scope` 是能复用到哪里。只找独立项目配方选 `project`，只改示例选 `sample`。另有制作或检查工具 `tool`、编辑器 `editor`、只查目录 `metadata`、待验证平台 `pending`。同一 Demo 的关联配方不一定是该游戏正在调用的实现。可组合 `--feature`、`--interface`、`--skill`、`--platform`、`--priority`、`--gap`。无匹配退出 1，目录或报告损坏退出 2。

想改代码时看 `project`，不要只运行 `example.command` 的预编译工具。转到 `project.skill` 目录，按 `guide` 的 `section` 准备 `requires` 所列输入。PowerShell 中 `$ArpRoot` 是安装根，`$Workspace` 是可写目录，`$game` 是尚不存在的工程绝对路径。先按 `create` 创建项目，再按 `run` 运行；改项目副本里的 `edit`，重建、重新安装后对比结果。同一创建命令只需执行一次。sprite2d 的默认配方可共用一份项目，分别改 sprite_binding.h 的帧表与 spark.yaml 的特效参数。带 --atlas 的外部图集配方要换一个工程目录。

统计分母为筛选后的登记任务，不是所有引擎符号。interfaces、workflow、example 分别统计该宿主的公开入口、具体指引和带正反验收的示例。示例命令从对应 Skill 目录运行，变量、准备步骤和反例见其 guide。

### 按原生头文件查项目

从 Windows 安装版的本 Skill 目录执行。清单来自 ARP::Game 的公开头文件声明，不包含为编译而安装的全部依赖。模块名以清单分组为准；按路径搜索用 --feature。

```powershell
python scripts/coverage.py --native-api --summary
python scripts/coverage.py --native-api --module resource --feature resource_domain.h
python scripts/coverage.py --feature resource.async
python scripts/coverage.py --native-api --gap no-project-example
python scripts/coverage.py --native-api --gap other-platform
python scripts/coverage.py --native-api --feature sprite_animator.h
python scripts/coverage.py --native-api --feature gui_renderer.h
python scripts/coverage.py --native-api --feature generated_shader_artifact_set.h
```

第二条应列出异步贴图、材质依赖和按视口流送。根据 projects 中的 task 查到第三条的完整配方，去 [原生 SDK](../arp-native-sdk/SKILL.md) 按 section 构建。封包和 UUID 来自 [资源](../arp-resources/SKILL.md)，不要用扫描文件名代替资源目录。

other-platform 单独列出非 Windows 接口。browser_save_slot.h 仅在 Emscripten 目标声明 BrowserSaveSlot；用 --platform web --feature core.web-save 查对应示例，不加 --native-api。Windows 存档使用 gameplay 模板的 VersionedYamlStore。查询 generation_pool.h 可找到晚到的计分回调和槽位复用练习。

当项目返回 sites 时，它只列出与当前头文件直接对应的调用；完整流程仍在 steps 中。查 gui_renderer.h 可定位到 ui.cpp 中的 declareGraphInputs 和 recordPass；查 generated_shader_artifact_set.h 看 scene_materials.h 如何验证离线工件。没有 sites 表示只有项目级关联，不代表该项目调用了头文件中的所有 API。需要项目实际行号时，用 --profile ui --feature gui_renderer.h --project-dir "$game" 核对生成文件。

最后一条中选择 animation.timed-feedback。先在项目配方的 skill 里按 requires 制作 WAV，再执行 create、run。想单独验证时，check.command 和 check.guide 相对于 check.skill，只有这条命令对应 check.success 和 check.failure。比如动画事件回调可能用动画包的预编译工具检查，而修改代码应在原生 SDK 创建的项目中完成。不要在一个包里直接调用另一个包的脚本。

withProject 表示某个 Windows 独立模板配方明确引用此头。no-project-example 表示没有登记这种关系；不等于文件无法使用。传入 --junit 后，withVerifiedRecipe 只表示关联配方至少一个通过，不代表整个头文件的所有声明已验证。无证据时为 null。使用 --gap unverified-recipe 找到有配方但没有通过记录的头。原生清单缺失时重新安装 Windows 制作包；不要从其他平台或内部头文件推断公开接口。

### 在自己的 C++ 项目里找调用

在本包执行第一条，按 API 找到声音和动画联动的做法。按配方的 skill、requires、create 建好工程后回到本包，把 $game 设为项目目录（不是 release 目录）。

```powershell
python scripts/coverage.py --profile sprite2d --feature AudioCuePresenter::present
$r = python scripts/coverage.py --profile sprite2d --feature animation.timed-feedback --project-dir "$game" | ConvertFrom-Json
$r.capabilities[0].project.steps | Format-Table file,line,api,purpose -Wrap
```

steps 按阅读顺序串起 Resource、事件处理、固定步、RenderGraph 和呈现；每一步说明为何调用。先看 SpriteAnimator::events，再跟随相同事件号找到两个消费者。按[原生 SDK](../arp-native-sdk/SKILL.md)的“逐帧时长与音画联动”做重绑定练习。

已有 cooked 项目时，改用 `python scripts/coverage.py --profile cooked --feature resource.stream --project-dir "$game"`，按视口增量、异步取得、派发和释放阅读。把 resource.stream 换成 resource.material-binding，比较先释放材质和最后释放贴图的两次 reset。目录顺序不是地图顺序或材质贴图绑定。

查菜单按键为何没有启动回合，用 `python scripts/coverage.py --profile controls --feature input.consume --project-dir "$game"`。在独立的 gameplay 项目里，换成 `--profile gameplay --feature scene.events` 并传入该项目的目录，追踪从 Begin 到结算的两次派发。做修改练习见[原生 SDK](../arp-native-sdk/SKILL.md)。

菜单命中或分数异常时，用 `python scripts/coverage.py --profile ui --feature ui.pointer --project-dir "$game"` 定位坐标换算和控件事件。换成 ui.score-binding 查标签更新，ui.chinese-menu 查字集制作，ui.world-anchor 查相机投影。

3D 项目用 `python scripts/coverage.py --profile pbr3d --feature 3d.character --project-dir "$game"` 查看资源、骨架、相机和 RenderGraph 顺序。静态模型换成 3d.scene，地形换成 3d.terrain。蒙皮模型建项需 --model-clip，运行时还要 --clip。CPU 采样和混合在 skinned，不能替代 GPU 验收。

查总线混音用 `--profile audio --feature audio.mixer`，查重连和重复序号用 `--profile network --feature network.sync`。追加 --project-dir 并传入相应的项目目录，可从资源和消息入口追到回收或关闭。

查固定步与过滤用 `--profile physics2d --feature physics.dynamic`，查地形加载、接触和解绑用 `--profile physics3d --feature 3d.physics`。地图项目用 `--profile tilemap`，按 2d.tilemap-project、2d.animated-map 或 renderer.tilemap 区分碰撞、动画采样和绘制。

查场景生命周期用 `--profile minimal`，从文件恢复关卡用 `--profile levels`，查整包制作与切换用 `--profile levelpack --feature scene.package-update`。后者的 run 含制作与更新两条命令，制作失败时不能继续。

**用报错定位脚本组件。** --feature 也匹配示例登记的失败诊断。已有 component 项目时，从本包目录执行：

```powershell
$r = python scripts/coverage.py --profile component --feature ARP-SCRIPT-COMPONENT-HOOK-SIGNATURE --project-dir "$game" | ConvertFrom-Json
$r.capabilities[0].project.steps | Format-Table file,line,api,purpose -Wrap
```

沿 component.cpp 的安装、加载和绑定，找到 logic.arp 的 Drift.on_fixed_update，再回到宿主读位置和销毁对象。签名已改坏时可能先报 ARP-COVERAGE-NATIVE-ANCHOR；对照 expected 中的声明修复 dt 类型，或去掉 --project-dir 查原模板步骤。改脚本后需要重新编译发布，不能只重启旧程序。另可按 ARP-MAIL-AMOUNT、ARP-HIERARCHY-CYCLE、ARP-MOTION-REQUIRED、ARP-VISIT-FACTORY 定位各自的练习。

**指定一个项目练习。** 从 --scope project 的结果取完整 id，使用 --recipe 精确匹配。省略 --project-dir 可先查 create、run、example 和 steps，再对照项目中的真实行号。以下命令彼此独立，目录应指向对应项目：

```powershell
python scripts/coverage.py --recipe engine.interpreter --project-dir "$defaultGame"
python scripts/coverage.py --recipe script.mixed-setup --project-dir "$setupGame"
python scripts/coverage.py --recipe script.mixed2d-sprites --project-dir "$game2d"
python scripts/coverage.py --recipe 3d.direct-cmake --project-dir "$room"
```

- 默认 mixed 的 logic.arp 提供 create 和 reward；--lesson setup 会将同名文件替换为 setup 版，查 updated 时选择 script.mixed-setup。--profile mixed 可列出所有练习；混合不同脚本模板定位时会报告 ARP-COVERAGE-NATIVE-VARIANT，请按 --recipe 选择，不根据文件内容猜版本。
- mixed2d 需要定位哪段脚本就选对应练习，如 script.mixed2d-label 查字体、script.mixed2d-sound 查停止及卸载、script.mixed2d-hooks 查碰撞回调。steps 也会标明互斥模式的分支，并不表示每次都经过全部步骤。
- 直接接入 CMake 的工程没有 --profile。3d.direct-cmake 对照示范工程的 CMakeLists.txt 和 main.cpp。已有工程若改了文件名或目标名，省略目录，对照 find_package、ARP::Game、运行库和着色器部署等步骤，不需要为查询而重命名目标。

指定目录后，以去掉首尾空白的整行 anchor 查找，line 从 1 开始；这不是 CMake、C++ 或 ArpScript 语义分析或运行追踪。ARP-COVERAGE-NATIVE-FILE 表示项目文件缺失或超出目录。ARP-COVERAGE-NATIVE-ANCHOR 表示行已改写或不唯一；去掉目录参数，按 api 和 purpose 在自己的实现中核对。ARP-COVERAGE-NATIVE-UNMAPPED 表示该练习没有登记步骤。

### 按脚本接口查项目

在 Windows 安装版的本 Skill 目录运行。先用目标宿主筛选，再用实际反射模块名限制同名方法：

```powershell
python scripts/coverage.py --script-api --summary
python scripts/coverage.py --script-api --host mixed2d --feature RigidBody2DComponent.initialize_body
python scripts/coverage.py --script-api --host mixed2d --module arp_scene2d --feature initialize_body
python scripts/coverage.py --script-api --host mixed --module arp_scene2d --gap unbound
python scripts/coverage.py --script-api --host mixed2d --gap no-project-example --summary
python scripts/coverage.py --script-api --host mixed2d --module arp_scene2d --feature GameClock.setPaused
```

仅盘点随包反射目录的方法和函数，以模块限定名计数。不指定宿主时 registered 统计至少一个登记宿主注册的方法。指定后以该宿主为准。第二条中编辑器属性模块的同名方法是 unbound，运行时 arp_scene2d 的方法可注册调用；只有后者关联刚体项目。用 `python scripts/coverage.py --feature script.mixed2d-contact` 查看创建和运行步骤，再到[玩法](../arp-gameplay/SKILL.md)核对参数、服务与前置条件。注册不保证组件工厂、资源或世界已经就绪。

以最后一条为例，读取 `symbols[].projects[]`：

1. 转到返回的 skill（[原生 SDK](../arp-native-sdk/SKILL.md)），按 guide 和 section 准备环境，在新目录执行 create。entry.hostFile 和 hostFunction 指向项目的 mixed2d.cpp 中的 timeline。先看宿主何时派发事件，再看暂停发生在哪个阶段。
2. entry.scriptTemplate 是包里的 mixed2d.arp，edit 是项目里的 logic.arp。sites 给出 clock_input 和 Countdown.on_event 的调用行（从 1 开始）。反过来知道函数名时，可在本包查 `python scripts/coverage.py --feature clock_input`。sourceSha256 只对应原模板；改过脚本后转到[玩法](../arp-gameplay/SKILL.md)用 sites 重查。
3. run 运行事件中途暂停的变体。check.command 是含创建步骤的独立验收命令，对应 check.success 和 check.failure；不要在已有项目中重复创建，或用帧开始暂停的预期检查中途暂停。

withProject 要求配方明确关联方法，且在指定脚本函数里存在经编译确认的绑定。no-project-example 表示该宿主已注册但没有这种关联，不等于没人使用。unverified-recipe 表示已有配方，未提供通过证据。附加 --junit 后，withVerifiedRecipe 按至少一条关联配方通过计数，不是逐方法运行追踪；无报告时该统计为 null。缺少 script-inventory.json 时使用完整的 Windows 制作包，不能套用到其他平台。

核对安装证据时运行 `python scripts/coverage.py --junit release.xml --summary`，可重复传入同一版本的报告。`byScope` 按适用范围给出筛选后的任务数、通过数和未知数。只有对应测试通过且输出包含任务要求的整行 `ARP-EVIDENCE` 标记，才计入 installed。无报告时结果未知，运行示例不需要报告。

用 `--verification verified` 查看通过项；`not-run` 未提供该测试，`skipped` 有跳过记录，`missing-marker` 测试通过但未见该步骤的标记，`failed` 有失败，`conflict` 同时有失败和通过证据。后五种不计通过。遇到缺标记，先核对 evidence.installTest 与 evidence.marker，再检查生成 JUnit 时是否截断输出（CTest 可加 `--test-output-size-passed 131072`）。

1. 确认 ARP 安装根目录。运行 `python scripts/check_install.py "<ARP 安装根目录>"`。脚本路径相对于本 Skill。制作带碰撞的 2D 关卡时追加 `--example tile-room`。
   返回 status=ok 后继续。把安装根目录改为其下的 skills 目录应报 ARP-INSTALL-MISSING；检查 paths 列出的文件，恢复完整安装目录后重试。
2. 用[宿主选择与十项能力索引](references/capabilities.md)核对目标项目。选用随包示例时给上述命令追加 `--example pickup2d` 或 `--example survivors`，确认关键文件存在。检查成功不代表已经启动 Vulkan、验证项目或播放声音。
3. 先用 `scene.component.catalog.get` 确认 Editor 可制作的组件，再核对目标宿主能加载的资源、脚本绑定和发布清单。不能从 Editor 目录、另一款游戏或离线工具推断运行时支持。缺少公开入口时说明卡在哪一步，不要自行仿制引擎子系统。

只需最小渲染循环用 `sprite2d`。点击拾取和双房间只用于回归。Player 是示例宿主，不是任意 ARP 游戏的通用运行器。

3D 制作从 [arp-3d](../arp-3d/SKILL.md) 进入。静态、蒙皮和地形是 pbr3d 的不同输入模式，地形碰撞见 [arp-physics](../arp-physics/SKILL.md)。同一项目中组合时必须补做整体运行与截帧，不能把独立示例的验证结论相加。性能和调试分别见 [arp-performance](../arp-performance/SKILL.md) 与 [arp-run-debug-publish](../arp-run-debug-publish/SKILL.md)。

游戏资产统一通过 ARP `resource` 导入、登记和加载。GamePlay、UI、声音、特效和动作引用资源身份及类型。帧内 GPU 资源统一通过 RenderGraph 声明，包含从外部导入的持久资源和交换链图像。用对应 Skill 核实安装版的公开入口和发布状态。[资源管理](../arp-resources/SKILL.md) · [渲染](../arp-rendering/SKILL.md)

联网的 Editor 工具目录查询方式见[公开接口](references/editor-tools.md)。
