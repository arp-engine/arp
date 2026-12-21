# 外部消费项目

## 直接接入 CMake

已有自己的 CMake 工程时，参考[独立目标配置](../direct-3d/CMakeLists.txt)。它展示 Windows MinGW 项目从已安装的 ARP::Game 取得头文件、链接和部署依赖，不需要 PROFILE、项目生成器或通用 Player。下面先用包内的 pbr3d.cpp 做宿主，验证一份可独立运行的最小场景。

在安装版 arp-native-sdk 根目录执行，`$ArpRoot` 指向安装根，`$Workspace` 为可写目录。使用与 SDK 匹配的 MinGW、Ninja 和构建配置，以下为 Release。

```powershell
$room = Join-Path $Workspace 'Model Room'
New-Item -ItemType Directory -Path $room -ErrorAction Stop
Copy-Item ./examples/direct-3d/CMakeLists.txt $room
Copy-Item ./examples/project/pbr3d.cpp "$room/main.cpp"
Copy-Item ./examples/project/pbr_stage.h,./examples/project/scene_materials.h,./examples/project/character_limits.h $room
python scripts/author_rig.py "$room/model.glb" --character
cmake -S "$room" -B "$room/build" -G Ninja "-DCMAKE_PREFIX_PATH=$ArpRoot" -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Release
cmake --build "$room/build"
cmake --install "$room/build" --prefix "$room/release"
& "$room/release/ModelRoom.exe" --clip Wave
```

末行 JSON 应有 pass=ScenePbr.Skinned、frames=4、sections=5、textures=5。把 Wave 改成 Absent，应报 ARP-PBR-CLIP。加 `--show` 进入交互窗口。验证发布时，把整个 release 搬到其他位置，从发布目录外启动。不要把构建目录里的单个 exe 当成发布包。

**接入自己的目标。** 保留现有 add_executable 和入口函数。将 target_link_libraries、install 和必要的链接选项应用到你的目标名；-municode 仅适用于 wmain。ARP_GAME_RUNTIME_FILES 由包提供。ARP_GAME_SHADER_DIR 下按实际管线安装完整工件集，本例兼容静态和骨骼模型，两者都需 display_transfer。若报 MODEL-ROOM-SHADER，按文件名恢复同一版 SDK，不得拼接其他版本的反射。项目资产用自己的文件清单，按运行时相对位置部署；路径以程序位置为准。宿主通过 Resource 导入，绘制由 RenderGraph 组织。

**扩展的边界。** 这个示例没有自动挂接脚本、游戏输入或物理。实际项目可把脚本域和物理世界放在项目宿主，在固定步读取 ActionMap、调用规则、更新物理、提交渲染状态。若用 Interpreter，按 [SDK 调用约束](../../references/api.md) 核实导入与对象生命周期；仅链接 ARP::Game 不会注册脚本接口。

## Dock Shift

独立的项目 C++ 小游戏。Windows、MinGW、Vulkan；在安装包的 `skills/arp-native-sdk` 下运行，`$ArpRoot` 指向安装根，CMake、Ninja 与匹配的 g++ 在 PATH 中。创建时从包内五张材质图生成角色和平台 GLB，不需另装建模工具。

```powershell
$game = Join-Path $env:TEMP "My Dock Shift"
python scripts/project.py "$ArpRoot" "$game" --profile dock3d
$exe = "$game/release/MyGame.exe"
& $exe --replay cross
& $exe --replay fall
& $exe
```

### 练习：甲板在哪里，碰撞就在哪里

对照两次回放，先不要改物理参数。打开项目的 `dock3d.cpp`，按以下顺序看：

1. `buildScene` 用 Resource 加载角色和甲板，按 `route` 放置甲板实例。`Course` 构造时按同一数组创建静态碰撞体。路点是甲板表面中心，碰撞体中心在表面下方；本例所有甲板顶面都是 y=0。不能只移动渲染实例来改关卡，也不能只改路点 y 就假定支持高低差。
2. `Course::tick` 把真人输入或回放事件交给同一张 ActionMap。`cross` 先向右，第 80 帧转向上，第 160 帧再向右。依据是每段 4 个世界单位、每秒 3 个单位、每秒 60 步，即每段 80 步。`fall` 省掉转向，所以只经过前三块。
3. `Course::step` 保留竖直速度，更新水平速度，推进物理世界，再读回真实位置。静态层射线按顺序核对脚下的刚体，经过最后一块且接近终点才算抵达。角色外观用读回的位置，`Character::sample` 更新动作，最后由 `PbrStage` 走 RenderGraph。
4. 比较 JSON：`cross` 应为 `docked`、`visited=7`，终点附近 x≈4、z≈-2；`fall` 应为 `fell`、`visited=3`、y < -1.8。跌落是有效回放，退出码仍为 0。把回放名改为 `teleport` 则应退出 1 并报 `DOCK-REPLAY`。

- 用方向键依次经过七块甲板，抵达浮标下方。绿光表示抵达，红光表示跌落，空格重新开始。碰撞由 PhysicsWorld 求解，固定步进 60 Hz，射线仅查静态层。成功回放 JSON 为 result=docked、visited=7；跌落为 result=fell、visited=3。两者 frames=270、sections=29。回放和游戏都使用 ActionMap，未启用脚本、Editor Play 或示例 Player。
- 修改 `dock3d.cpp` 中的 route 同步改变绘制与碰撞位置，修改 speed 或路线后也要调整回放的转向时刻。执行 `cmake --build "$game/build"` 和 `cmake --install "$game/build" --prefix "$game/release"`，将整个 release 作为独立游戏部署。可写项目目录不要复用已有构建缓存。
- `pilot.glb` 需含 pilot_binding.h 指定的动画（原版 Wave）、骨骼与权重；`deck.glb` 为静态网格，局部原点在行走面中心，碰撞面 2×2。重做材料时依次提供基色、法线、金属粗糙度、遮蔽和自发光贴图。脚本用 `author_rig.make_rig` 生成两种 GLB；可选 Pillow 函数 `make_dock_maps` 只用于离线重制贴图。游戏只走 Resource 导入；场景几何、蒙皮调色板、HDR 与显示转换使用 `pbr_stage.h` 的 RenderGraph 链路。ScenePbr 是显式 opt-in 的 Prototype 路径。
- 暂移 release/assets/deck.glb 再运行应报 DOCK-DECK，恢复后重跑。缺角色报 DOCK-PILOT，缺制作法线贴图报 ARP-DOCK-MAP-MISSING 1。若 DOCK-PHYSICS-STEP 失败，查日志中的物理诊断与接触预算，不要继续推进得分。

原始路线第 56 帧的 RenderDoc 复验：

```powershell
renderdoccmd capture -w "$exe" --replay cross --capture "$game/dock"
$env:ARP_PBR_CAPTURE = "$game/dock_capture.rdc"
$env:ARP_PBR_PROFILE = "dock"
$env:ARP_PBR_ANALYZER = (Resolve-Path scripts).Path
qrenderdoc --python "$env:ARP_PBR_ANALYZER/analyze_pbr.py"
```

检查退出码、同名 BMP 和 JSON。应有角色 5 段、平台与浮标 24 段、最终转换 1 次；分析器还核验各段 Post-VS、五张贴图、深度与 Present。

### 角色换动作

在安装版 arp-native-sdk 目录，从原版 Dock Shift 项目开始。保留原版 release。这里仅换一份骨骼 GLB：角色网格、材质、绑定姿态与角色原点都不变，手臂关键帧和动作名改变。

```powershell
python scripts/author_rig.py "$game/Reach.glb" --character --motion Reach
./tools/arp_skinned_sample.exe --input "$game/Reach.glb" --inspect 0
./tools/arp_skinned_sample.exe --input "$game/Reach.glb" 0 Reach 0.5
Copy-Item -LiteralPath "$game/Reach.glb" -Destination "$game/pilot.glb"
cmake --install "$game/build" --prefix "$game/wrong"
& "$game/wrong/MyGame.exe" --replay cross
```

目录来自 Resource 导入后的 AnimatedMeshSourceResource。这个版本有 1200 个顶点、5 个关节、5 段、5 个材质，唯一片段为 Reach，2 秒，1 条通道。CPU 采样成功，但旧宿主仍请求 Wave，最后一步应退出 1 并报 `ARP-PBR-CLIP`。不要为了启动而改成按下标取第一个动作。

将项目 `pilot_binding.h` 中的 `clip[] = "Wave"` 改为 `clip[] = "Reach"`。项目 dock3d.cpp 把这个名称传给 pilot.bind。重编到另一份目录：

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/reach"
& "$game/reach/MyGame.exe" --replay cross
& "$game/reach/MyGame.exe" --replay fall
```

两条回放与原版的 result、visited、位置和段数均应相同。宿主用物理世界位置减去球半径确定脚底，把固定步时间交给 Character::sample 循环采样，姿态经 RenderGraph 送到 GPU。动作不会自动驱动物理位移。用外部角色时先查清场景索引、局部原点、单位、根运动与碰撞形状；本例的 0.56 模型缩放和 0.32 球半径是项目选择。不要调整相机掩盖悬空或穿透。

**在同一输入帧验证动作。** 先按上节生成原版 dock_capture.json，再执行：

```powershell
renderdoccmd capture -w "$game/reach/MyGame.exe" --replay cross --capture "$game/reach-pose"
$env:ARP_PBR_ANALYZER = (Resolve-Path scripts).Path
$env:ARP_PBR_BASELINE = "$game/dock_capture.json"
$env:ARP_PBR_CAPTURE = "$game/reach-pose_capture.rdc"
$env:ARP_PBR_PROFILE = "dock-reach"
qrenderdoc --python "$env:ARP_PBR_ANALYZER/analyze_pbr.py"
```

检查同名 BMP 和 JSON。第 56 帧只应改变第 5 段手臂，`changedSections=[4]`（从 0 开始），手臂向下。DOCK-ARM-SECTIONS 表示其他段变化或手臂未变，先查是否混用相机或甲板版本；DOCK-ARM-POSE 查时间和旋转曲线；DOCK-ARM-HIDDEN 查左半屏的颜色变化。该断言只针对这两份教学资产。换甲板或视点前恢复原版项目，分别验证。

### 外部角色与脚底对齐

以原版 Dock Shift 为对照，在安装版 arp-native-sdk 目录运行。准备空的输出路径。示例将角色及肩关节按相同比例缩小一半，再改变模型原点；游戏不改变相机、甲板、动作和碰撞体。

```powershell
$rig = Join-Path $Workspace "Offset.glb"
$aligned = Join-Path $Workspace "Aligned"
python scripts/author_rig.py "$rig" --character --offset-rig
./tools/arp_skinned_sample.exe --input "$rig" --inspect 0
./tools/arp_mesh_inspect.exe --pbr-rig 0 "$rig"
python scripts/project.py "$ArpRoot" "$aligned" --profile dock3d --rig "$rig" --rig-scene 0 --rig-clip Wave --rig-scale 1.12 --rig-foot -0.25 -0.75 0.125
& "$aligned/release/MyGame.exe" --replay cross
& "$aligned/release/MyGame.exe" --replay fall
```

**参数来自哪里？** `--inspect` 查询指定场景导入后的片段，不能推断脚底。制作回执 placement 声明了本例使用的值。制作时原点变换为 `p' = 0.5 p + (0.25, -0.75, 0.125)`；这条动画 GLB 导入路径镜像 X，故锚点的 X 为 -0.25。已提供导入空间坐标时不再镜像。新比例 1.12 是原版 0.56 除以 0.5。

自有资产跳过制作命令，使用支持的骨骼 GLB、明确的场景索引和唯一片段名。比例是一个模型单位对应的世界单位数，必须正且有限；脚底是模型空间中对准球底的点，不是世界坐标。按制作标记和项目单位确定这两个参数；没有依据时先向素材作者确认。不要根据包围盒、角色身高、文件名或相机画面猜测。此路径不自动处理根运动、重定向、非均匀缩放或任意 PBR 材质。

项目生成时通过 Resource 工具校验实际 GLB，将同一份字节复制到项目 pilot.glb，绑定参数单独写入 pilot_binding.h。编辑后重新构建和安装。运行时 `placePilot` 对导入后顶点应用 `ground + scale * (p - foot)`。初始 ground 是出生路点；每个物理步读取球心后减去世界空间半径，不再把半径乘以模型比例。运行目录只需随包的资产和程序。

| 现象 | 修复 |
|---|---|
| ARP-DOCK-RIG-BINDING / TRANSFORM | 补齐四项声明；检查比例、坐标是否可由 float 表示。 |
| ARP-DOCK-RIG-IMPORT / CLIP | 复核导入诊断和场景索引；把 Wave 改成 Reach 可复现无对应片段，生成前应拒绝。 |
| ARP-DOCK-RIG-MATERIAL | 外部角色在生成项目前自动检查同一份 GLB 的五个材质槽。读后续 material（从 0 开始）和 missing。用本包的 --pbr-rig 重查，按 materials[i].slots 字段索引 textures，不能按数组顺序猜图。没有相应的材质数据时停止制作，不能补假贴图。 |
| cross 仍抵达七块、fall 仍经过三块，但角色陷地 | 检查锚点的坐标系和比例，不能用改变重力或相机修正。 |

**截帧复验。** 用本版分析器按首节在未改动项目生成 dock_capture.json，其中应有 pilotBounds。两次都在第 56 帧捕获。

```powershell
renderdoccmd capture -w "$aligned/release/MyGame.exe" --replay cross --capture "$aligned/pose"
$env:ARP_PBR_ANALYZER = (Resolve-Path scripts).Path
$env:ARP_PBR_BASELINE = "$game/dock_capture.json"
$env:ARP_PBR_CAPTURE = "$aligned/pose_capture.rdc"
$env:ARP_PBR_PROFILE = "dock-aligned"
qrenderdoc --python "$env:ARP_PBR_ANALYZER/analyze_pbr.py"
```

对照 BMP 和 JSON。五段蒙皮网格的 Post-VS 投影边缘与原版最大偏差 maxEdgeErrorPixels 应不超过半像素，甲板与标记不变。在新项目只把 `--rig-foot` 改为 `0 0 0`，物理仍能通关，但复验应报告 DOCK-PILOT-ALIGNMENT。该定量断言只用于几何等价的教学资产；不同外形需按项目定义新的基准。

### 甲板换模与相机对照课

从未改路线的 Dock Shift 项目开始。保留 `$game/release`，在安装版 arp-native-sdk 目录执行。每次只改变一项条件，不改物理时间、输入或胜负规则。

**第一步，替换模型。** 保持甲板的逻辑身份、行走面原点和 2×2 占地不变。在两条纵向灯带之间嵌入两条横灯，独立绑定 Signal 材质。模型、材质、贴图都在同一个 GLB 中，游戏不会扫描旁边的图片。

```powershell
python scripts/author_rig.py "$game/standard.glb" --deck standard
python scripts/author_rig.py "$game/signal.glb" --deck signal
if ($LASTEXITCODE) { throw '甲板制作失败' }
Copy-Item -LiteralPath "$game/signal.glb" -Destination "$game/deck.glb" -ErrorAction Stop
cmake --install "$game/build" --prefix "$game/Signal"
if ($LASTEXITCODE) { throw '甲板发布失败' }
```

基线回执为 288 顶点、504 索引、3 分段；替换件为 384 顶点、672 索引、4 分段。工具先临时导出 GLB，调用本包的 `tools/arp_mesh_inspect.exe --textures` 经 Resource 导入，再写入新文件。输出已存在报 `ARP-RIG-OUTPUT-EXISTS`。游戏的 `buildScene` 使用 MeshAssetResource 加载静态模型，通过 admitGlbTextures 接纳嵌入贴图，再通过 bindMaterials 和 freezeSurface 固化材质。资源检查通过不等于游戏画面正确。

可选 `--maps "$game/maps"` 指定五张 PNG。依次是 0 基色（sRGB）、1 法线（线性）、2 金属粗糙度（线性，B 金属、G 粗糙度）、3 环境遮蔽（线性）、4 自发光（sRGB）。本工具为每个面独立映射纹理，默认示例使用纯色图；非纯色图见下节。外部模型先用 `& ./tools/arp_mesh_inspect.exe --textures "$model"` 核对分段和纹理，再按实际模型设置原点、比例、碰撞与镜头。不能从网格自动推断可走范围。

失败练习：把 `examples/pbr` 复制到新的 `$game/maps`，仅在副本将 1.png 改名，带 `--maps` 输出到新路径，应报 `ARP-DOCK-MAP-MISSING 1`。放入无法解码的 1.png 应报 `ARP-DOCK-IMPORT`，两次都不能写出目标 GLB。恢复有效法线图再制作。

**第二步，只移动相机。** 在项目 `dock3d.cpp` 中将 `stage.eye = {3.1f, 7.4f, 9.1f};` 改为 `stage.eye = {0, 8.8f, 9.1f};`。保持 target 不变。`pbr_stage.h` 调用引擎的右手透视和 lookAt 接口构造视图投影，模型与相机分离；不需要改 Shader 或碰撞体。

```powershell
cmake --build "$game/build"
if ($LASTEXITCODE) { throw '编译失败' }
cmake --install "$game/build" --prefix "$game/Overlook"
foreach ($version in 'release','Signal','Overlook') {
    & "$game/$version/MyGame.exe" --replay cross
    & "$game/$version/MyGame.exe" --replay fall
}
```

三版分别为 29、37、37 个几何分段：5 个角色分段加上 7 块甲板和一个无碰撞的浮标，后八者共享甲板模型。三次 cross 都应为 docked、visited=7，三次 fall 均为 fell、visited=3。同一路径的最终 x/y/z 保持一致。换模型并不会调整 Course 的 Box；若改变行走面尺寸，必须同步碰撞定义和回放检查。

**第三步，证明改变的是模型还是镜头。** 以下对照仅适用原始路线、随包贴图和本课指定的镜头，RenderDoc 需在 PATH 中。固定为第 56 帧，先截原版，再用上一次分析的 JSON 作为下一次的比较基线。

```powershell
$env:ARP_PBR_ANALYZER = (Resolve-Path scripts).Path
foreach ($version in 'release','Signal','Overlook') {
    $env:ARP_PBR_PROFILE = @{release='dock';Signal='dock-signal';Overlook='dock-camera'}[$version]
    $env:ARP_PBR_CAPTURE = "$game/${version}_capture.rdc"
    & renderdoccmd capture -w "$game/$version/MyGame.exe" --replay cross --capture "$game/$version"
    Start-Process qrenderdoc.exe -ArgumentList ('--python "{0}/analyze_pbr.py"' -f $env:ARP_PBR_ANALYZER) -WindowStyle Hidden -Wait
    $env:ARP_PBR_BASELINE = "$game/${version}_capture.json"
    Get-Content $env:ARP_PBR_BASELINE -ErrorAction Stop
}
```

检查 Signal 的 `newSections=8`，去除新增分段后，原有全部 29 个分段的 Post-VS 数据应一致。Overlook 的 `reprojected=37`，应看到所有几何分段重新投影。另有一次显示转换绘制，不计入几何分段。失败时查看 `.rdc.error.txt`，核对版本、帧号与比较基线。

### 四色贴图与 UV 排查

目标：在原始 Dock Shift 相机下证明贴图真的铺在甲板表面。使用全新的 dock3d 项目，制作端需要 Python 3.10+ 和 Pillow。不要复用上节已改动的视点。

```powershell
python -m pip install Pillow
$game = Join-Path $env:TEMP 'My Dock UV'
python scripts/project.py "$ArpRoot" "$game" --profile dock3d
python scripts/author_rig.py "$game/Maps" --uv-guide
python scripts/author_rig.py "$game/guide.glb" --deck standard --maps "$game/Maps"
if ($LASTEXITCODE) { throw 'GLB 导出或导入验证失败' }
Copy-Item -LiteralPath "$game/guide.glb" -Destination "$game/deck.glb" -ErrorAction Stop
cmake --install "$game/build" --prefix "$game/Guide"
if ($LASTEXITCODE) { throw '发布失败' }
& "$game/Guide/MyGame.exe" --replay cross
& "$game/Guide/MyGame.exe" --replay fall
```

1. `--uv-guide` 要求新目录，重复运行应报 `ARP-RIG-OUTPUT-EXISTS`。0.png 是 32×32 的四色基色图，左上红、右上绿、左下蓝、右下白，4.png 关闭自发光。检查导入回执中的 0 号纹理尺寸和 srgb=true。两个回放应分别为 docked/7 与 fell/3，分段数仍为 29。
2. 甲板顶面沿本地 +X 增加 U，沿 +Z 增加 V。工具在每个面独立使用 0 到 1 的范围，矩形侧面与八边形端面分开布置，切线随 U 方向，副切线由 `tangent.w * cross(normal, tangent.xyz)` 得出。多个面会重用同一张纹理，不能作为烘焙光照的无重叠 UV。外部 GLB 应保留各自的切线符号，不能把本例的 -1 当成通用设定。
3. 改用项目图片时保持文件槽位，重新导出到新 GLB，再替换制作项目的 deck.glb 并安装到新目录。仅改外部 PNG 不会更新 GLB 内嵌图片。宿主通过 Resource 导入，渲染仍走已有 RenderGraph。

**画面验证**：用本包分析器检查原始视点第 56 帧。以下命令使用 PATH 里的 RenderDoc。

```powershell
$env:ARP_PBR_ANALYZER = (Resolve-Path scripts).Path
$env:ARP_PBR_PROFILE = 'dock-uv'
$env:ARP_PBR_CAPTURE = "$game/uv_capture.rdc"
& renderdoccmd capture -w "$game/Guide/MyGame.exe" --replay cross --capture "$game/uv"
Start-Process qrenderdoc.exe -ArgumentList ('--python "{0}/analyze_pbr.py"' -f $env:ARP_PBR_ANALYZER) -WindowStyle Hidden -Wait
Get-Content "$game/uv_capture.json" -ErrorAction Stop
```

检查 uvSamples：分析器从第一块行走面的实际顶点和投影确定四个采样位置，在 Present 画面检查红、绿、蓝、白的相对通道强度。颜色受光照影响，不应要求等于 PNG 原始 RGB。用原来 `release/MyGame.exe` 的纯色版本重复捕获（换新前缀和 ARP_PBR_CAPTURE），应在 .rdc.error.txt 看到 `DOCK-UV-COLORS`。若报 `DOCK-UV-ORIENTATION`，检查网格的 TEXCOORD_0；`DOCK-UV-TANGENT` 则检查 TANGENT 和手性。此断言仅用于本课几何与校准图。

## Sky Relay

原创航线游戏，用于验证从空目录到独立发布的组合流程。Windows、MinGW、Vulkan、Interpreter；在安装包的 `skills/arp-native-sdk` 下运行，`$ArpRoot` 指向安装根，CMake、Ninja 与匹配的 g++ 在 PATH 中。使用新的、可写的项目路径。

```powershell
$game = Join-Path $env:TEMP "My Sky Relay"
python scripts/project.py "$ArpRoot" "$game" --profile skyrelay
$exe = "$game/release/MyGame.exe"
& $exe --record "$game/test.yaml" --replay clear --offline
& $exe --record "$game/test.yaml" --replay idle
& $exe --record "$game/pilot.yaml"
```

### 练习：一次接取如何触发四个系统

项目里先读 `logic.arp` 的 `step`，再看 `skyrelay.cpp`，无需查引擎实现。

| 观察点 | 项目中的数据流 |
|---|---|
| 输入与判定 | `play` 把 InputActionMap 的方向和暂停动作交给 `Flight::step`。脚本按航道判定接取，更新成绩，只有接到信号的那一步输出 `cue=1`。 |
| 动作与特效 | `loadAssets` 通过 Resource 载入序列帧和特效。`Sky` 用 `play_resource` 播放角色动画，`Sky::tick` 遇到正向 cue 才调用 `burst(pos, 12)`。粒子数是累计发射量，不是截图中的存活量。 |
| 声音 | 同一固定步里 `Sound::tick` 消费 cue，播放已加载的提示音。不要按屏幕上的累计分数每帧重复触发。`--offline` 能检查混音，不代表设备播放成功。 |
| 存档、HUD 与呈现 | `Record::update` 维护最高分，`Sky::updateHud` 使用字体资源度量。`Sky::prepare` 合并场景提取与 HUD，`renderGraphFrame` 消费绘制包。 |

原版 clear 成功后，把项目 `logic.arp` 中 `route` **最后一项**从 0 改成 1。先故意保留旧回放的按键。脚本在构建时嵌入，以下命令生成另一份发布目录，保留原版作对照：

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/alternate"
& "$game/alternate/MyGame.exe" --record "$game/alternate.yaml" --replay clear --offline
```

使用新档。旧回放最后仍向上换道，因此从 8 分、8 次提示音、96 个粒子变为 `score=7`、`missed=1`、`chimes=7`、`particles=84`。两次都应为 `phase=2`：本局漏接不足三次且航线已经结束。要让回放重新全接，在项目 `replayKeys` 中移除第 793 步的上移输入，重新构建安装后验证。不要调整胜负条件来迁就旧回放。

### 保存方向键设置

在原版 Windows Sky Relay 项目中操作。用不同文件保存键位与最高分，$game 指向项目根目录。

```powershell
$exe = "$game/release/MyGame.exe"
$keys = "$game/keys.yaml"
& $exe --save-controls "$keys" W S
& $exe --controls "$keys" --record "$game/key-score.yaml" --replay clear --offline
& $exe --controls "$keys" --record "$game/key-score.yaml" --replay clear --offline --replay-keys W S
```

1. --save-controls 只写设置，成功返回 committed=true 后退出。新进程用 --controls 指定同一个文件，未指定时仍用方向键。普通游戏用 `& $exe --controls "$keys"`；不要带 --replay 或 --offline。
2. 两次回放使用相同时间点，但第一次仍投递原始方向键，角色不换道，phase=3、score=2、missed=3。第二次用 --replay-keys W S 投递匹配的键，phase=2、score=8、chimes=8。回放不读取绑定来伪造正确输入，不能证明物理键盘或窗口投递正常。
3. 试 `& $exe --save-controls "$keys" W W` 应报 RELAY-KEY-CONFLICT 且旧档不变。恢复默认可保存 ArrowUp ArrowDown。支持 W、S、ArrowUp、ArrowDown；Space 与 M 保留给暂停和音乐。未知名称报 RELAY-KEY-UNKNOWN。指定不存在的文件报 ARP-FILE-MISSING；不支持的版本拒绝读取和覆盖，需恢复备份或显式迁移。

在 skyrelay.cpp 中，PilotKeys 保存 SkyRelayKeys/1 的 up、down 字符串，属于玩家设置而非游戏资产。启动时先校验，再用 InputSystem::rebindAction 更新 pilot 的两个动作。实际窗口和回放共享 beginFrame 和 actionState；规则脚本只接收方向，不依赖按键名称。迁移时按自己的项目定义键名集合和冲突规则。

### 把示例改成自己的计分规则

原版每接到一盏信号得 1 分，所以用 `score + missed` 同时表示航线进度。这是项目规则，不是引擎要求。加入奖励分后要分开处理：

1. **脚本**：用已接到的数量加漏接数计算下一盏的索引。判定时间、终局条件和绘制可见信号的循环都要使用同一个进度。分数单独累计，重开时重置两者。一次接取只发一次 cue，不要按奖励分数重复触发音效。
2. **宿主**：用 `Flight::step` 核对列表的字段顺序、固定字段数和尾部位置对。若新增接取数或连击数，脚本和 C++ 同步修改。保留范围校验，分别检查进度和分数。出现 `RELAY-VIEW-RANGE` 时先查旧的 8 分上限及 `score + missed` 条件。
3. **显示与存档**：`Sky::updateHud` 的状态缓存要包含会改变文字的字段，检查新标签所需字形。同步更新 `Record::validate` 的最高分范围；若含义改变，明确采用新存档身份或版本迁移，不能把读档失败当成空档。
4. **回放**：保留原输入。只改计分时，应看到成绩改变，接取次数、提示音次数和每次发射的粒子数量不变。另跑漏接、重新开始和重启读档，确认连击能断开、最高分不会回退。

### 原版约束和故障定位

- 上下方向键换航道，接住 8 个信号，漏接 3 次失败。空格暂停、继续或在结局重新开始。关闭窗口正常退出。默认存档是程序旁的 `record.yaml`，只读发行目录请显式指定可写路径。
- 两个回放都经过 InputActionMap，暂停 30 tick。新档 clear 输出 JSON：phase=2、score=8、frames=846、particles=96、chimes=8。随后 idle 输出 phase=3、missed=3、frames=558、bestBefore=best=8。默认使用真实音频设备，检查 device=true 和 audioFrames>0。无设备时报 RELAY-DEVICE-AUDIO；仅回放可显式选 `--offline`，只验混音。
- 脚本负责航线、得分与状态。修改生成的 `logic.arp` 中 route 的航道值（0..2，保留 8 项），同步调整测试按键。脚本 `step` 返回整数列表：阶段、航道、成绩、漏接、提示事件，之后每两个值是一盏可见信号的横坐标与航道。更改接口需同步更新 `Flight::step`。语法错误会在启动时报 RELAY-SCRIPT 和脚本诊断。修正后执行 `cmake --build "$game/build"` 和 `cmake --install "$game/build" --prefix "$game/release"`；脚本已嵌入，不可只替换发行目录的文本。
- 生产素材可选用 Pillow 和 `python scripts/author_skyrelay.py "$game/new.png"`，输出不覆盖已有文件。使用随包已制作的 PNG 无需 Pillow。替换图集时对齐 relay.atlas.yaml 的 UUID、切片名、边界和像素单位；不能手写字形表。字体读取 font.yaml 的 advance、bearing、字号及其图集切片，沿用 Resource 加载的字体和许可证。对游戏资产只通过 ResourceManager 加载；位图、序列帧与粒子经场景提取后和 HUD 一起进入 Scene2DRenderPipeline 的 RenderGraph。
- 将 release/assets/relay.trail.yaml 暂时移出，启动应以 RELAY-TRAIL 失败，放回后重跑。存档契约为 SkyRelay / 1，best 仅允许 0..8，损坏报 RELAY-SAVE-INVALID，不自动覆盖。部署整个 release，不需要项目、安装包或 Player。
- `Sky::prepare` 在场景线程用 `extractor_.extractLive(scene, 16)` 同步提取精灵和粒子，随后合并 HUD 并构建绘制包。这里的 16 是含场景根和非激活对象的节点上限，不是实例数。改为 1 后重编并安装，回放应报 `ARP-2D-SNAPSHOT-INVALID`；恢复原上限后再验证。跨帧保存层级或组件 ID 时改用场景快照。

RenderDoc 可复验第 181 帧（仅原始航线）。以下用安装包本 Skill 自带的分析器，前缀目录必须存在。检查退出码、同名 JSON 和 BMP，预期两次绘制、2 张图集、12 个火花、2 盏信号，HUD 上下均有留白。

```powershell
renderdoccmd capture -w "$exe" --replay clear --offline --capture "$game/relay"
$env:ARP_SPRITE_CAPTURE = "$game/relay_capture.rdc"
$env:ARP_SPRITE_EXPECT = "skyrelay"
$env:ARP_SPRITE_ANALYZER = (Resolve-Path scripts).Path
qrenderdoc --python "$env:ARP_SPRITE_ANALYZER/analyze_sprite.py"
```

### 动画、粒子与字体对照课

目标：只改变玩家看到的反馈，不改变玩法。Windows / MinGW / Vulkan，在安装版 `arp-native-sdk` 目录下运行。此练习与前面的改航线练习独立。使用新项目，保留原版 `release`，不用改安装包、引擎或回放按键。

```powershell
$game = Join-Path $env:TEMP 'My Relay Feedback'
python scripts/project.py "$ArpRoot" "$game" --profile skyrelay
```

在项目 `skyrelay.cpp` 中只改下表三处。不要改 `logic.arp`、固定步长或物理时间。

| 目标 | 修改位置 | 为什么有效 |
|---|---|---|
| 放慢飞船动画 | `loadAssets` 中 `frames.push_back({id, .1f, i + 1})` 的 `.1f` 改为 `.2f` | 每项是 SpriteResource ID、持续秒数、事件 ID。四张切片通过 Resource 组成循环的 SpriteAnimationResource，`play_resource(clip)` 绑定到飞船。固定步后只计 Frame 事件，不计循环通知。 |
| 减少每次接取的火花 | `Sky::tick` 的 `burst(pos, 12)` 改为 `burst(pos, 6)` | 得分事件仍由正 cue 触发。`relay.trail.yaml` 和 spark 经 SpriteParticleEffectResource 加载，发射器使用世界空间。`spawnedThisFrame` 是新增量，不能当成屏幕存活量。 |
| 修改计分文字 | HudText::score 的 `"LIGHTS "` 改为 `"POINTS "`，保留空格 | 沿用 `ui.menu` 的 UiBitmapFontResource 和字体图集。按字形的 sliceName 绑定精灵，用 advance 排版、bearing 定位，不按字符编号猜格子。绘制项与场景一起进入 RenderGraph。 |

按 HudText 的 UTF-8 文案和动态数字绑定字形。下列画面断言只适用于随包原始字体和图集。更换字集见[中文计分](#sky-relay-中文计分)。

```powershell
cmake --build "$game/build"
if ($LASTEXITCODE) { throw '构建失败' }
cmake --install "$game/build" --prefix "$game/feedback"
if ($LASTEXITCODE) { throw '安装失败' }
python scripts/verify_feedback.py "$game/release" "$game/feedback"
```

验证器为两次离线回放分别使用临时存档。成功时 `arp.relay-feedback/1` 的 replays 两项均为 846 帧、暂停 30 步、8 分、8 次提示音。动画事件从 136 降为 68，累计粒子从 96 降为 48。`captures` 为空时，**尚未证明文字或画面正确**。

失败练习：调换两个目录再运行，预期非零退出并报 `RELAY-LESSON-METRIC animationEvents expected=136 actual=68`。若顺序正确仍报错，检查是否忘记重新构建安装，或错误地修改了航线。误传同一目录会在启动前报 `RELAY-LESSON-SAME-RELEASE`。

用 RenderDoc 验证实际绘制。指定未使用过的证据目录，失败后保留该目录并换新路径重试。

```powershell
python scripts/verify_feedback.py "$game/release" "$game/feedback" --renderdoc "C:/Program Files/RenderDoc" --captures "$game/Frame Pair"
```

检查两份 `.rdc`、`.bmp` 和 `.json`。第 181 帧应为 `ship1 → ship0`、12 → 6 个火花、`LIGHTS 1 → POINTS 1`。两版均有两次绘制、两张图集和 39 个字形实例。实例数相同不能证明文字相同，分析器按顺序核对计分区的字形 UV。缺改文字会报 `RELAY-LESSON-FRAME`，对应 `.rdc.error.txt` 含 `RELAY-SCORE-GLYPHS`。

### Sky Relay 中文计分

在 Windows 安装版 arp-native-sdk 目录用 `python scripts/project.py "$ArpRoot" "$game" --profile skyrelay` 建项。将 skyrelay.cpp 中 HudText::score 的 `"LIGHTS "` 改为 `"得分 "`，保留空格，以 UTF-8 保存。先验证旧字体缺字：

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/Missing"
& "$game/Missing/MyGame.exe" --font-characters
& "$game/Missing/MyGame.exe" --replay clear --offline
```

第一条游戏命令导出标题、计数前缀、四种状态和全部数字，不需要旧字体或窗口。第二条应退出 1，包含 RELAY-GLYPH-MISSING U+5F97。指定已获授权、覆盖中英文和数字的单字体 TTF 或 OTF 文件 $Font。只传入自己构建的可信宿主。

```powershell
python -m pip install Pillow PyYAML fontTools
python scripts/rasterize_ui_bitmap_font.py --source "$Font" --output "$game/Cooked" --binding "$game/font.yaml" --text-exe "$game/Missing/MyGame.exe"
if ($LASTEXITCODE) { throw 'Font cook failed' }
Copy-Item -LiteralPath "$game/Cooked/font.yaml","$game/Cooked/font.atlas.yaml","$game/Cooked/font.png" -Destination "$game" -ErrorAction Stop
cmake --install "$game/build" --prefix "$game/Chinese"
& "$game/Chinese/MyGame.exe" --replay clear --offline
```

成功条件：phase=2、score=8、particles=96、chimes=8。用前面的 RenderDoc 命令捕获新发布包，将 ARP_SPRITE_EXPECT 改为 project。第 181 帧应显示“得分 1”。核对第二批实例的 rects 与 font.atlas.yaml 中 glyph_24471、glyph_20998 的切片一致。固定字集上限 95 个码点，每条标签最多 32 个 UTF-8 字节，还须检查显示宽度。RELAY-HUD-BYTES 表示计数字符串过长。

游戏与菜单共用同一字体绑定时，在制作命令后追加 `--text-exe "$menu/release/MyGame.exe"`，用另一个可信菜单项目提供字集。每次制作都要导出全部使用方。替换三件套时同步更新实际授权声明。

## 中文暂停菜单

适用于 Windows / MinGW / Vulkan 的 `ui` 项目。目标是在独立发布包里显示中文标题、按钮和动态得分，不依赖运行机器安装字体。使用项目有权使用的单字体 TTF/OTF，覆盖本课中文、空格和数字。请自行指定 `$Font` 的完整路径。制作端需 Python、Pillow、PyYAML、fontTools；所有命令在已安装的 arp-native-sdk 目录运行。

```powershell
python -m pip install Pillow PyYAML fontTools
$game = Join-Path $env:TEMP 'My Chinese Menu'
python scripts/project.py "$ArpRoot" "$game" --profile ui
& "$game/release/MyGame.exe" --score 73
```

1. 在新项目的 `menu.arpui` 中把四个 text 值 PAUSED、Score {score}、Resume、Restart 依次改为“游戏暂停”“得分 {score}”“继续游戏”“重新开始”，使用 UTF-8。不要改节点 ID、事件角色和 `ui.menu`。
2. 保留 score 节点中唯一的 `{score}`。这是本项目的文案约定，只有该字段支持这个占位符。换文案不需修改或重新编译 C++。旧项目迁移时同时更新模板宿主和原来的 `Score 0` 字段，缺少或重复占位符报 ARP-MENU-SCORE-TEMPLATE。
3. 先安装一次不带中文字体的副本。应在字体解析文本时以非零退出并报 `GUI-BITMAP-TEXT-GLYPH-MISSING`，不要把方框当成可交付字形。

```powershell
cmake --install "$game/build" --prefix "$game/Missing"
& "$game/Missing/MyGame.exe" --score 73
```

4. 制作同一字体资源的新版本。--menu-exe 只传自己构建的可信宿主：工具会运行它的 --font-characters，通过 Resource 加载新文档，导出文案与十个动态数字，无需已有字体或渲染窗口。不要传旧的 release 副本。保持 atlasId、fontId 和预算。运行时通过 Resource 加载 SpriteAtlasResource、UiBitmapFontResource 和界面文档，按 fontToken 解析文字并通过 RenderGraph 绘制。

```powershell
$receipt = python scripts/rasterize_ui_bitmap_font.py --source "$Font" --output "$game/Cooked" --token ui.menu --size 24 --atlas-id 36236de0-5cd5-42b1-a6e1-9f25554dbcc5 --font-id 5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee --menu-exe "$game/Missing/MyGame.exe" | ConvertFrom-Json
if ($LASTEXITCODE -or $receipt.glyphs -ne 23) { throw '字体制作失败' }
Copy-Item -LiteralPath "$game/Cooked/font.yaml","$game/Cooked/font.atlas.yaml","$game/Cooked/font.png" -Destination "$game" -ErrorAction Stop
cmake --install "$game/build" --prefix "$game/Chinese"
if ($LASTEXITCODE) { throw '安装失败' }
$exe = "$game/Chinese/MyGame.exe"
& $exe --score 73
& $exe --score 73 --next --size 960 600
```

第一条显示得分 73、焦点 resume、操作 continue、20 个 quad。第二条触发 reset，得分 0、焦点 restart、19 个 quad，上下各留 30 像素。使用 `& $exe --show` 交互。将 Chinese 目录搬离制作环境再运行；发布时核查并一并部署实际使用字体所需的许可与声明，模板中的默认字体声明不覆盖另选字体。

若制作时报 `UI-BITMAP-FONT-SOURCE-MISSING U+XXXX`，应选覆盖该字符的字体。若运行时报缺字，核对 `--characters`、动态文字和实际安装的三份文件。此路径为固定字集的 ArpUI 菜单，单字集最多 95 个码点，不代表大规模本地化、输入法或世界空间 SpriteText 已验证。

### 更新动态分数

默认 ui 项目在安装后运行 `& "$game/release/MyGame.exe" --score 73 --update-score 123456`。第一帧显示 73，第二帧更新为 123456，仍聚焦 resume，最终 34 个 quad。上面制作的中文版本运行 `& "$game/Chinese/MyGame.exe" --score 73 --update-score 123456`，预期 24 个 quad。加 --next 会在更新后触发 reset，最终为 0。--update-score 只用于隐藏窗口回放，不能配合 --show。

项目中在游戏分数改变时调用 PauseMenu::setScore。更新运行实例的值而非改共享文档，使用 UiNotifyPolicy::Silent 防止回写触发操作。分数最多六位；改为 1000000 应报 ARP-MENU-SCORE。更换文案后重新导出字符和制作字体，23 个码点只适用于上面的示例。要捕获中文六位数，使用下文的 zh-update 用例和 --score 73 --update-score 123456。

### 场景标签与固定 HUD

用 ui 模板运行 `& "$game/release/MyGame.exe" --score 73 --camera-x 0`，再将 0 改为 1。title 绑定场景对象，anchorX 从 70 变为 30，固定分数与按钮不动。用 2 会报 ARP-MENU-ANCHOR-BOUNDS。修改 ui.cpp 的 projectTitle 即可替换目标、视口和正交相机。该标签走 UI 渲染，复用 HUD 的字体工件，支持已制作的中文字形；不代表 SpriteTextComponent 支持中文。

中文项目将 release 换成 Chinese，分别按下文截帧，用例设为 zh-anchor、zh-pan，参数分别为 --score 73 --camera-x 0 和 --score 73 --camera-x 1。对比两份 JSON 的 regionHashes，anchor 局部区域和 hud 固定区域应各自相同；atlasSha256 应与字体制作回执一致。

### 中文菜单截帧

在 PATH 中配置 RenderDoc，保持上节的变量。记录原始和重置两帧，分析器核对实际采样纹理与 Cook 回执，并检查呈现、焦点和留边。

```powershell
$env:ARP_MENU_SCRIPTS = (Resolve-Path ./scripts).Path
$env:ARP_MENU_FONT_SHA256 = $receipt.rgba8Sha256
foreach ($case in 'zh','zh-reset') {
    $env:ARP_MENU_CASE = $case
    $env:ARP_MENU_CAPTURE = "$game/${case}_capture.rdc"
    $extra = @()
    if ($case -eq 'zh-reset') { $extra = @('--next','--size','960','600') }
    & renderdoccmd capture -w "$exe" --capture "$game/$case" --score 73 @extra
    Start-Process qrenderdoc.exe -ArgumentList ('--python "{0}/analyze_menu.py"' -f $env:ARP_MENU_SCRIPTS) -WindowStyle Hidden -Wait
    Get-Content "$game/${case}_capture.json" -ErrorAction Stop
}
```

回执应为 `atlasSize=[768,96]`，两帧 atlasSha256 相同，errors 为空。核对 BMP 中的字形、分数与焦点，失败见同名 .rdc.error.txt。

## 目标平台

从对应目标 SDK 的 `skills/arp-native-sdk` 工作，安装根目录为 `$ArpRoot`，`$Workspace` 为可写目录。先核对 `share/ArpGame/target.json` 里的 system、compiler、version，Web 还必须匹配 emscripten 版本。CMake、Ninja、Python 3 和目标编译工具链由外部提供。只使用不存在的项目路径。minimal 和 mixed 不启动窗口，不能验证 WebGPU 或 Metal 绘制。

### 浏览器 WebGPU

使用带字体和已 Cook 音频的 Emscripten 目标包，确认 `webExceptions=wasm`。使用支持 WebGPU、JSPI 和 Wasm 原生异常的 Chrome。激活匹配的 Emscripten，以下从安装版原生 Skill 开始：

```powershell
$Toolchain = Join-Path $env:EMSDK 'upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake'
$game = Join-Path $Workspace 'Sky Web'
python scripts/project.py "$ArpRoot" "$game" --profile skyrelay --toolchain "$Toolchain"
node scripts/verify_skyrelay.cjs "$game/release" --check
if ($LASTEXITCODE) { throw '发布文件不完整或版本不一致' }
python -m http.server 8725 --bind 127.0.0.1 --directory "$game/release"
```

打开 `http://127.0.0.1:8725/MyGame.html`，上下键换道，空格暂停和重开。有触控时点按画布上、中、下三等分区域，分别对应上移、暂停或重开、下移。发布时部署完整 release（HTML、JS、Wasm、data 和许可证），使用 HTTPS 或本地回环 HTTP；不要直接打开文件。最高分经 IndexedDB 在同源页面间保留。进入普通游戏后点击画布或触摸一次以便浏览器允许播放，M 键单独切换背景音乐。

1. 对照项目的 `logic.arp`、`skyrelay.cpp` 与 `skyrelay.html`。HTML 只负责画布和启动；游戏按固定步推进，平台事件交给 ActionMap，回放接受同一张映射。素材在构建时装入 data，启动时仍由 Resource 解析图集、字体、特效和声音。
2. 对照 `Scene2DRendererDesc::ownedBatch`。示例显式申请命令、CPU、引用数和保留字节预算，整张初始化只读图集。RenderGraph 声明实例流、采样图集和交换链目标，每次提交的完成凭据控制帧槽复用。预算不足要检查绘制批数和资源引用，不能改成占位完成或静默切换到 Prototype。
3. 在原版地址后追加 `?replay=clear` 或 `?replay=idle`，控制台应分别报告 phase=2、score=8 和 phase=3、missed=3。追加 `?replay=invalid` 应报 `RELAY-REPLAY`。用 Node 和可通过 require 加载的 Playwright 可自动复验原版：`node scripts/verify_skyrelay.cjs "$game/release" "$Workspace/Web Evidence"`，证据目录须不存在，可追加 Chrome 路径。自动验收工具不进入发布包。
4. 按上文航线练习修改项目的 `logic.arp`，执行 `cmake --build "$game/build"` 和 `cmake --install "$game/build" --prefix "$game/release"`，禁用浏览器缓存后重跑 clear。旧按键应漏接最后一盏，得到 7 分。改规则后同步修改自己的回放断言。

`ARP-PROJECT-WEB-EXCEPTIONS` 表示误用无窗口版本，`ARP-PROJECT-TEMPLATE-MISSING` 表示目标包缺少制作工件。`ARP-WEB-DEVICE` 时检查安全上下文、浏览器和适配器。图形模板使用固定 256 MiB 线性内存和 2 MiB 栈；不要把宿主的 JSPI 配置与传统 JS 异常静态库混用。

### Web 发布预检

适用于本版 Sky Relay 的 Emscripten 项目。每次 `cmake --install` 会比较构建产物和安装副本，写入 `web-release.json`。清单 `arp.skyrelay-web/1` 记录 MyGame.html、MyGame.js、MyGame.wasm、MyGame.data、NOTICE.txt、Apache-2.0.txt 的 SHA-256。一起保留七个文件，不要把不同版本的文件拼成一个目录。清单只检测本地文件与该次发布是否一致，不是发布方签名，也不检查线上服务器或用户缓存。

从安装版 arp-native-sdk 运行，`--check` 只需 Node.js，不需要 Playwright 或浏览器。以下练习用新目录模拟搬迁和漏传文件，不改原发布包。

```powershell
$copy = Join-Path $Workspace 'Web staging'
if (Test-Path $copy) { throw '请使用新目录' }
Copy-Item -LiteralPath "$game/release" -Destination $copy -Recurse -ErrorAction Stop
$receipt = node scripts/verify_skyrelay.cjs "$copy" --check | ConvertFrom-Json
if ($LASTEXITCODE -or $receipt.files -ne 6) { throw '预检未通过' }
Rename-Item -LiteralPath "$copy/NOTICE.txt" -NewName 'notice.hold'
node scripts/verify_skyrelay.cjs "$copy" --check
Rename-Item -LiteralPath "$copy/notice.hold" -NewName 'NOTICE.txt'
node scripts/verify_skyrelay.cjs "$copy" --check
```

中间一次应非零退出并报 `ARP-WEB-RELEASE-FILE NOTICE.txt`；前后两次应为 `arp.web-release-check/1`、files=6，manifestSha256 一致。完整浏览器验收会在新证据目录写入同一回执 `release.json`，再检查回放、存档、触摸与音频。

| 诊断 | 处理 |
|---|---|
| `ARP-WEB-RELEASE-FILE` | 补齐清单或文件；不接受空文件和符号链接。旧版没有生成清单的项目需使用本版模板重新发布。 |
| `ARP-WEB-RELEASE-MANIFEST` | 清单损坏、版本或文件集合不匹配。重新安装生成清单，不手填哈希。 |
| `ARP-WEB-RELEASE-HASH MyGame.data` | 预加载包与清单不同。重新构建，安装到空目录，一起部署 HTML、JS、Wasm、data 和附带文件。 |
| `ARP-WEB-RELEASE-INSTALL` | 安装副本与构建输出不一致，检查目标目录并换用新的发布路径。 |

#### 练习：单独关闭背景音乐

1. 打开不带 replay 的地址，点击画布，按空格暂停飞行。音乐应继续循环。按 M，预期控制台出现 `RELAY-MUSIC muted=1`。继续飞行并保持初始航道，第一次得分仍触发音效。再按 M 恢复音乐。
2. 看 `skyrelay.cpp` 的 Sound。两种声音都来自 ResourceManager 中的 AudioClipResource，通过 AudioPlaybackRegistry 播放。音乐使用包内循环点。ActionMap 触发 `toggleMusic` 只改变 Music 总线；脚本返回正 cue 时走 Sfx 总线。把 `musicVolume` 从 0.25 改为 0.125 后重建安装，原素材的音乐峰值应减半，音效峰值不变。
3. 普通游戏由 AudioSystem 的设备回调混音，不能同时手动 render。若没有 Web Audio，报 `RELAY-DEVICE-AUDIO`，检查浏览器设备支持。若已启动但无声，先在页面中点击、检查站点声音权限和标签页静音。不要用自动回放验证扬声器：回放明确离线，每个固定步混合 800 帧。
4. `verify_skyrelay.cjs` 在 Chrome 的音频输出节点观察非零 PCM、静音区间、得分音效和恢复，并在禁用 Web Audio 的测试页验证拒绝启动。证据在 `audio.json`，其中 errors 仅应包含故意触发的设备错误。原版验收依赖音乐素材长度和混音峰值，换素材后按实际制作参数修改断言。浏览器输出数据不等于物理扬声器声压。

#### 练习：重开后读回最高分

1. 在空的浏览器测试配置中打开 `MyGame.html?replay=clear`，等控制台报告 bestBefore=0、best=8 再关闭页面。同一配置、同一协议、域名和端口打开 `MyGame.html?replay=idle`，应为 score=2、bestBefore=8、best=8。回放键 `SkyRelay/replay.yaml` 和正常游戏键 `SkyRelay/record.yaml` 隔离。修改项目键名前缀即可隔离自己的练习，不能复用其他游戏的键。
2. 看 `skyrelay.cpp` 的 Record。Windows 使用文件工作线程，浏览器使用 `core::io::BrowserSaveSlot`，都交给 `VersionedYamlStore<Record>` 验证 type、contractVersion 和 best 范围。仅缺档时从零开始。浏览器先用 load 建立基线，再用 save 发起条件写入。循环轮询 take，只有 committed 才算写入成功；关闭标签页可能中止未完成的事务。
3. 在独立测试目录运行本节的 `verify_skyrelay.cjs`。验证器在隔离上下文里写入未知版本、超出范围的最高分和超出 4096 字节的内容，并在读取后模拟另一个写入者。预期 save.json 记录四种诊断，标准输出含 `"mode":"save"` 和 `"preserved":4`。修复方法见[接口说明](../../references/api.md#浏览器存档)。不要用清空整个数据库来处理单个坏档。

#### 练习：从触点到游戏动作

在正常游戏页操作，不要带 replay。查看项目的 `skyrelay.cpp` 和 `skyrelay.html`：

1. 把 `window.enableTouchInput()` 返回的真实容量交给 `InputSystem`。零表示没有启用触摸，保留键盘。壳页将 `Module.canvas` 绑定到 `#canvas`，仅在画布内禁用浏览器手势，不要在 JS 中模拟按键。
2. `pumpEvents` → `applyWindowInputToInputFrame` → `beginFrame`，先验证事件，再读取 Touch Begin。ARP 已把画布在页面上的位置和 CSS 缩放转换为窗口逻辑坐标，不用再乘设备像素比。移动或抬起不再次触发换道。方向和暂停与键盘 ActionMap 共用下一次固定步的参数，由 `logic.arp` 处理边界和状态转换。
3. 从中间航道点上部，控制台应有 `ARP-WEB-INPUT lane=0 phase=0`。点中部暂停后应为 phase=1。旋转后再点中部继续，点下部回到 lane=1。点画布外不产生动作。若要缩小中间区域，修改两条 y 阈值为窗口高度的 40% 和 60%，重编安装后在 35% 高度验证由暂停改为上移。
4. 原版验证工具还会测试触摸取消、失焦、横竖屏与键盘接续。成功时 `touch.json` 含 9 次输入且 errors 为空，并保留两张截图。这是 Chrome 合成触摸验收，未验证 iOS 或 Android 实机。

### WebAssembly

在已启用 Emscripten 环境的 PowerShell 中设置 `$Toolchain` 为工具链的 `cmake/Modules/Platform/Emscripten.cmake` 绝对路径。不要传 Windows 编译器。用 Node 执行无窗口验收：

```powershell
python scripts/project.py "$ArpRoot" --check --toolchain "$Toolchain"
python scripts/project.py "$ArpRoot" "$Workspace/Ticks" --profile minimal --toolchain "$Toolchain"
node "$Workspace/Ticks/release/MyGame.js"
node "$Workspace/Ticks/release/MyGame.js" --root-only
python scripts/project.py "$ArpRoot" "$Workspace/Actors" --profile mixed --toolchain "$Toolchain"
node "$Workspace/Actors/release/MyGame.js"
node "$Workspace/Actors/release/MyGame.js" --setup
```

发布整个 release，保持 MyGame.js 与 MyGame.wasm 相邻。两个无窗口模板使用 128 MiB 固定线性内存、2 MiB 栈，预算由项目 CMakeLists.txt 声明。若出现 ARP-PROJECT-WEB-RUNTIME，恢复 SDK 自带的 wasm_random_get.js，不从其他版本拼接。ARP-PROJECT-WEB-TOOLCHAIN 需要检查工具链文件、激活的环境及是否误传了 --compiler。

### macOS

仅适用于 macOS 原生 Darwin 目标包，需匹配的 AppleClang、xcrun 和 Ninja。此配方等待 macOS 实机验证，不能作为 iOS 或 Metal 发行证据。先从目标包 `share/ArpGame/target.json` 读取 architectures 和 deploymentTarget，不能用 Windows 或 Web 的库。以下命令从本 Skill 根目录运行：

```sh
python3 scripts/project.py "$ArpRoot" --check
python3 scripts/project.py "$ArpRoot" "$Workspace/Ticks" --profile minimal
"$Workspace/Ticks/release/MyGame"
"$Workspace/Ticks/release/MyGame" --root-only
python3 scripts/project.py "$ArpRoot" "$Workspace/Actors" --profile mixed
"$Workspace/Actors/release/MyGame"
"$Workspace/Actors/release/MyGame" --setup
```

`--check` 逐一用 lipo 比对 lib 目录下静态库的实际架构，随后用 CMake 验证已安装的 ArpGame 与当前编译器。默认选择当前进程架构。Apple Silicon 上的转译进程可能报告 x86_64；可明确传 `--macos-arch arm64`，但产物仍需在兼容机器运行。不要将不同架构和版本的包合并安装。

手写 CMake 工程须在首次配置时指定 `-DCMAKE_OSX_ARCHITECTURES=arm64` 和 `-DCMAKE_OSX_DEPLOYMENT_TARGET=13.0`（值仅举例，目标架构必须在清单中，版本不能低于清单）。通用库允许选一个架构或同时选两者。架构不符报 ARP-SDK-MACOS-ARCH，最低版本不符报 ARP-SDK-MACOS-DEPLOYMENT；换匹配目标包或用正确选项重新配置，不能改清单绕过。ARP-PROJECT-MACOS-ARCHIVE 表示库与清单不符，应从同一发行包重新安装。

### macOS 应用包

仅供目标平台验证的原型。使用与本机架构匹配、带已制作字体、音频和完整 Shader 工件的 Darwin SDK。只在可信来源的程序上运行验证器。先按上一节通过 `--check`，再从安装的本 Skill 目录运行：

```sh
game="$Workspace/Sky Mac"
python3 scripts/project.py "$ArpRoot" "$game" --profile skyrelay
app="$game/release/MyGame.app"
python3 scripts/verify_macos.py "$app" --layout-only
python3 scripts/verify_macos.py "$app"
open "$app"
```

- `layout-only` 只核对 Info.plist、程序、许可证、资源及六件 Shader 工件，不执行二进制。缺少任何一项应报 ARP-MAC-PAYLOAD。练习时在副本中移出 `Contents/Resources/shaders/scene_2d_sprites.metal`，验证拒绝后从同一次构建重新安装，不能手改摘要。
- 完整验证要求 macOS 图形会话、Metal、xcrun。脚本在带空格的临时目录中搬迁应用，检查系统动态依赖，再以 `--offline` 运行两次固定输入回放。预期 replay-passed、clear 得 8 分、idle 漏 3 个且最高分仍为 8。验证同时覆盖包内存档拒绝和坏档诊断。此检查不替代画面回放分析。
- 工程用 Objective-C++ 编译同一份 skyrelay.cpp。固定 960×540 像素，明确关闭高密度背板；本模板不支持调整窗口尺寸。资源从 NSBundle 的 Resources 下定位，仍走 Resource 和 RenderGraph。实际存档写入用户 Application Support 下以应用 ID 命名的目录，回放和正常游戏使用不同文件。自有项目先改 CMake 的 MACOSX_BUNDLE_GUI_IDENTIFIER，再修改 logic.arp、重建安装和更新预期。
- 此路径不包括签名、公证、商店发行或 iOS。未在真实 Mac 上执行前不得标注 Platform Validated。Windows 的 RenderDoc 截帧不能充当 Metal 证据。

### 两种宿主的修改和验收

- minimal：正常应输出 `ARP-GAME-READY minimal structure=stable ticks=1`。查看项目中 TickCounter 的固定步回调。传入 `--root-only` 会使遍历预算仅容纳根节点，应非零退出并报 `ARP-GAME-SCENE-BUDGET`。恢复正常预算后重试。
- mixed：`logic.arp` 的 create 通过 arp_scene 创建对象，成功输出 `ARP-GAME-READY mixed value=42 objects=1`。默认脚本没有 setup，传入 `--setup` 应报 `ARP-GAME-SCRIPT-ENTRY`。将 create 返回值改为 73，执行 `cmake --build "$Workspace/Actors/build"` 和 `cmake --install "$Workspace/Actors/build" --prefix "$Workspace/Actors/release"`，无参数重跑应读到 value=73，objects 仍为 1。改脚本后只复制脚本文件不会更新已嵌入的代码。
- 若出现 `ARP-SDK-BINARY-ABI-MISMATCH`，对齐 SDK 和工具链并在新目录配置；`ARP-PROJECT-PROFILE-TARGET` 表示当前目标不提供所选模板，不能按 Windows 示例推断能力。

## 初始化与再发布练习

目标：用 C++ 宿主调用 ArpScript，进入场景时额外创建一个检查点并修改奖励。只需要安装版 SDK、本 Skill 和对应工具链。进入本 Skill 根目录，选一个不存在的项目目录。按平台只执行一条：

```powershell
# Windows / MinGW
python scripts/project.py "$ArpRoot" "$Workspace/Setup Lab" --profile mixed --lesson setup
# WebAssembly / Node
python scripts/project.py "$ArpRoot" "$Workspace/Web Lab" --profile mixed --lesson setup --toolchain "$Toolchain"
```

macOS 使用 Darwin SDK 和 `python3 scripts/project.py "$ArpRoot" "$Workspace/Setup Lab" --profile mixed --lesson setup`，尚待实机验证。

工具自动跑四次，最后一行应为含 `"lesson": "mixed-setup/1"` 和 `"status": "passed"` 的 JSON。结束后两个版本都在练习目录中。进入该目录后，可按下表重跑。Web 把 `./release/MyGame.exe` 换成 `node ./release/MyGame.js`，macOS 去掉 `.exe`；updated 同理。

| 命令 | 预期 | 对照位置 |
|---|---|---|
| `./release/MyGame.exe` | `value=42 objects=1` | `before.arp` 的 create 创建 Actor |
| `./release/MyGame.exe --setup` | 退出 1，`ARP-GAME-SCRIPT-ENTRY` | 原脚本没有 setup，宿主在 resolve 时停止 |
| `./updated/MyGame.exe` | `value=42 objects=1` | `logic.arp` 新增了函数，但宿主未调用 |
| `./updated/MyGame.exe --setup` | `value=73 objects=2` | 宿主先调用 setup 创建 Checkpoint，再调用 create 读取奖励 |

自己改一次：在 `logic.arp` 中把 `reward = 73` 改为 `reward = 100`。执行 `cmake --build build` 和 `cmake --install build --prefix changed`，用新目录的程序带 `--setup` 运行。应得到 `value=100 objects=2`，旧的 updated 仍返回 73。原因是模板在构建时把脚本嵌入宿主，Interpreter 在启动时读取嵌入的版本。普通项目不加 `--lesson`，该选项只对新建 mixed 项目生效。

## TileMap 地图加载与碰撞

从 Windows 安装版 arp-native-sdk 目录运行。设 `$ArpRoot` 为安装根目录，`$Workspace` 为可写工作目录。使用 SDK 匹配的 MinGW、Ninja、CMake。本包自带一张两格地图及其图集，无需 Editor、Player 或其他 Skill。

```powershell
$game = "$Workspace/Tile Map"
python scripts/project.py "$ArpRoot" "$game" --profile tilemap
& "$game/release/MyGame.exe" --probe 0.5 0.5 0.2
& "$game/release/MyGame.exe" --probe 1.5 0.5 0.2
& "$game/release/MyGame.exe" --view 0 0 4 4
& "$game/release/MyGame.exe" --view 8 0 4 4
```

1. **定位资源。** 生成工程里的 room.yaml 绑定图集、切片精灵、瓦片集和地图的 UUID。atlas.yaml 和 atlas.png 是配套图集。tileset.yaml 的 tileWorldSize 为 1，编号 1 是地板，2 是带盒碰撞的墙；visualId 必须指向 room.yaml 中的精灵 UUID。map.yaml 的 tileSetId 指向瓦片集，chunkTiles 为 4，每个区块最多覆盖 4×4 格。cells 的 x、y 是区块内坐标。不要拿地图的资源 UUID 当作 tileId。
2. **导入与加载。** 看项目 tile_room.cpp 的 TileRoom::load。它把五个文件放进 ResourceSourceSet，要求预加载输入，再按 SpriteAtlasResource → SpriteResource → TileSetResource → TileMapResource 的依赖顺序通过 ResourceManager 加载。TileRoom 是项目适配代码，不是引擎的通用房间格式。换图集时同步更新元数据、图片和切片绑定。
3. **查碰撞。** [tilemap.cpp](tilemap.cpp) 的 --probe 参数是世界坐标 X Y 和圆半径。默认原点为 (0,0)，两个格子中心的查询分别返回 `{"hits":0}`、`{"hits":1}`。圆必须完全位于 room.yaml 的 view 内。先将半径改为 0，预期 ARP-ROOM-PROBE-BOUNDS，再恢复 0.2。
4. **切换驻留。** --view 的参数为左下角 X Y、宽、高。每次启动先加载 room.yaml 的初始区域并核对 probes，再切换到指定视口。两个视口分别得到 `{"chunks":1,"cells":2,"colliders":1}` 和 `{"chunks":0,"cells":0,"colliders":0}`。区块离开视野会移除物理体；地图资源本身仍在内存。cells 是 CPU 侧提取条目，不是 GPU 绘制次数。

**修改一次，并验证旧包不变。** 将项目 map.yaml 中 (1,0) 的 tileId 从 2 改为 1，暂时不要动 room.yaml。

```powershell
cmake --install "$game/build" --prefix "$game/check"
& "$game/check/MyGame.exe" --probe 1.5 0.5 0.2
```

预期 `ARP-ROOM-HITS probe=1 expected=1 actual=0`。若本意是开通道，确认该格确实是地板后，把 room.yaml 第二个探针的 hits 改为 0。若本意仍是墙，恢复 tileId，不要篡改探针。

```powershell
cmake --install "$game/build" --prefix "$game/open"
& "$game/open/MyGame.exe" --probe 1.5 0.5 0.2
& "$game/release/MyGame.exe" --probe 1.5 0.5 0.2
```

开通道版返回 0，旧版返回 1。只改素材重新 install 即可；改 C++ 先执行 `cmake --build "$game/build"`。发布时移动整个目录，缺少 assets/atlas.png 报 ARP-ROOM-READ，非法 tileId 报 ARP-2D-TILEMAP-CELL，视口宽高非正报 ARP-2D-TILEMAP-VIEWPORT。--probe 和 --view 不提交 GPU 工作。

## TileMap 的 RenderGraph 绘制

按上节制作两版地图，或先从安装版 arp-native-sdk 目录执行 `python scripts/project.py "$ArpRoot" "$game" --profile tilemap` 创建默认项目。运行绘制需要 Windows Vulkan；--render 在隐藏窗口画三帧，--show 保持窗口到关闭。

```powershell
& "$game/release/MyGame.exe" --render
& "$game/release/MyGame.exe" --show
& "$game/open/MyGame.exe" --render
```

两版都应返回 frames=3、cells=2、draws=1。默认版 colliders=1，右格为半透明蓝墙。开通道版 colliders=0，左右两格都使用地板切片。--view 仅测试区块驻留，不会改变下次进程的相机。实际绘制以 room.yaml 的 view 中心为相机，按宽高中较小的缩放比装入 640×360 窗口。

从 [tilemap.cpp](tilemap.cpp) 的 TileRoom::load 开始：项目里的 tile_room.cpp 按图集、精灵、可选动画、图块集、地图的顺序加载 Resource，再由 TileMapRuntime::updateResidency 更新区块和碰撞体。查碰撞用 --probe，按时间查动画用 --sample，二者都不需要窗口。

绘制看 [sprite_view.h](sprite_view.h) 的 SpriteView::render。把 TileMapRuntime::items() 交给 SpriteDrawPlan，再复制到 SpriteDrawPacket；从 ResourceManager 找回同一图集，用 Scene2DRenderPipeline::prepareAtlas 准备纹理。每帧 acquire 后调用 renderGraphFrame，present 使用 graph.submissionCompletion()。结束时先释放帧图引用，再排空 GPU 提交。静态地图和定时采样可复用绘制包；--show 下的动画每帧重新采样和构建绘制包。

**失败与修复。** 在发布副本暂时移走 shaders/scene_2d_sprites.spv，--render 应报 ARP-TILE-PIPELINE；同一份地图的 --probe 仍能工作。重新安装整套配套 Shader 工件。ARP-TILE-NO-SPRITES 先查图集和 CPU 提取结果，ARP-TILE-CAPTURE-BEGIN 先查是否通过 RenderDoc 注入。

**复核画面。** 在已安装 RenderDoc 的 PowerShell 中，从本 Skill 目录执行。下列分析器只针对默认素材、默认视口和上节单格修改，使用新输出前缀，避免旧报告混淆结果。

```powershell
$env:ARP_SPRITE_ANALYZER = (Resolve-Path scripts).Path
foreach ($version in 'release','open') {
    $prefix = "$Workspace/tile-$version"
    renderdoccmd capture -w "$game/$version/MyGame.exe" --capture "$prefix"
    $env:ARP_SPRITE_CAPTURE = "${prefix}_capture.rdc"
    $env:ARP_SPRITE_EXPECT = if ($version -eq 'release') { 'tile-wall' } else { 'tile-open' }
    $analyzer = Join-Path $env:ARP_SPRITE_ANALYZER 'analyze_sprite.py'
    Start-Process qrenderdoc.exe -WindowStyle Hidden -Wait -ArgumentList "--python `"$analyzer`""
    Get-Content "${prefix}_capture.json" -Raw
}
```

同名 BMP 来自 Present 回放。JSON 应显示一次绘制、两个实例和 16×8 图集。第二个 UV 矩形从 [8,0,8,8] 改为 [0,0,8,8]。分析器还会核对每个格子和背景像素；出错时检查 .rdc.error.txt。

## 从 Copperlight 提取动画地图

这个工程只带地图和它的依赖，不需要游戏宿主、脚本、Editor 或其他 Skill。在 Windows 安装版 arp-native-sdk 内执行。$ArpRoot 是安装根目录，$game 是尚不存在的工程绝对路径。

```powershell
& ./tools/arp_level_check.exe examples/dungeon
python scripts/project.py "$ArpRoot" "$game" --profile tilemap --tile-room examples/dungeon
& "$game/release/MyGame.exe" --probe -15.5 -15.5 0.2
& "$game/release/MyGame.exe" --probe 0.5 0.5 0.2
& "$game/release/MyGame.exe" --render 0.20
& "$game/release/MyGame.exe" --show
```

预检返回 chunks=16、cells=1156、colliders=128、probes=2。两个探针分别命中 1、0。地图是 32×32 格；同一格上的地面和前景是两个绘制项。--render 在给定时刻画三帧，返回 `{"frames":3,"cells":1156,"draws":1,"colliders":128}`。--show 按实际经过的秒数循环播放，关窗退出。

**从瓦片找到帧。** 看生成项目的 map.yaml，tileId 4 出现四次。在 tileset.yaml 找 id 4，它的 animated 为 true，所以 visualId 指向 [room.yaml](../dungeon/room.yaml) 的动画 UUID，而非单个精灵。动画的 frames 依次引用两个 Sprite UUID，sprites 再把它们绑定到 atlas.yaml 的 tile_0029 和 tile_0032。不要根据切片名推算 UUID。

1. tile_room.cpp 通过 ResourceManager 依次加载图集、六个精灵、循环动画、瓦片集和地图。四个静态切片、两个动画帧都来自同一张图集。原游戏 content.yaml 中与地图无关的角色、HUD 和玩法不在本项目内。
2. [tilemap.cpp](tilemap.cpp) 通过 TileMapRuntime::extract(seconds) 采样，更新 SpriteDrawPlan 与 SpriteDrawPacket，将结果交给 Scene2DRenderPipeline::renderGraphFrame。切片变化不需要重建碰撞体。地图采样不派发角色的帧事件。
3. 只查 CPU 结果时，用 --sample 传入绝对秒数和 **Sprite** UUID。未加载的编号报 ARP-TILE-SPRITE-ID，不等同于已加载但这一帧没有实例。

```powershell
$first = '20000000-0000-4000-8000-000000000031'
& "$game/release/MyGame.exe" --sample 0 $first
& "$game/release/MyGame.exe" --sample 0.20 $first
& "$game/release/MyGame.exe" --sample 0.32 $first
```

两帧各 0.16 秒，第一帧实例数依次是 4、0、4。只把项目 room.yaml 中第一帧的 seconds 改为 0.32，保留第二帧的 0.16：

```powershell
& ./tools/arp_level_check.exe "$game"
cmake --install "$game/build" --prefix "$game/slower"
& "$game/slower/MyGame.exe" --sample 0.20 $first
& "$game/slower/MyGame.exe" --sample 0.35 $first
& "$game/slower/MyGame.exe" --render 0.20
```

改版在 0.20 秒的实例数为 4，0.35 秒为 0。绘制项和碰撞体数量不变。验证画面时复用上节 RenderDoc 命令，版本换为 release 和 slower，捕获参数用 `--capture "$prefix" 0.20`，两版的 ARP_SPRITE_EXPECT 均设为 project。检查 JSON 的 batches[0].rects，四个 16×16 矩形由 (128,32) 变为 (80,32)，其他切片不变。比较同名 BMP，只有四个动画格改变。

**失败与修复。** 将项目副本 room.yaml 的 loop 改为 false，运行 `& ./tools/arp_level_check.exe "$game"` 应退出 1 并报 ARP-2D-TILEMAP-ANIMATION-CONTRACT。改回 true。若报 ARP-2D-ANIMATION-FRAME-INVALID，先查每帧的 spriteId 指向已登记的精灵，再查 seconds 为有限正数，不能用 0 秒跳帧。

**换自己的地图。** 将 --tile-room 指向自己的目录，提供 room.yaml、atlas.yaml、atlas.png、tileset.yaml、map.yaml。按上面的引用顺序从瓦片 visualId 追溯所有依赖，分别设置视口和已知通道、障碍处的探针；纯静态地图使用版本 1，带循环动画用版本 2。预检失败不创建工程，也不会从默认模板补文件。若素材来自 Copperlight 制作项目，四份 dungeon.atlas.yaml、dungeon.png、dungeon.tileset.yaml、dungeon.tilemap.yaml 分别对应后四个文件；room.yaml 只保留该图的资源绑定，不能拿整个 content.yaml 改名代替。

## 四元数插值与挂点旋转

在安装版 arp-native-sdk 目录创建 mixed2d 项目。已有本版项目时跳过第一行。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d
& "$game/release/MyGame.exe" --turn 0
& "$game/release/MyGame.exe" --turn 0.5
& "$game/release/MyGame.exe" --turn 1
& "$game/release/MyGame.exe" --turn 0.5 reverse
```

前三次输出 JSON，tip 分别约为 [5,4,0]、[4.41421,5.41421,0]、[3,6,0]。参数为 0 到 1 的归一化进度，不是秒数或角度。非法进度报 ARP-TURN-ARGS。

1. 在 mixed2d.cpp 的 turnMount 中，宿主用 fromYawPitchRoll(0, 0, 90) 创建绕正 Z 轴的目标旋转。把四元数作为值传给脚本。
2. logic.arp 的 turn_mount 把 Pivot 放到 (3,4,0)，Tip 挂在本地 Z=2。先用 90 度偏航把正 Z 转向正 X，再用 quat_slerp 从单位旋转插值。quat_mul(sweep, base.rotation) 先应用右边的基准旋转，再应用这次转动。
3. 宿主读取 Pivot 姿态并生成 T 和 R。脚本 project_tip 用 mat4_multiply(T, R) 和 mat4_transform_point 计算世界点，与场景实际的 Tip.world_transform() 对照。这里父对象位于根下且缩放为一，不需要转置矩阵。

最后一条故意把矩阵顺序改为 R × T，应退出 1 并报告 ARP-TURN-ORDER 和两组坐标。修复方法是先旋转局部偏移，再平移，使用 T × R。此练习只验证脚本与场景计算，不打开窗口。

**修改练习**：把 logic.arp 中 tip_pose.set_translation 的 Z 从 2 改为 4，重新发布，半程应为 [5.82843,6.82843,0]。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/longer"
& "$game/longer/MyGame.exe" --turn 0.5
```

## 画布标记与相机同步

从已安装的 arp-native-sdk 目录执行。使用新的工程路径，已有本版 mixed2d 工程时跳过创建。参数依次为每世界单位像素数、相对画布中心的逻辑像素偏移 X、Y（向上为正），可选 rotate 将地图逆时针转 90 度。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d
& "$game/release/MyGame.exe" --canvas 100 120 160
& "$game/release/MyGame.exe" --canvas 50 120 160
& "$game/release/MyGame.exe" --canvas 100 120 160 rotate
& "$game/release/MyGame.exe" --canvas 0 120 160
```

项目 logic.arp 的 place_marker 创建画布和子对象。默认使用单位矩阵，仅把超出小地图半径的点投到圆周。前两次 pixels 都约为 [60,80]；每单位像素数减半，before 从 [0.6,0.8] 变为 [1.2,1.6]。rotate 的 pixels 约为 [-80,60]。最后一次退出 1 并报告 ARP-CANVAS-PPU，改用正数。把脚本 radius 改为 50.0，重建安装后首例 pixels 应为 [30,40]。

[宿主](mixed2d.cpp) 的 canvasMarker 在相机移动到 [3,-2] 后重新 applyCamera，after 相对 before 增加 [3,-2]。这只核对场景坐标；实际绘制时在提取前应用相机，窗口缩放与黑边仍归视口处理。

## 按种子生成方向并移动

从安装版 arp-native-sdk 下创建 mixed2d 项目。已有本版项目时跳过第一行。--steer 的三个参数依次是无符号种子、目标半径和移动距离；位置取自场景对象，朝向以正 X 为零、正 Y 为上，单位为弧度。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d
& "$game/release/MyGame.exe" --steer 42 5 2
& "$game/release/MyGame.exe" --steer 42 5 12
& "$game/release/MyGame.exe" --steer 0 5 2
& "$game/release/MyGame.exe" --steer 42 0 2
```

第一条运行命令应输出 JSON，x 约 0.145118，y 约 -1.994728，radians 约 -1.49817349。再运行一次结果相同。第二条方向不变，但距离限制在半径 5。种子 0 也是有效输入，朝向约为 -0.58563232。

看 mixed2d.cpp 中的 random.emplace 和 logic.arp 中的 steer。宿主在脚本会话外创建 SeededRandom，以原生引用借给脚本。unit() 每次推进随机流；每次选目标时抽一次，连续移动时应复用目标，不能每帧重新抽取。要回放同一过程，除种子外还要保持采样顺序相同。不要把这个宿主借出的引用保留到宿主销毁后。

脚本将一次采样映射到一圈，使用 cos 和 sin 定位目标，再以 clamp 和 vec3_lerp 控制行程。atan2 的参数顺序为 Y、X。修改练习：把 travel 从 2 改成 0，位置应回到原点，目标朝向不变。

最后一条故意使目标与起点重合，退出 1 并报告 ARP-STEER-COINCIDENT。半径改为 1e-9 时，归一化后的方向在目标上没有正投影，拒绝并报告 ARP-STEER-DIRECTION。恢复半径 5；实际游戏可在调用前把重合情况当作已到达，保留原朝向。负种子、负距离或非有限输入报 ARP-STEER-ARGS，退出 2。本练习不打开窗口。

## 序列帧结束后发射粒子

在安装版 arp-native-sdk 目录创建默认 mixed2d 项目。已有本版默认项目可以跳过第一行。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d
& "$game/release/MyGame.exe" --sprites front --render
& "$game/release/MyGame.exe" --sprites behind --render
& "$game/release/MyGame.exe" --sprites loop
```

第一条运行命令末行是 `ARP-MIXED2D-FINISH tick=4 rest=0 layer=0 order=1`。第二条只把 order 改成 -1，蓝色粒子完全被不透明精灵遮挡。第三条故意加载循环片段，退出 1 并报告 ARP-MIXED2D-NOT-COMPLETE。换回单次播放；若自有动作仍未结束，检查暂停、速率和总时长是否超过示例的一秒等待上限。

1. 在 mixed2d.cpp 的 sprites 中，由 Resource 载入图集、粒子特效和片段。front 和 behind 传给 loadClip 的 loop 为 false。默认两帧各 0.125 秒，16 Hz 固定步的第 2 步只是进入末帧，第 4 步才播完。
2. 看 logic.arp 的 setup_visual 和 finish_visual。先 configureEffect，再等固定更新后的 completed()。这是持续状态，处理成功后宿主不再轮询。脚本将粒子和精灵放在同一层，按 order 决定先后，发射一次，重播同一片段并暂停在首帧。
3. 再推进两步，第一步生成粒子，第二步更新其年龄。SceneSpriteExtractor 提取精灵和粒子，由 SpriteView 经过 RenderGraph 绘制。改用自有资源时不要把 tick=4 或像素数量写成游戏逻辑。

**自己改一次**：在 finish_visual 中把 `var order: int = 1` 改成 3，重新发布。front 应报告 order=3，仍在前景。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/edited"
& "$game/edited/MyGame.exe" --sprites front --render
```

**验证遮挡**：装有 RenderDoc 时从原版发布目录捕获，使用本包的分析脚本。两份报告均应为一次绘制、两个实例；默认素材下 front 的 visiblePixels=4624，behind 为 0。脚本还会检查两个 UV 矩形的提交顺序。

```powershell
$env:ARP_SPRITE_ANALYZER = (Resolve-Path scripts).Path
foreach ($mode in 'front','behind') {
    $env:ARP_SPRITE_EXPECT = "finish-$mode"
    $env:ARP_SPRITE_CAPTURE = "$game/finish-${mode}_capture.rdc"
    renderdoccmd capture -w "$game/release/MyGame.exe" --sprites $mode --capture "$game/finish-$mode"
    Start-Process qrenderdoc.exe -ArgumentList ('--python "{0}/analyze_sprite.py"' -f $env:ARP_SPRITE_ANALYZER) -WindowStyle Hidden -Wait
    Get-Content "$game/finish-${mode}_capture.json"
}
```

## mixed2d 脚本精灵与粒子

已创建 mixed2d 工程时，用 `& "$game/release/MyGame.exe" --sprites tune --render` 检查发射前改参。setup_visual 先绑定特效资源，再用 configure 指定已载入的角色精灵 ID、寿命、大小、速度散布、颜色与种子。预期 size=0.5 lifetime=1。重配会清空模拟，不要每帧重配。把大小改到 0.75 后重新构建安装再核对。--sprites bad-life 用零寿命触发 ARP-MIXED2D-PARAMETERS，改回正数。

角色向右移动之后，特效应当跟着角色，还是留在命中点？用同一个工程和同一张图集，只改变粒子的坐标空间。Windows 安装版 arp-native-sdk 目录内执行。$ArpRoot 是安装根，$game 是尚未创建的工程绝对路径。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d --lesson sprites
& "$game/release/MyGame.exe" --sprites local --show
& "$game/release/MyGame.exe" --sprites world --show
```

建项命令编译并发布一个可编辑的项目，自动运行下表七种模式。末行 JSON 的 lesson 为 mixed2d-sprites/1、status 为 passed。cases 中的 function 对应项目 logic.arp 中的函数，api 是要学习的接口，result 和 exit 是核对过的输出和退出码。missing 和 loop 必须失败才算练习通过。--lesson sprites 只适用于随包默认图集，不会修改项目脚本。

已有项目直接运行 MyGame.exe。--show 显示**固定步结束后的快照**，窗口标题标明模式，关窗后输出结果。换成 --render 用隐藏窗口绘制三帧；省略两者只进行逻辑和场景提取。要验证连续动画，使用 sprite2d 的动画预览。不要将 --show、--render 和 --capture 混用。

| 模式 | 末行结果 | 说明 |
|---|---|---|
| local | ARP-MIXED2D-SPRITES frame=1 actor=1 particle=-0.25 | 粒子的局部位置 -1.25 加上对象位移 1。 |
| world | ARP-MIXED2D-SPRITES frame=1 actor=1 particle=-1.25 | 世界空间粒子留在原位。 |
| paused | ARP-MIXED2D-SPRITES frame=0 actor=1 particle=-0.25 | 停的是动画，不是对象或粒子。 |
| front | ARP-MIXED2D-FINISH tick=4 rest=0 layer=0 order=1 | 动作播完，粒子绘制在角色前面。 |
| behind | ARP-MIXED2D-FINISH tick=4 rest=0 layer=0 order=-1 | 同样发射了粒子，但被角色完全遮挡。检查 finish_visual 中的 set_sorting。 |
| missing | ARP-MIXED2D-EFFECT，退出 1 | 把精灵 ID 误传给了特效，改回 spark.yaml 声明的资源 ID。 |
| loop | ARP-MIXED2D-NOT-COMPLETE，退出 1 | 循环片段不会播完。改用非循环片段，或对循环动作改用帧事件。 |

**怎样迁移到自己的游戏。** 挂在移动角色上的光效选择 OwnerLocal，传相对角色的偏移；停留在场景中的命中效果选择 World，传命中点的世界坐标。本例在角色位于原点时发射，因此两个输入数值相同。换成移动中的角色，不能把局部偏移直接当作世界坐标。要替换切片与时长，见[换角色图集和粒子](#mixed2d-换角色图集和粒子)。

1. **宿主提供什么。** [mixed2d.cpp](mixed2d.cpp) 先注册 registerSpriteComponents，给每个动画组件 4 条事件、每个发射器 1 个粒子的容量。安装脚本模块和注册场景工厂是两件事。install2D 要求有效物理世界，但该例没有注册刚体、字体或声音组件。
2. **谁加载资产。** 宿主通过同一个 ResourceManager 加载 atlas.yaml、atlas.png、两帧精灵、循环动作和 spark.yaml。这里特效使用第二帧的精灵。传给脚本的是已加载资源的 UUID，不是文件路径或图集切片名。
3. **脚本做什么。** 看项目 logic.arp 的 setup_visual（[模板](mixed2d.arp)）。SpriteRendererComponent 来自 arp_scene；SpriteAnimationComponent、ParticleEmitter2DComponent 和 ParticleSpace2D 来自 arp_scene2d。精灵和动画要挂在同一对象。先 play_resource，再设置速度和暂停。调用 configureEffect 时选择 OwnerLocal 或 World，成功后才能 burst。
4. **如何更新。** 两次固定步各 0.0625 秒，中间由 move_visual 移动对象。SceneSpriteExtractor 读取场景，sprite_view.h 使用 SpriteDrawPlan 和 RenderGraph 绘制。每个快照有一个精灵、一个粒子。演示的读取逻辑要求两者分层，角色层 0、特效层 1。不要逐帧重新配置发射器，否则会重置已有粒子。

**改一次脚本。** 将 move_visual 的 `actor.set_local_xy(1.0, 0.0)` 改为 `actor.set_local_xy(0.5, 0.0)`，重新发布到另一个目录：

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/changed"
& "$game/changed/MyGame.exe" --sprites local --render
& "$game/changed/MyGame.exe" --sprites world --render
```

两版 actor 都变为 0.5，local 的 particle 变为 -0.75，world 仍为 -1.25。碰到 ARP-MIXED2D-ASSET，先检查 assets 下的图集和 spark.yaml。ARP-MIXED2D-CLIP 说明动作没能绑定；检查资源类型和管理器生命周期。

**截帧。** 按地图绘制章节的 RenderDoc 流程，将游戏参数换成 `--sprites local --capture "$prefix"`，分析模式用 project。原版 local 和 world 均为一次绘制、两个实例，640×360 画面中粒子中心 x 约为 297 和 207。paused 只将角色 UV 矩形从 [8,0,8,8] 换到 [0,0,8,8]。

## mixed2d 换角色图集和粒子

需要在 ArpScript 中控制自己的角色时，用 --profile mixed2d。下面以随包 Sky Relay 图集代替默认素材，不需要该游戏的宿主或脚本。将 $ArpRoot 设为安装根，$game 设为尚未创建的工程绝对路径。从 Windows 版 arp-native-sdk 目录运行：

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d --atlas examples/project/relay.atlas.yaml examples/project/relay.png --timed-frame ship0 25 0.0625 --timed-frame ship1 26 0.125 --timed-frame ship0 27 0.125 --view-ppu 4 --particle-slice beacon
& "$game/release/MyGame.exe" --sprites local
```

原版输出 `ARP-MIXED2D-SPRITES frame=1 actor=1 particle=-0.25`。先核对资源和时序。ship0 在时间轴上出现两次，两个时段引用同一个 Sprite UUID，但秒数和事件不同。beacon 不是动画帧，它通过 --particle-slice 单独绑定到 spark.yaml 的 spriteId。生成器会预检全部切片，再写入工程。不要用动画的第二帧替代丢失的粒子。

**按美术尺寸设置位置。** atlas.yaml 中的 pixelsPerUnit 决定每个世界单位对应多少贴图像素；--view-ppu 是每个世界单位在屏幕上占多少像素。这里 ship1 是 44×30、pixelsPerUnit=1，在 4 倍显示时宽 176 像素。原版仅相距 1.25 世界单位，会相互遮挡。编辑项目 logic.arp：

- setup_visual 把 `offset.x = -1.25` 改成 `offset.x = -40.0`。
- move_visual 把 `actor.set_local_xy(1.0, 0.0)` 改成 `actor.set_local_xy(32.0, 0.0)`。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/edited"
& "$game/edited/MyGame.exe" --sprites local --render
& "$game/edited/MyGame.exe" --sprites world --render
& "$game/edited/MyGame.exe" --sprites paused --render
```

local 返回 frame=1、actor=32、particle=-8，world 的粒子留在 -40，paused 只把帧索引变为 0。用上一节的 --capture 路径复核时，角色中心 x=320+32×4=448，粒子中心分别为 288、160。两种空间下 UV 都是 [44,184,44,30] 和 [182,185,19,23]，暂停只将前者改为 [0,184,44,30]。

**替换和修复。** 将 --atlas 后的两份输入换成自己的 YAML、PNG，按清单填写 --timed-frame 和 --particle-slice。故意把 beacon 改成 unknown，建项应报 ARP-ATLAS-SLICE-MISSING unknown 并且不创建工程。恢复实际切片名。编辑生成的 sprite_binding.h 时，不同切片必须使用不同 UUID，否则启动时报 ARP-SPRITE-SLICE-ID。若发布目录缺 spark.yaml，会在运行脚本之前报 ARP-SPRITE-EFFECT；恢复已声明的资源再安装，不要拿裸 PNG 代替特效配置。该流程使用单张图集，语音和 UI 不在本练习内。

## mixed2d 凸多边形与命中列表

为什么射线能通过的缝隙，带半径的角色却过不去？用相同路径、相同过滤规则，对比点射线和圆形扫掠。另用一次重叠检查，判断圆停在三角形顶端附近是否接触它。Windows 安装版 arp-native-sdk 目录内运行，$ArpRoot 是安装根，$game 是新工程绝对路径。只运行物理查询，不需要窗口。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d
foreach ($mode in 'compare','filtered','miss') {
    & "$game/release/MyGame.exe" --polygon $mode
    if ($LASTEXITCODE) { throw $mode }
}
foreach ($mode in 'winding','short','zero') {
    & "$game/release/MyGame.exe" --polygon $mode
    if ($LASTEXITCODE -ne 1) { throw $mode }
}
```

第一行应为 `ARP-MIXED2D-POLYGON overlap=Ramp ray=Gate sweep=Ramp,Gate`。

| 模式 | 结果和原因 |
|---|---|
| compare | Ramp 顶点高 0.5，路径高 0.75。射线从上方通过；半径 0.375 的圆覆盖了 0.25 的间隙。Gate 半径为 1，射线和圆都会碰到。 |
| filtered | overlap=none ray=Gate sweep=Gate。查询 mask=1，排除了 category=2 的 Ramp，几何形状不变。 |
| miss | 三项均为 none。路径和重叠探针高度改为 2；查询成功但没有命中。 |
| winding | ARP-PHYSICS2D-CONVEX-WINDING。恢复 left、right、top 的逆时针顺序。 |
| short | ARP-PHYSICS2D-CONVEX-COUNT。两个点不能构成多边形，补回 top。 |
| zero | ARP-PHYSICS2D-QUERY-CONFIG。射线位移不能为零。检查当前位置是否重叠应改用 overlap_hits。 |

1. 在[脚本](mixed2d.arp)中找到 add_ramp。用物体局部空间的 Vec2 调用 set_points，再把 ShapeType.Convex 的描述传给已初始化刚体的 add_collider。前者成功只说明坐标列表能读入，后者才检查形状。不要把场景位置再加到每个点上。
2. polygon_queries 将 overlap_hits、raycast_hits、shape_cast_hits 的三个结果保留下来，再分别交给 hit_names。列表里的元素按 PhysicsQueryHit 读取，objectId 属于当时的场景，读取对象前仍需判空。Gate 虽然先创建，圆形扫掠先碰到 Ramp。
3. [宿主](mixed2d.cpp)同时报告物理世界诊断和脚本行号。若解释器提示 host callable threw，先看同一行的 ARP-PHYSICS2D 诊断；不能把失败改写为 none。频繁复用同一查询容器时对照[射线与形状扫掠](#mixed2d-射线与形状扫掠)的 PhysicsQueryBuffer。

**改探针。** 将工程 logic.arp 的 `probe.radius = 0.375` 改为 0.125，低于间隙，不改变过滤规则。重新发布后 compare 应输出 `overlap=none ray=Gate sweep=Gate`。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/Small"
& "$game/Small/MyGame.exe" --polygon compare
```

## mixed2d 关节与刚体姿态

setup_joint 在初始化后读取 editorAuthoringProperties()，用 bodyA、bodyB 分别核对 Anchor 和 Carriage 的场景对象 ID。ARP-MIXED2D-JOINT-ENDPOINTS 时检查传给 initialize_joint 的对象和顺序，不要拿物理句柄比较。

从 Copperlight 的 physics_area.arp 和 combat.arp 迁移到自己的项目：同一个刚体沿 X 正向移动，分别观察无约束、保持距离、原地旋转和沿轨道滑动。Windows 安装版 arp-native-sdk 目录内运行，$ArpRoot 是安装根，$game 是新工程绝对路径。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d
foreach ($mode in 'free','distance','hinge','slider') {
    & "$game/release/MyGame.exe" --joint $mode --render
    if ($LASTEXITCODE) { throw $mode }
}
& "$game/release/MyGame.exe" --joint hinge --show
& "$game/release/MyGame.exe" --joint invalid
```

--render 通过 Vulkan 隐藏窗口绘制终态，--show 显示同一张终态快照直到关窗。暗色方块标记固定端，亮色方块标记动态端，二者使用同一张精灵，动态端上下翻转。**方块是位置标记，不是碰撞轮廓。** 省略窗口参数时只验证模拟和状态同步。

| 模式 | 模拟一秒后的读数 | 规则 |
|---|---|---|
| free | x=2，vx=1，joints=0 | 从 x=1 以每秒 1 单位移动。 |
| distance | x=1，vx=0 | 两个局部锚点均为原点，约束长度为 1。 |
| hinge | x=1，angle 约 1 弧度 | 在固定端局部 (1,0) 设置旋转轴心，马达速度为每秒 1 弧度。 |
| slider | x=1.5，vx=0 | 沿单位轴 (1,0) 滑动，允许的相对位移为 [0,0.5]。 |
| invalid | 退出 1，ARP-PHYSICS2D-JOINT-AXIS | 故意传零轴，脚本报 ARP-MIXED2D-JOINT-INIT。修复为明确的单位方向，不能只忽略 false。 |

slider 默认末行是 `ARP-MIXED2D-JOINT mode=slider joints=1 x=1.5 y=0 angle=0 vx=0`。

1. [脚本](mixed2d.arp)中的 setup_joint 先建两个刚体，再用 set_pose 将动态刚体从初始 x=2 移到 x=1。锚点是各自刚体的局部坐标。传给 initialize_joint 的是两个已经初始化的刚体组件，不是对象 ID。
2. [宿主](mixed2d.cpp)将刚体与关节工厂绑定到同一个物理世界。jointTrial 用 60 次固定步模拟一秒。每步 beforeStep、world.step、afterStep、synchronize，最后一次同步用 1 读取当前状态。read_joint 返回 body_state 快照，并用 position_into 写入已有 Vec2 做对照。
3. mark_joint 使用 Resource 加载的精灵 ID，set_tint 标记固定端，set_flip 标记动态端。SceneSpriteExtractor 读取同步后的场景变换，经 RenderGraph 绘制。改变精灵翻转不会改变物理轴。

**改滑轨长度。** 把工程 logic.arp 中 `desc.upperLimit = 0.5` 改为 0.25，重新编译。终点应为 x=1.25。其他关节不读这个分支。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/Short"
& "$game/Short/MyGame.exe" --joint slider --render
```

捕获默认版本用 `renderdoccmd capture -w "$game/release/MyGame.exe" --joint slider --capture "$game/rail"`。按 [RenderGraph 捕获步骤](#tilemap-的-rendergraph-绘制)用 analyze_sprite.py 的 project 模式回放 rail_capture.rdc，检查同一图集两个实例，以及 640×360 输出中固定端与动态端的中心横坐标 230、365。此像素断言只适用于默认图集和倍率。

## mixed2d 计时器与补间

setup_clock 先读取 TimerComponent 和两个 TweenComponent 的 editorAuthoringProperties() 快照。--clock auto-timer 和 --clock auto-tween 由宿主设置 startOnEnable，和项目脚本手动启动冲突，分别报 ARP-CLOCK-AUTO-TIMER 和 ARP-CLOCK-AUTO-TWEEN。改用 --clock run 让脚本负责启动。快照不是计时器剩余时间，补间进度要从 value() 和 completed() 读取。

游戏暂停时，冷却倒计时要停，菜单淡入仍要完成。这个例子用同一个 GameClock 和两个 TweenComponent 分别观察游戏时间与未缩放时间。只输出数值，不要求开窗口。Windows 安装版 arp-native-sdk 目录内执行，$ArpRoot 是安装根，$game 是新工程绝对路径。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d
foreach ($mode in 'run','once','pause','slow','interrupt') {
    & "$game/release/MyGame.exe" --clock $mode
    if ($LASTEXITCODE) { throw $mode }
}
& "$game/release/MyGame.exe" --clock invalid
```

每次输入 4 帧，每帧 0.25 秒，游戏固定步 0.125 秒，每帧最多补 4 步。大步长只用于演示。ticks 是累计执行步数，pulses 是脚本收到的事件数。game 和 ui 是两个 0 到 100 的线性补间，输出时截取整数，ui 在所有成功路径都是 25、50、75、100。

| 模式 | 四帧 ticks | 四帧 pulses | 观察点 |
|---|---|---|---|
| run | 2,4,6,8 | 1,2,3,4 | 两个补间都完成，done=both。 |
| once | 2,4,6,8 | 1,1,1,1 | 关闭重复后只派发一次。 |
| pause | 2,2,2,4 | 1,1,1,2 | 中间两帧暂停，游戏值停在 25，UI 仍前进。 |
| slow | 1,2,3,4 | 0,1,1,2 | 半速从未暂停。末帧与 pause 相同，前面三帧不同。 |
| interrupt | 1,1,1,4 | 1,1,1,4 | 周期为 0.125 秒，第一步事件就暂停。剩下的一步保留为 debt=0.125，最后一帧恢复，补回后 debt=0。 |
| invalid | 无 | 无 | 零周期被拒绝，退出 1，报 ARP-MIXED2D-TIMER 和 logic.arp 行号。恢复正周期和非空事件名。 |

pause 模式末行应为 `ARP-MIXED2D-CLOCK frame=3 running ticks=4 pulses=2 game=50 ui=100 done=ui debt=0`。

**迁移到自己的项目：**

1. [宿主](mixed2d.cpp)注册 TimerComponent、TweenComponent 的场景工厂，给计时器和场景事件队列各设容量，安装脚本模块。GameClock 由宿主持有，通过 native_reference 借给脚本，不要在脚本里另建时钟。
2. [脚本](mixed2d.arp)在 setup_clock 给同一个对象挂 Countdown 和 TimerComponent。start_timer 的事件名与 on_event 中的 pulse 一致。游戏补间最后一个参数传 false，菜单补间传 true。用 value 读取当前值，completed 判断完成。
3. 每帧处理暂停输入，再 advance。每步 fixedUpdate 后 dispatchEvents；回调可能立刻暂停，这时用 returnUnexecutedSteps 退回剩余步数。循环结束后调用一次 update，第一个时间参数是实际执行的游戏增量，最后一个是未缩放真实增量。只在固定步中更新菜单会导致暂停时菜单也停。

**换周期。** 将工程 logic.arp 中 `var interval: float = 0.25` 改成 0.5，再编译发布。run 的 pulses 应变为 0,1,1,2，两个补间依旧完成。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/Slower"
& "$game/Slower/MyGame.exe" --clock run
```

## mixed2d 脚本计分牌与中文字体

从 Copperlight 的 waves_hud.arp 可以看到文字组件如何跟随对象。这里用一个计分牌演示：脚本创建场景对象，分数变化时更新文本和颜色。使用已有的位图字体，**不要手写字形图集或用系统字体替代缺字**。这是世界空间文字，固定在屏幕上的控件见[中文暂停菜单](#中文暂停菜单)。

在 Windows 安装版 arp-native-sdk 目录运行。$ArpRoot 是安装根，$game 是尚不存在的工程绝对路径。默认字体已制作，不需要额外的 Python 字体库。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d
& "$game/release/MyGame.exe" --label 0 --render
& "$game/release/MyGame.exe" --label 17 --render
& "$game/release/MyGame.exe" --label 17 --show
& "$game/release/MyGame.exe" --label missing
```

| 命令 | 预期结果 |
|---|---|
| --label 0 --render | 隐藏窗口绘制白色 SCORE 0，glyphs=7 layer=3 tint=1,1,1。 |
| --label 17 --render | 末行 ARP-MIXED2D-LABEL score=17 glyphs=8 layer=3 tint=1,0.75,0.25。空格也占一个实例。 |
| --label 17 --show | 观察更新后的金色文字，关窗退出。省略窗口选项时只运行脚本和提取。 |
| --label missing | 故意追加未在 score_characters 声明的感叹号，退出 1，ARP-MIXED2D-TEXT 指向 logic.arp。给 score_characters 追加 ! 后重新编译；字体工件本身也必须有该字符。 |

1. **从脚本开始。** 在工程 logic.arp 找到 [create_score 和 update_score](mixed2d.arp)。首次挂载 SpriteTextComponent 并设置 layer，后续在同一个组件上 set_text 和 set_tint。把 tint.y 从 0.75 改为 0.5，重编后检查末行。实际项目只在分数变化时调用 update_score；初始值和更新值都需要字形。
2. **绑定字体。** [宿主](mixed2d.cpp)安装脚本模块、注册组件工厂。构造标签前，安装模板 sprite_assets.h 中的 SceneFont 通过 Resource 加载与 UI 同格式的图集和 UiBitmapFontResource，按脚本导出的字符绑定精灵并生成 SpriteFontResource。用引擎的 appendSpriteGlyph 读取度量，不能用图片宽度猜字间距。改字后重新按布局宽度居中。SceneSpriteExtractor 提取后经 Scene2DRenderPipeline 的 RenderGraph 绘制。
3. **改成中文。** 将 logic.arp 的 score_prefix 返回值从 `"SCORE "` 改为 `"得分 "`，保留末尾空格，文件用 UTF-8。先用旧字体发布。最后一行应退出 1，报告 ARP-SIGN-GLYPH-MISSING U+5F97。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/Missing"
& "$game/Missing/MyGame.exe" --font-characters
& "$game/Missing/MyGame.exe" --label 17
```

4. **按项目字集制作一次。** 指定有授权、含中文和数字的单字体 TTF/OTF 文件 $Font。只把自己构建的可信宿主交给 --text-exe；工具会运行它的 --font-characters。该入口不加载旧字体，也不打开窗口。输出 `得分 0123456789`，包括所有动态数字而不只当前分数。沿用原有资源 ID，成套替换三个文件后重新发布。更换字体还需按实际授权更新分发声明。

```powershell
python -m pip install Pillow PyYAML fontTools
$receipt = python scripts/rasterize_ui_bitmap_font.py --source "$Font" --output "$game/Cooked" --token ui.menu --size 24 --atlas-id 36236de0-5cd5-42b1-a6e1-9f25554dbcc5 --font-id 5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee --text-exe "$game/Missing/MyGame.exe" | ConvertFrom-Json
if ($LASTEXITCODE -or $receipt.glyphs -ne 13) { throw '字体制作失败' }
Copy-Item -LiteralPath "$game/Cooked/font.yaml","$game/Cooked/font.atlas.yaml","$game/Cooked/font.png" -Destination "$game" -ErrorAction Stop
cmake --install "$game/build" --prefix "$game/Chinese"
& "$game/Chinese/MyGame.exe" --label 17 --render
```

预期 glyphs=5，文字为“得分 17”。RenderDoc 验证用 `renderdoccmd capture -w "$game/Chinese/MyGame.exe" --label 17 --capture "$game/score"`，按 [RenderGraph 捕获步骤](#tilemap-的-rendergraph-绘制)用 analyze_sprite.py 的 project 模式分析 score_capture.rdc。核对一批 5 个实例，回放图中两个汉字与数字清晰可辨。这里使用单页、最多 95 个不同码点，标签容量 128 个 UTF-8 字节，未涵盖复杂排版。

## mixed2d 脚本音效与停止

从 Copperlight 的 flow.arp 看到 play_resource 时，可以单独验证这几个问题：哪个组件发声？销毁对象是否会停止循环？切换场景时，什么时候可以卸载？在 Windows 安装版 arp-native-sdk 目录执行，$ArpRoot 是安装根，$game 是新工程的绝对路径。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d
& "$game/release/MyGame.exe" --sound stop
& "$game/release/MyGame.exe" --sound destroy
& "$game/release/MyGame.exe" --sound unload
& "$game/release/MyGame.exe" --sound missing
```

前三次使用真实的离线混音器，不打开扬声器。默认音效第一条输出 `ARP-MIXED2D-SOUND mode=stop peak=0.125 active=0 unloaded=1`。最后一条预期退出 1。

| 路径 | 脚本和宿主分别做什么 |
|---|---|
| stop | [脚本](mixed2d.arp)的 start_sound 给 Beacon 添加 AudioResourceSourceComponent，设置 Sfx 总线并循环播放。end_sound 调用 stop_playback，保留对象。 |
| destroy | 调用 destroy_self，由组件生命周期停止播放。宿主只保留 VoiceId，不再用原来的对象指针。 |
| unload | [宿主](mixed2d.cpp)主动卸载正在播放的资源。AudioPlaybackRegistry 请求停止，首次卸载必须被推迟。混音器处理命令后，确认完成、静音，再次卸载成功。 |
| missing | 宿主传入未注册的 UUID，脚本在 logic.arp 报 ARP-MIXED2D-PLAY。改回加载时的 ID；若报 ARP-MIXED2D-CUE，先检查发布目录 assets/cue.arpaudio 和加载诊断。 |

**改一行。** 在工程 logic.arp 把 `source.set_bus_volume(bus, 0.5)` 改为 `source.set_bus_volume(bus, 0.25)`。重新编译嵌入脚本，默认音效峰值应为 0.0625。总线会影响同组其他声音，只调整单个声音时改 play_resource 的第二个参数。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/quieter"
& "$game/quieter/MyGame.exe" --sound stop
```

**换素材。** 使用自己的 WAV，或用第一条命令生成一个新文件。创建工程时导入，运行时只由 Resource 加载打包后的 AudioClipResource，峰值取决于录音。不要把 WAV 路径传给脚本。

```powershell
python scripts/author_music.py "$Workspace/Beacon.wav" --cue
python scripts/project.py "$ArpRoot" "$Workspace/Beacon" --profile mixed2d --cue-wav "$Workspace/Beacon.wav"
& "$Workspace/Beacon/release/MyGame.exe" --sound destroy
```

**移到自己的项目。** 先按[资源生命周期](../../references/api.md#resource-生命周期)注册播放服务与组件工厂。用自己的游戏事件调用 start_sound 和 end_sound。此例的循环用于验证停止；普通提示音将 play_resource 的最后一个参数设为 false，并使用不含循环点的音效包。要从设备听到声音，使用同一 WAV 运行下方 [audio 工程](#用自己的-wav)，不要在设备回调期间再手动混音。

## mixed2d 脚本物理查询

在 Windows 安装版 arp-native-sdk 目录执行。将 `$ArpRoot` 设为安装根目录，`$Workspace` 设为可写目录，使用匹配 SDK 的 MinGW、Ninja、CMake。这个项目不需要 Editor、Player、另一个 Skill 或引擎源码。

```powershell
$game = "$Workspace/Physics script"
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d
& "$game/release/MyGame.exe" 0
& "$game/release/MyGame.exe" 0.5
& "$game/release/MyGame.exe" 2
& "$game/release/MyGame.exe" nan
```

1. 看 [mixed2d.cpp](mixed2d.cpp)。宿主在原点创建半径 0.5 的静态圆。ScriptWorldBindings::install2D 把这个物理世界借给脚本，加载 arp_scene 和 arp_scene2d。ScriptComponentModule::load 使用相同的模块列表，bind 后通过 module.session() 调用 count_targets。只在世界所属线程操作；先销毁模块，再销毁注册作用域，最后才可释放场景、注册表和物理世界。安装失败要丢弃整组对象。
2. 看项目的 logic.arp（模板 [mixed2d.arp](mixed2d.arp)）。脚本接收 x，用半径 0.25 的圆在 (x,0) 调用 physics_world.overlap_into，返回 PhysicsQueryBuffer.count()。这是物理引擎的结果，不在脚本里计算距离。前三次预期依次是 `hits=1`、`hits=1`、`hits=0`。最后一次应退出 2，报 ARP-MIXED2D-POSITION，改用 [-10,10] 内有限数。
3. 只在项目 logic.arp 中把 `filter.mask = 2` 改成 `filter.mask = 4`。目标的 category 是 2、mask 是 1；查询的 category 是 1，修改后 mask 不再包含目标类别。重新构建到新目录，原发布包不变：

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/filtered"
& "$game/filtered/MyGame.exe" 0
& "$game/release/MyGame.exe" 0
```

现在应分别得到 `hits=0` 和 `hits=1`。脚本作为项目代码在构建时嵌入，发布只需移动整个发布目录，不从工作目录读取脚本。

| 诊断 | 检查 |
|---|---|
| ARP-MIXED2D-WORLD / ARP-MIXED2D-BINDINGS | 核对碰撞形状、世界配额和 install2D。普通 mixed 只安装 arp_scene，不能导入此脚本。 |
| ARP-MIXED2D-BUILD | 核对 logic.arp 的拼写、导入与入口；按行列修正，重新构建并安装。 |
| ARP-MIXED2D-QUERY | 宿主通过 ScriptSession 传入的 ArpScript float 对应 C++ double。把查询分支的 double x 改成 float x 可复现参数类型错误，恢复 double。 |
| ARP-MIXED2D-RESULT | 入口必须返回非负 int，检查 count_targets 的返回类型和所有分支。 |

上述位置参数模式仅做静态查询，不注册组件工厂也不步进模拟。重建世界时，一并重建脚本域，不沿用上一个世界的引用。

## mixed2d 刚体与接触事件

使用上节的 Windows mixed2d 项目，或从安装版 arp-native-sdk 目录执行第一条创建新项目。这里 `$game` 是新工程绝对路径，`$ArpRoot` 是开发包根目录。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d
& "$game/release/MyGame.exe" --contact 4
& "$game/release/MyGame.exe" --contact 2
& "$game/release/MyGame.exe" --contact -2
& "$game/release/MyGame.exe" --contact 11
```

| 初速度 | 预期 | 检查点 |
|---|---|---|
| 4 | 1 到 30 步内接触，points=7 | 从 x=-2 向原点移动，接触时场景坐标在 -1 与 0 之间 |
| 2 | 31 到 60 步内接触，points=3 | 同一组碰撞形状，速度较慢 |
| -2 | contactTick=0 points=0 x=-4 | 反向走完 60 步，不调用计分入口 |
| 11 | 退出 2，ARP-MIXED2D-SPEED | 演示参数只接受 [-10,10] 的有限数，改成 4 |

1. [宿主](mixed2d.cpp) 在 --contact 分支把 RigidBody2DComponent 注册到 SceneComponentFactory，再调用 Scene::setComponentFactory。组件与 ScriptWorldBindings::install2D 必须使用同一个 PhysicsWorld2D。后者安装脚本服务，不会替你注册组件工厂。
2. [脚本](mixed2d.arp) 的 setup_contact 先给 Target 和 Mover 设置位置，再挂组件、调用 initialize_body 和 add_collider。世界没有重力，两个圆半径分别为 0.5 和 0.25。初始位置来自场景，改变 BodyDesc.velocity 改变的是运动，不是出生点。
3. 宿主 simulate 每步按 beforeStep → world.step → afterStep → synchronize(level, 1) 的顺序更新动态刚体。每步 1/60 秒，最多 60 步。SceneContactBatch::collect 解析本步事件的碰撞体归属。这个模式只取 Mover 指向 Target 的第一次 on_collision_enter，再调用脚本 contact_points(tick)。不跨步保留事件引用，也不在脚本可能销毁对象后继续使用其指针。
4. 修改项目 logic.arp：将 contact_points 的 `return 7` 改为 `return 11`。执行下面的命令。两版 contactTick 和 x 应一致，新包 points=11，旧包 points=7。这里改的是碰撞响应规则，物理模拟仍由引擎执行。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/changed"
& "$game/changed/MyGame.exe" --contact 4
& "$game/release/MyGame.exe" --contact 4
```

ARP-MIXED2D-FACTORY / SETUP：检查组件注册名、世界生命周期、刚体初始化与碰撞体半径。ARP-MIXED2D-BODIES：保留 Mover、Target 两个名称和各自的刚体。STEP：先检查世界诊断，再核对碰撞体与场景对象是否来自同一世界。SCORE：检查 contact_points 是否接收并返回 int。此分支只处理首次接触，不派发组件回调。

## mixed2d 碰撞与触发回调

要让物体撞墙后折返，或穿过区域时收到进入、离开通知，用同一项目的 --hooks 模式。从安装版 arp-native-sdk 目录创建新项目，已有 mixed2d 项目则跳过第一条。$ArpRoot 是开发包根目录，$game 是新工程绝对路径。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d
& "$game/release/MyGame.exe" --hooks collision
& "$game/release/MyGame.exe" --hooks trigger
& "$game/release/MyGame.exe" --hooks unknown
```

| Target 的形状 | 两个 Listener 实例各自的记录 | 60 步后 Mover 的位置 |
|---|---|---|
| 普通碰撞体 | `mover=collision+collision- target=collision+collision-` | x < -2。脚本在 on_collision_enter 里把 Mover 的速度改成 -4，分离后引擎派发 on_collision_exit。 |
| sensor 为 true | `mover=trigger+trigger- target=trigger+trigger-` | x 约为 2。没有阻挡，没有反向，依次收到 on_trigger_enter 和 on_trigger_exit。 |

最后一条应退出 2，报 ARP-MIXED2D-MODE。参数只能是 collision 或 trigger。

1. 在 [项目脚本](mixed2d.arp) 中从 setup_contact 跟到 listen。两个对象各挂一个 Listener，record 用 other 的对象编号核对对方。这里编号很小，只在当前场景内比较，不要将脚本 int 用作通用持久化 ID。
2. [宿主](mixed2d.cpp) 先 fixedUpdate 启动组件，步进并同步刚体，再用 SceneContactBatch 收集本步事件，交给 Scene::dispatchPhysicsEvents。只给已启动且启用的组件派发。没有手动调用钩子，也没有根据坐标猜测碰撞。
3. 改项目 logic.arp 中的 `reverse.x = -4.0` 为 `reverse.x = -1.0`，重新发布。两条进入/离开记录应不变，碰撞后的终点变为 -2 < x < -1。触发区仍会穿过。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/changed"
& "$game/changed/MyGame.exe" --hooks collision
& "$game/changed/MyGame.exe" --hooks trigger
```

排障练习：把宿主 SceneUpdateOptions 里的组件上限从 `1 + 2 * 4` 改成 8，重新构建、安装并运行 collision。第一步应报 ARP-MIXED2D-FIXED 和 ARP-SCENE-COMPONENT-BUDGET。每个对象包括 Transform、刚体、碰撞体、Listener，另有场景根 Transform。恢复上限后再试。对方身份不符查 ARP-MIXED2D-PEER；物理事件无法转换查[事件诊断](../../references/api.md#2d-接触派发)。

## mixed2d 射线与形状扫掠

检查一条线是否被挡住，用射线。检查一个有宽度的角色能否沿这条线通过，用形状扫掠。两者都能从命中记录找到场景对象，无需推进物理模拟。

从安装版 arp-native-sdk 目录执行。$ArpRoot 是开发包根目录，$game 是新工程绝对路径。已用当前模板创建 mixed2d 项目时跳过第一条。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile mixed2d
& "$game/release/MyGame.exe" --cast ray
& "$game/release/MyGame.exe" --cast sweep
& "$game/release/MyGame.exe" --cast pick 0
& "$game/release/MyGame.exe" --cast pick 1
& "$game/release/MyGame.exe" --cast miss
& "$game/release/MyGame.exe" --cast stale
& "$game/release/MyGame.exe" --cast pick 2
```

在 [logic.arp 模板](mixed2d.arp) 中找 scan_path。脚本先创建 Far（中心 4,0，半径 0.75），再创建 Near（中心 2,0，半径 0.25）。默认起点是 (0,0.6)，travel 是位移 (6,0)，不是终点。两次查询用相同的过滤条件。

| 参数 | 输出或诊断 | 说明 |
|---|---|---|
| --cast ray | ARP-MIXED2D-CAST targets=Far | raycast_into 的线段从 Near 上方经过。 |
| --cast sweep | ARP-MIXED2D-CAST targets=Near,Far | shape_cast_into 的圆半径为 0.5。按命中行程排序，不按创建顺序。 |
| --cast pick 0 / 1 | targets=Near / targets=Far | 从同一次扫掠的结果中选第一个或第二个。 |
| --cast miss | targets=none | 射线高度改为 2，查询成功但没有命中。 |
| --cast stale | targets=missing,Far | 扫掠后删除 Near 再创建同名对象，旧编号不指向新对象。 |
| --cast pick 2 | ARP-MIXED2D-INDEX，退出 1 | 两个命中时只允许 0 和 1。改用 pick 0。 |

先写 `var count: int = hits.count()`，再用 `range(count)` 遍历。对调用者传入的序号先检查 `0 <= index` 且 `index < count`，再调用 `hits.hit(index)`。脚本主动报告越界；不要依赖宿主异常的原文。将 `hit.objectId` 直接交给 `main_scene.find_object`，保留原始编号宽度。检查结果非 nil 后再读 object_name。

**改一次角色尺寸。** 只把项目 logic.arp 的 scan_path 中 `probe.radius = 0.5` 改为 `probe.radius = 0.1`。重新构建并安装到另一个目录：

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/changed"
& "$game/changed/MyGame.exe" --cast sweep
& "$game/changed/MyGame.exe" --cast pick 1
```

改版只命中 Far，原版可用的序号 1 现在报 ARP-MIXED2D-INDEX。每次查询重新读 count，不复用上一次的命中序号。

## 脚本组件的挂载与更新

从 Windows 安装版 arp-native-sdk 目录执行。设置 `$ArpRoot` 为安装根目录，`$Workspace` 为可写目录，使用配套 MinGW、CMake 与 Ninja。只需本 Skill 和 SDK，不依赖 Editor 或 Player。

```powershell
$game = "$Workspace/Actor component"
python scripts/project.py "$ArpRoot" "$game" --profile component
& "$game/release/MyGame.exe"
```

预期退出 0，输出来自场景位置、实际脚本实例数和脚本记录的回调顺序：

```text
ARP-GAME-READY component positions=1,1,2 live=0
create enable start fixed update late disable enable fixed update late disable destroy
```

1. [宿主](component.cpp) 先用 ScriptWorldBindings::installWithCore 安装 arp_scene 和 arp_core，再用 ScriptComponentModule::load 编译逻辑模块，提供项目固定的模块资源 UUID、Schema 版本、两个模块依赖、执行预算和实例上限。bind 将本模块的脚本组件类型注册进该场景。默认路径允许一个实例；事件路径同时挂载两个实例，显式把上限设为 2。
2. [脚本](component.arp) 在生成工程中叫 logic.arp。Drift 继承 SDK 注入的 ScriptComponent，不要自己重写基类。宿主创建 Actor，调用 add_component("Drift")，检查返回值和 liveInstances。不要手动调用生命周期钩子。
3. 每帧先 fixedUpdate，再 update。此教学用 0.25 秒离散步便于核对位移，不是生产帧率建议。首次启用后 on_start 运行一次，on_fixed_update 在对象局部坐标写入累计距离，随后是普通和延迟更新。第二帧停用，只执行 disable；第三帧恢复时 distance 仍在，start 不重复。
4. 销毁激活的对象时先 disable 再 destroy，liveInstances 为 0。示例只从仍存活的模块调用 history 读取记录，不再访问已销毁的对象或组件。trace 仅用于本次三帧教学，不要在持续运行的游戏中无限累积日志。

**改变速度。** 在项目 logic.arp 中把 `4.0 * dt` 改为 `8.0 * dt`。脚本是嵌入的项目代码，重建后再发布：

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/faster"
& "$game/faster/MyGame.exe"
& "$game/release/MyGame.exe"
```

新包位置为 2,2,4；旧包仍是 1,1,2。两版回调顺序相同。可单独移动整个发布目录启动。

**失败与修复。** 把 on_fixed_update 的 dt 类型改为 int，重新构建并安装到新目录。启动必须退出 1，报告 ARP-COMPONENT-MODULE 和 ARP-SCRIPT-COMPONENT-HOOK-SIGNATURE。恢复 float 后再发布。ARP-COMPONENT-ATTACH 检查名称、绑定场景与实例上限；ARP-COMPONENT-FIXED 或 ARP-COMPONENT-UPDATE 先看对应阶段的场景诊断。这里验证运行时挂载，不包含 Editor 保存恢复、动态脚本热更新或 AOT。

## 脚本组件之间的事件

复用上节的 component 工程。单独运行时，从 Windows 安装版 arp-native-sdk 目录执行第一条创建新工程，`$ArpRoot` 为开发包根目录，`$game` 为新工程绝对路径。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile component
& "$game/release/MyGame.exe" --events 5
& "$game/release/MyGame.exe" --events 19
& "$game/release/MyGame.exe" --events 0
```

第一条事件命令返回 `ARP-COMPONENT-EVENTS first=0 second=5 sender=0 replacement=0 live=0`。换成 19 只改变 second。按下面的时序在自己的场景里复用：

1. [component.cpp](component.cpp) 的 messages 设置 Scene::configureEventCapacity(1)，两个对象各挂一个 Mailbox。先调用 update，使激活的组件进入已启动状态。队列容量限制的是单批等待派发的事件数，不是组件实例数。
2. C++ 调用 queueEvent，目标是 Sender 的对象 ID，消息为 forward，载荷为整数。第一次 dispatchEvents 触发 [Mailbox.on_event](component.arp)，脚本用唯一名称找到 Receiver，调用该对象的 send_event 转发 credit。接收方此时还未加分，first=0。队列已满、名称为空或目标已不存在时必须检查入队失败。
3. 第二次 dispatchEvents 才派发转发的消息。程序用 points_for 和 get_component 读回两个不同实例的字段。Receiver 得到 5，Sender 仍为 0。派发成功不等于每个目标都处理了消息；不要把入队成功当作同步返回值。
4. 再次给 Receiver 入队，派发前销毁它，随后创建同名新对象并完成启动。先前的消息绑定旧 ID，派发时跳过，replacement=0。再次使用旧 ID 入队被拒绝。清理后 live=0。跨帧使用对象 ID 重新查找，不要保留失效实例。

**修改和排错。** 传入 0，第二次派发应退出 1 并包含 ARP-MAIL-AMOUNT；改用正整数后重新运行。非数字输入 one 退出 2，报 ARP-COMPONENT-ARGS。把 logic.arp 中的 `self.points += amount` 改为 `self.points += amount + 1`，用上节的重建、发布步骤生成新包，传 5 应得 second=6，旧包仍为 5。此处的收件名称和整数协议是项目约定，不是全局事件总线。

## 换父节点与层级激活

场景中有站台 Dock（x=10）、升降台 Lift（x=30）和挂在站台上的标牌 Sign（局部 x=2）。把标牌换到升降台，停用升降台一帧，恢复后把它移到 x=35。从安装版 arp-native-sdk 目录运行，$ArpRoot 为开发包根目录，$game 为新工程绝对路径。已经创建 component 工程时跳过第一条。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile component
& "$game/release/MyGame.exe" --hierarchy local
& "$game/release/MyGame.exe" --hierarchy world
& "$game/release/MyGame.exe" --hierarchy cycle
```

| 选择 | 四帧世界 x：初始、换父、停用、恢复并移动 | 换父后的局部 x |
|---|---|---|
| local：沿用偏移，例如新挂点上的标牌 | `world=12,32,32,37` | `local=2` |
| world：移交时不跳动，此后跟随新父节点 | `world=12,12,12,17` | `local=-18` |

1. [项目脚本](component.arp) 的 setup_sign 读取 sign.local_transform 字段，修改副本后写回，再调用 set_parent_object。transfer_sign 从 dock.child_at(0) 取子对象，用 main_scene.reparent_objects 换父。两种 API 默认都保留局部变换。要保持世界位置，换父前保存 world_transform()，换父成功后用 set_world_transform 写回，不能只减去父对象坐标。本例仅测平移。
2. move_lift 通过 parent_object() 找到新父节点。父节点停用时，标牌自己的 is_active() 仍为 true，is_active_in_hierarchy() 为 false。[宿主](component.cpp) 每帧调用 Scene::update，两种模式都应得到 `trace=ESUUDEU`：启用、首次启动、两次更新、停用、恢复、一次更新。恢复时不重复启动。
3. cycle 尝试将站台挂到自己的标牌下面。引擎返回 false，脚本报 ARP-HIERARCHY-CYCLE，程序退出 1。换成 local 或 world 即可。ARP-HIERARCHY-COUNT 时检查旧父和新父的子节点数与整数转换；ARP-HIERARCHY-PARENT 时检查对象是否属于同一个场景。详见[场景与工程](../../references/api.md#场景与工程)。

把项目 logic.arp 中 `offset.set_translation(2.0, 0.0, 0.0)` 的 2.0 改为 5.0，独立发布新版本：

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/changed"
& "$game/changed/MyGame.exe" --hierarchy local
& "$game/changed/MyGame.exe" --hierarchy world
```

现在 local 为 `world=15,35,35,40 local=5`，world 为 `world=15,15,15,20 local=-15`，回调记录不变。

## 组件停用与重新挂载

对象保持激活时，可以只暂停其中一个组件。要丢弃该组件的运行时状态，则移除后重新挂载。使用安装版 arp-native-sdk 的 component 模板，$ArpRoot 为安装目录，$game 为新工程绝对路径。已经创建该工程时跳过第一条。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile component
& "$game/release/MyGame.exe" --motion replace
& "$game/release/MyGame.exe" --motion behavior
& "$game/release/MyGame.exe" --motion pose-only
& "$game/release/MyGame.exe" --motion transform
```

**正常结果**：`positions=1,1,2,1 live=0`。对照 [motion_frame](component.arp) 和[宿主](component.cpp)：

| 帧 | 更新前的脚本操作 | 固定更新后的 x |
|---|---|---|
| 0 | 在只有 Transform 的对象上 create_component("Drift") | 1 |
| 1 | set_enabled(false)，对象仍激活 | 1，原实例暂停 |
| 2 | set_enabled(true) | 2，沿用之前的 distance |
| 3 | remove_component 后重新创建同类型组件 | 1，新实例从零开始累计 |

恢复时有 enable，没有第二次 start；移除重挂时有 disable、destroy、create、enable、start。宿主比较前后三帧的组件 ID，确认仅重挂时改变。最后销毁对象，实例数归零。

**为什么停用了组件还在移动？** 对照 toggle_motion：behavior 停用宿主传入的 ScriptBehaviorComponent，位置仍是 1,1,2,1；pose-only 只停用 TransformComponent，Drift 的固定更新仍写入位置，所以是 1,2,3,1。要暂停移动，请停用驱动它的行为。component_by_id 在所属对象上用完整 ID 找到基类组件并读回 is_enabled()。重挂时宿主只保留旧 ID，再次按旧 ID 删除必须失败。

**失败与恢复**：transform 模式只对新对象的必需 Transform 尝试删除。引擎返回 false，脚本报告 ARP-MOTION-REQUIRED，程序退出 1。改用 replace 删除附加组件。ARP-MOTION-LAYOUT 表示项目改动了本例约定的组件清单；不要把索引 1 当通用类型标识，参见[组件身份](../../references/api.md#组件身份)。

把 logic.arp 的 `4.0 * dt` 改为 `8.0 * dt`，重建后新包应输出 `positions=2,2,4,2 live=0`，旧包不变：

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/changed"
& "$game/changed/MyGame.exe" --motion replace
& "$game/release/MyGame.exe" --motion replace
```

## 旋转平台上的局部与世界姿态

**平台沿轨道移动时挂点在哪里？** 从安装版 arp-native-sdk 运行。$ArpRoot 指向安装根，$game 是尚不存在的目录。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile component
& "$game/release/MyGame.exe" --pose ride-local
& "$game/release/MyGame.exe" --pose ride
& "$game/release/MyGame.exe" --pose empty
& "$game/release/MyGame.exe" --pose outside
```

前两条游戏命令的 point 分别是 [0,0,2] 与约 [11.414214,3.414214,0]。后两条应退出 1，分别报 ARP-RAIL-EMPTY 和 ARP-RAIL-OUTSIDE。修复时检查轨道长度，以及输入点在轨道上的投影是否落在有效行程内。

读项目 logic.arp 中的 slide_platform。脚本用 arp_core 的 scalar_cos 和 scalar_sin 将弧度方向转成轨道向量。用 vec3_length 拒绝零长度后，vec3_normalize 与 vec3_dot 求输入点在轨道上的距离。长度 4，距离 2，进度 0.5。vec3_lerp 插值位移，quat_slerp 插值旋转增量，quat_mul 把增量左乘到初始朝向。将 component.cpp 的 cursor 的 Z 从 1 改为 3，重新构建发布，结果不应改变，因为此偏移垂直于轨道。

rail_point 选用单位矩阵保留局部坐标，或用平移乘旋转把点转到世界空间。宿主拿场景实际变换核对脚本结果。把 mat4_multiply(move, spin) 的参数调换再发布，ride 应报 ARP-RAIL-SPACE。这里使用单位缩放，不涉及 Shader 或 GPU。component 导入 arp_core；mixed2d 另用 arp_scene2d 的绑定，不能按同名函数假设宿主已注册。

在安装版 arp-native-sdk 目录下创建 component 项目。已有本版项目时跳过第一行。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile component
& "$game/release/MyGame.exe" --pose local
& "$game/release/MyGame.exe" --pose world
& "$game/release/MyGame.exe" --pose wrong-space
```

看 logic.arp 的 setup_pose。Marker 已经自带 TransformComponent，用 get_component 获取即可。平台在 X=10，保持单位缩放，set_local_yaw_pitch 的两个参数是角度。这里偏航 90 度，平台的局部正 Z 指向世界正 X。

| 要做什么 | 调用方式 | 输出 |
|---|---|---|
| 标记放在平台前方 2 个单位 | local：set_local_translation 只改局部位置。用 composeTransforms(父世界姿态, 局部姿态) 预测世界姿态。 | `ARP-COMPONENT-POSE localZ=2 worldX=12` |
| 标记放在世界 X=16，保持指定的世界朝向 | world：先 deriveLocalTransform(父世界姿态, 目标世界姿态)，再 set_local_transform 写回完整局部姿态。 | `ARP-COMPONENT-POSE localZ=6 worldX=16` |

第三条运行命令故意把世界目标直接当局部值写入。component.cpp 从场景读回位置和旋转，退出 1 并报告 `ARP-POSE-SPACE expectedX=16 actualX=10`。修复时采用 world 分支的逆变换，避免手动减去平台位置而漏掉旋转。这里验证的是设置当时的世界姿态，平台之后移动仍会带动子对象。

**自己改一次**：把 logic.arp 中 `target.set_translation(16.0, 0.0, 0.0)` 的 X 改为 19.0，重新构建和发布。预期 `localZ=9 worldX=19`。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/retargeted"
& "$game/retargeted/MyGame.exe" --pose world
```

## 定位脚本组件运行错误

在安装版 arp-native-sdk 下创建 component 项目。已有本版项目时跳过第一行。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile component
& "$game/release/MyGame.exe" --diagnose invalid
& "$game/release/MyGame.exe" --diagnose valid
```

第一条运行命令把回合时长设为 0。预期退出 1，错误中同时出现 `ARP-ROUND-FAILED hook=on_update`、`ARP-ROUND-DURATION`、RoundLimit.on_update 和 logic.arp 行号。按行号找到抛错条件，再沿 prepare_round 找到输入。第二条改用 30 秒重新启动，预期 `ARP-COMPONENT-ROUND state=ok`。

1. 在 component.cpp 中用 create_component 挂载 RoundLimit，并保存 nativeReflectionObject() 返回的受管引用。给脚本参数 ScriptBehaviorComponent 传这个引用。对象的 get_component("RoundLimit") 则返回脚本实例，适合填写 seconds，不能代替原生接收者。
2. 保留 Scene::update 返回的结果。场景更新失败后先停止推进，组件仍存活时调用 logic.arp 中的 fault_state。先检查 failed()，再取 failure_hook()。从原场景结果读取 traceback；后续调用会改写脚本会话的诊断。
3. 修正输入后重新创建场景或重新启动，不要继续驱动已失败的组件。移除组件后旧引用失效。若要改为 60 秒，把 component.cpp 的 valid 分支从 30 改成 60，重新构建和安装，valid 仍应通过，invalid 仍应拒绝。

## 动作表驱动角色与脚本

在安装版 arp-native-sdk 下执行。已有本版 component 项目可跳过第一行。示例回放三帧输入，只检查场景数据，不打开渲染窗口。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile component
& "$game/release/MyGame.exe" --drive right
& "$game/release/MyGame.exe" --drive left
& "$game/release/MyGame.exe" --drive focus
& "$game/release/MyGame.exe" --drive wrong-map
```

right 首帧按 D、空格并输入鼠标横向增量 2，第二帧没有新事件，第三帧松键。预期 `ARP-COMPONENT-DRIVE player=1,2,2 camera=2,2,2 pin=1`。看 [component.cpp](component.cpp) 的 drivePlayer 和项目 logic.arp 的 DropPin.on_event：

1. 将 A/D 绑定为 walk 轴、空格绑定为 mark 按钮。玩家槽 0 绑定 explore，角色先装 PlayerInputComponent，再装 CharacterControllerComponent。每帧先 beginFrame，再 Scene::update。按住 D 的第二帧仍移动 4 × 0.25 = 1；松键后停止。
2. CameraFollowComponent 在晚更新读取目标局部位置，示例中两个对象都在场景根下。首帧观察偏移是 2 × 0.5 = 1，第二帧鼠标增量清零。这里控制的是跟随对象的变换，不会自动创建可渲染相机或物理碰撞。
3. 启动时先调用 Scene::configureEventCapacity。这里每次派发前最多有一个标记事件；未配置容量会报 ARP-DRIVE-QUEUE。读取 pilot.actionState()，只在 pressed("mark") 时给角色排队，然后 dispatchEvents。脚本把 Pin 的世界变换设为角色当时的位置，随后保持不变。把 pressed 改为 held 会重复投递，pin 变为 2。

left 改用 A，player=-1,-2,-2，pin=-1。focus 在第二帧失焦，player=1,1,1。wrong-map 错把菜单表绑定到玩家槽，应退出 1 并报 INPUT-ACTION-MAP-MISMATCH。修复绑定使之与 PlayerInputComponentDesc 指定的 explore 一致，不要只改动作名称。

练习：把 walkSpeed 从 4.0f 改为 8.0f，再执行以下命令。预期 player=2,4,4 camera=3,4,4 pin=2。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/faster-walk"
& "$game/faster-walk/MyGame.exe" --drive right
```

迁移到窗口游戏时，在创建输入系统时指定实际 window.id()。用 platform::applyWindowInputToInputFrame 的逐帧结果替换 frames 数组；UI 参与时把同一帧的 eventConsumption 交给 beginFrame。保留动作表、组件和脚本派发顺序，步长改用项目时钟。输入系统须比场景活得久，销毁角色前先卸下借用其输入组件的跟随组件。

## 从窗口输入到脚本标记

在 Windows 安装版 arp-native-sdk 目录执行。已有本版 component 项目时跳过创建。验证器启动独立发布的 MyGame.exe，向这个进程的隐藏窗口发送按键和焦点消息；不读取桌面输入，不要求用户按键。只验证控件事件与场景状态，没有绘制界面。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile component
python scripts/verify_window.py --component --exe "$game/release/MyGame.exe"
python scripts/verify_window.py --component --exe "$game/release/MyGame.exe" --wrong-key
```

成功输出 `arp.window-pilot/1`。对照 [component.cpp](component.cpp) 的 drivePlayer、项目 logic.arp 的 DropPin.on_event 和 JSON 的 frames：

| 输入 | API 与结果 |
|---|---|
| resume、repeat、release | Runtime::requestFocus 让恢复按钮先接收空格，激活后 setVisible 隐藏它。原按键的重复与松开仍由 UI 消费；三帧均 consumed=1、mark=0、pin=0。 |
| mark、held | 按 D 和新的空格，角色到 X=1，脚本设置 pin=1。持续按住时角色到 2，标记仍停在 1。 |
| lost、regained、newPress | 失焦清空持续方向，恢复焦点时角色仍在 2。再按空格时 mark=1、pin=2。 |

最后一条命令在游戏阶段误发 K，预期非零退出并报 ARP-INPUT-PROBE-STATE mark。先看 consumed：为 0 且角色已移动时，对照 mark 按钮绑定与实际键；为 1 时检查哪个控件仍持有该按键。去掉 --wrong-key 恢复。按上一节将 walkSpeed 改为 8 并重新发布后，用 `python scripts/verify_window.py --component --exe "$game/faster-walk/MyGame.exe" --step 2` 对照每步的预期位移；--step 不改变游戏。

**移植到游戏。** 只保留窗口事件泵、applyWindowInputToInputFrame、Runtime::dispatchFrame、InputSystem::beginFrame、场景更新和事件派发。窗口 ID 必须一致；把原始 frame 和对应的 eventConsumption 一起提交，不能删掉被消费的事件再拼接。UI 实例跨帧保留，不能在隐藏按钮后跳过后续松键。把隐藏窗口替换成项目窗口，用项目时钟推进；换行同步、JSON 回执和 Python 验证器都不属于游戏运行依赖。

## 按场景配置生成角色

在安装版 arp-native-sdk 目录执行，已有本版 component 项目时跳过第一行。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile component
& "$game/release/MyGame.exe" --world local
& "$game/release/MyGame.exe" --world server
& "$game/release/MyGame.exe" --world no-spawn
```

[component.cpp](component.cpp) 的 runtimeProfile 把 SceneRuntimeProfileComponent 挂在场景根，用 initializeRuntime 写入出生点和运行模式，再用 addCreatureRuntimeInfo 依次登记 Guard 和 Guide。server 只表示本宿主管理整个名单，不创建网络连接。

项目 logic.arp 中的 spawn_from_profile 从 main_scene 取配置，先由 check_level 检查关卡条件，再验证出生点并按索引读名单。本地跳过敌对的 Guard，只生成首个友方 Guide；服务器生成两者。对象没有父节点，脚本更新局部变换后用 set_local_transform 写回，宿主读取实际世界坐标。预期依次为：

```text
ARP-COMPONENT-PROFILE created=1 guard=0 spawn=2,3,-4
ARP-COMPONENT-PROFILE created=2 guard=1 spawn=2,3,-4
```

最后一条应退出 1 并报 ARP-PROFILE-SPAWN。修复宿主的出生点及其可用标记，不能在脚本里补一个原点。换成 missing 检查根组件缺失（ARP-PROFILE-MISSING），no-player 检查名单没有友方（ARP-PROFILE-ROSTER）。练习：将 facts.spawnPoint 改为 {8, 3, -4}，重新构建安装，local 应变为 spawn=8,3,-4，生成数仍为 1。

### 关卡启动检查

在同一个项目中运行 `& "$game/release/MyGame.exe" --world zone`。预期先输出 ARP-PROFILE-ZONE seed=73，再输出本地生成结果。把 component.cpp 的 facts.worldSeed 改为 91，重新构建安装，确认脚本 level_seed 的结果随之变化。示例种子限制在脚本有符号 int 可表示范围内。

将 zone 换成下表模式，每次应退出 1。诊断前缀均为 ARP-PROFILE-。这些是本项目在生成对象前约定的规则，不是引擎全局限制。

| 模式 | 诊断后缀 | 修复 |
|---|---|---|
| physics | PHYSICS | 关卡需要物理服务。选择已实际接入物理的宿主，或移除这项关卡要求。 |
| shadows | SHADOWS | 本宿主不渲染，关闭阴影配置。不要仅修改能力标志。 |
| prototype | PROTOTYPE | 服务器不接纳原型配置，改用正式配置。 |
| baseline | BASELINE | 本项目的精简场景不使用环境区域，移除冲突配置。 |
| direction | DIRECTION | 给环境区域设置非零的主光方向向量。 |
| energy | ENERGY | 检查主光强度和环境光系数，不能为负。 |
| color | COLOR | 检查光色三个通道，不能为负。 |
| paused | PAUSED | 根配置仍在，但本项目不允许用停用的配置生成对象。改用 local 验证恢复。 |

脚本从 SceneRuntimeProfileComponent 读取的是宿主提供的事实，不是 GPU 或物理设备查询。zone 仅在 CPU 上检查环境参数；这个示例没有建立渲染管线或物理世界。

## 相机移动与切镜历史

在安装版 arp-native-sdk 目录执行，已有本版 component 项目时跳过第一行。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile component
& "$game/release/MyGame.exe" --history move
& "$game/release/MyGame.exe" --history pan
& "$game/release/MyGame.exe" --history cut
& "$game/release/MyGame.exe" --history paused
& "$game/release/MyGame.exe" --history resize
& "$game/release/MyGame.exe" --history invalid
```

1. 在 [component.cpp](component.cpp) 的 cameraHistory 中，给 View 挂 CameraTemporalComponent。项目 logic.arp 中的 save_camera 从 View 和 Focus 读取世界坐标，先写投影与位姿，最后标记有效。组件缺失时用 --history missing 复现 ARP-CAMERA-MISSING。
2. 下一步先读旧值，再存新值。read_camera 先检查切镜、有效位和投影，再按 owner_id 找相机。用 `from arp_core import Vec3` 读取 previous_position() 和 previous_target() 的字段；只注册 arp_scene 的宿主不具备这套字段绑定。
3. move 应输出 `ARP-COMPONENT-HISTORY state=moved valid=1 previous=2 current=5`。只移动目标时为 panned，不移动（still）为 still。切镜为 reset，宽高比变化为 projection，二者均为 valid=0，不能继续沿用旧位姿。这里仅验证场景数据，不创建渲染历史纹理。
4. paused 只停用历史组件，脚本读取 is_enabled() 后跳过比较，输出 state=paused valid=1。切镜时仍需显式清除有效位。

invalid 将远裁面设为 0.125，小于近裁面 0.25，应退出 1 并报 ARP-CAMERA-PROJECTION。恢复合法裁剪范围后再保存。练习：在 move 分支将 view.set_local_xy(5, 4) 改为 view.set_local_xy(9, 4)，重新构建安装后应看到 previous=2 current=9。

上面两项练习都只改生成项目的 component.cpp。修改后发布到新目录（保留 release 对照），按改动选对应命令：

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/changed"
& "$game/changed/MyGame.exe" --world local
& "$game/changed/MyGame.exe" --history move
```

## 对象身份与场景根组件

从安装版 arp-native-sdk 目录运行。已有 component 项目可跳过创建步骤。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile component
& "$game/release/MyGame.exe" --identity scene
& "$game/release/MyGame.exe" --identity self
& "$game/release/MyGame.exe" --identity stale
```

前两次应输出 `ARP-COMPONENT-IDENTITY points=7 live=0`。第三次退出 1，并报告 ARP-IDENTITY-STALE。要修复，改用新对象的 ID 重新查找，不要按同名对象猜测旧引用的去向。

1. 在项目 logic.arp 的 replace_token 中，scene 路径直接在根场景 add_component；self 路径用 create_component，再按类型 get_component。Mailbox 的 points 属于这个场景，不属于可被替换的 Token。
2. set_object_name 不改变原对象身份。destroy_object_ref 或 destroy_self 之后，旧 ID 无法再解析，重新创建同名对象也会取得新 ID。只在这个小场景中把返回值转为脚本 int 比较；不要截断任意外部 ID 或用运行时对象 ID 作为存档或资源标识。
3. 把 board.points 从 7 改为 11，重新构建、安装到新目录后重试，预期 points=11。宿主最后释放替代对象和根组件，检查存活脚本实例归零。跨关卡时需另行转移数据。

## 主场景切换与取消

scene_id_value 是实例身份，main_scene_generation 是注册表的切换代次。request_visit 记录原代次，request_return 在提交之后读取两个场景的代次，均应等于原代次加一。示例对这些小数值显式用 as int 后比较。

从安装版 arp-native-sdk 目录执行，$ArpRoot 为开发包根目录，$game 为新工程绝对路径。已有本版 component 工程时跳过第一条。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile component
& "$game/release/MyGame.exe" --scenes roundtrip
& "$game/release/MyGame.exe" --scenes cancel
& "$game/release/MyGame.exe" --scenes missing
```

| 模式 | 预期结果 |
|---|---|
| roundtrip | `generations=1,2,3 origin=2 visit=1 live=0`。初始场景更新两次，临时场景一次。 |
| cancel | `generations=1,1,1 origin=2 visit=0 live=0`。提交前释放候选场景，初始场景一直有效。 |
| missing | 退出 1，ARP-VISIT-FACTORY。宿主清除了场景工厂，create_scene 返回 nil；恢复 bindFactory 或改用 roundtrip 后再试。 |

1. 在 [component.cpp](component.cpp) 看 VisitOwner。宿主拥有一个临时场景，工厂创建时为它绑定当前脚本模块。两个场景各有同名 Actor 和独立 Drift 实例，实例上限为 2。拒绝销毁宿主借出的初始场景时，已有请求必须保留。
2. 在 [component.arp](component.arp) 看 request_visit。request_main_scene 只排队。宿主仍更新原场景，在帧边界调用 commit 后才更新 Visit。不要同时更新两个根，也不要在脚本回调中途提交。
3. request_return 接收宿主显式传入的 Visit 引用。本模块导入的 main_scene 仍指向初始场景，并非每帧重新查找的当前场景。宿主用 active() 选根，脚本用 is_main_scene() 判断。返回后释放 Visit，同时验证场景和对象引用失效。切换本身并不销毁原场景。
4. 将项目 logic.arp 中 Drift 的 `4.0 * dt` 改为 `8.0 * dt`。执行下列命令。新包应为 `generations=1,2,3 origin=4 visit=2 live=0`，旧包保持原结果。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/changed"
& "$game/changed/MyGame.exe" --scenes roundtrip
& "$game/release/MyGame.exe" --scenes roundtrip
```

本例仅切换内存中的 Runtime Scene，不加载关卡文件。项目资源仍需通过 Resource 导入和加载。诊断与销毁规则见[主场景注册表](../../references/api.md#主场景注册表)。

## 从资源文件切换关卡

从安装版 arp-native-sdk 目录运行。$ArpRoot 是开发包根目录，$game 是新工程绝对路径。只需安装包、Python、CMake、Ninja 和匹配的 MinGW。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile levels
& "$game/release/MyGame.exe"
```

应输出 `ARP-LEVELS-READY from=-3 to=6 generation=2 released=2`。此无窗口项目使用原生 SceneAssetResource 读取两份独立的 v2 文档，展示文件资源到 Runtime Scene 的过程。没有 Player、脚本组件、外部依赖或渲染。

1. 对照 [station.yaml](station.yaml) 和 [garden.yaml](garden.yaml)。每份文件都有独立 UUID。对象 id 和 parent 只在自己的文档内使用；parent 为 0 表示场景根。项目要求一个名为 Spawn 且在层级中激活的子对象。
2. 看 [levels.cpp](levels.cpp) 的 prepare。以项目清单中的 UUID、路径和上限调用 ResourceManager::load，找到就绪资源后 restoreRuntimeRoot 到新建的空场景。所有候选校验成功再申请切换。帧边界 commit 后注销并销毁旧场景，再卸载旧资源。参考[文件关卡](../../references/api.md#文件关卡)。
3. 只改项目 garden.yaml 中 translation.fields.x，从 6.0 改成 9.0。将文件发布到新目录，原来的 release 不会改变。

```powershell
cmake --install "$game/build" --prefix "$game/changed"
& "$game/changed/MyGame.exe"
```

新包应显示 `from=-3 to=9`。把 garden.yaml 的 Spawn 改名为 Missing，再安装到另一个目录。程序退出 2，先报 ARP-LEVEL-SPAWN，再输出 `ARP-LEVEL-RETAINED active=Station x=-3 generation=1`，表明原场景仍能更新。恢复名称后重新发布、启动。不要用同一份场景文件覆盖另一关，文档 UUID 不匹配会被拒绝。

## 场景与材质依赖封包

从安装版 arp-native-sdk 目录运行。$ArpRoot 是开发包根目录，$game 为新工程绝对路径。工程包含制作工具 PackLevel 和独立宿主 MyGame，只有宿主、运行库和 Gallery.arpkg 随游戏发布。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile levelpack
& "$game/release/MyGame.exe"
```

预期 `ARP-LEVELPACK-READY entries=2 roughness=0.25`。本例验证 MeshComponent 引用的 MaterialResource 从制作到运行时的绑定，不提供几何体、纹理和渲染。

1. [levelpack.h](levelpack.h) 约定两个资源 UUID、组件持久化、编解码器与预算。制作端和运行端都使用同一套注册。
2. [pack_level.cpp](pack_level.cpp) 在被动场景中创建 Pedestal，设置材质 UUID。场景编码后用 buildSceneAssetPackageEntry 从反射字段生成依赖，实际材质由 MaterialResource::buildPackageEntry 生成。检查 Gallery.arpkg/resources/scene.arpres.yaml：dependencies 应有一条指向材质 UUID 的 scene/resource/MaterialResource。不要手写该表。
3. [levelpack.cpp](levelpack.cpp) 先校验文件清单，再经 InternalAssetPackageReader 加载到 ResourceManager。场景恢复后从 MeshComponent 取得材质 UUID，再用它找到就绪的材质并读回粗糙度。
4. 改项目 pack_level.cpp 中的 `finish.roughnessFactor = 0.25f` 为 `finish.roughnessFactor = 0.75f`，重新编译并发布到新目录。不要直接修改已封包的文件。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/changed"
& "$game/changed/MyGame.exe"
& "$game/release/MyGame.exe"
```

新包读回 0.75，旧包仍是 0.25。对新包做失败练习：临时将 Gallery.arpkg/resources/material.arpres.yaml 改名，运行应退出 1 并报 ARP-PACK-CLOSURE。还原原文件再运行应成功。场景文档即使只多一个换行也要重新封包。见[资源包诊断](../../references/api.md#场景依赖封包)。

## 异步加载与取消

使用上节的场景材质包。从安装版 arp-native-sdk 目录执行，$ArpRoot 是开发包根目录，$game 是新工程绝对路径。已有本版 levelpack 工程时跳过创建。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile levelpack
& "$game/release/MyGame.exe" --async
& "$game/release/MyGame.exe" --cancel-retry
& "$game/release/MyGame.exe" --reject
```

| 操作 | 预期结果 |
|---|---|
| --async | `callbacks=1 committed=1` 且读取数为正。随后恢复场景，从材质读到 roughness=0.25。 |
| --cancel-retry | 第一轮为 `ARP-PACK-CANCELLED callbacks=1 committed=0 records=0`。同一个 ResourceManager 用新令牌重新提交，第二轮成功。 |
| --reject | 故意设置无效读取次数上限，退出 1，显示 ARP-PACK-REJECTED 和 callbacks=0。提交被拒绝时不能等待回调。 |

看 [levelpack.cpp](levelpack.cpp) 的 loadAsync。宿主只读挂载程序所在目录，按挂载句柄和相对包路径提交请求。传入已冻结的编解码器和项目要求的 closure.yaml。异步分支不会在提交前同步读取文件。第一次派发启动读取计划；取消模式在第一次文件完成通知派发前设置令牌。

要测试文件错误，临时改名 Gallery.arpkg/resources/material.arpres.yaml，再启动 --async。应退出 1，报告 `ARP-PACK-ASYNC-FAILED callbacks=1 committed=0 records=0`，且没有 READY。还原文件后重新运行。按上一节修改 pack_level.cpp 中的粗糙度并发布到新目录，运行新包 --async 应读到 0.75。

控制台等待只是为了让命令在回调后退出。游戏中把队列、文件服务、挂载、资源管理器和请求状态交给宿主持有，在主循环每帧调用有上限的 dispatch，完成后才使用资源。不要将 waitUntil 循环搬到帧更新里。详见[异步包请求](../../references/api.md#异步包请求)。

## 更新场景资源包

要让当前关卡继续运行，直到整份新场景及其依赖可用，使用 levelpack 的 --update 模式。安装版 arp-native-sdk 目录下执行，$ArpRoot 是开发包根目录，$game 是新工程绝对路径：

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile levelpack
& "$game/release/MyGame.exe"
```

**只替换材质参数，不重编宿主。** 用项目构建出的工具生成候选包。它复用原场景、资源 UUID 及依赖闭包，保留原发布目录。

```powershell
& "$game/build/PackLevel.exe" "$game/Updated.arpkg" --roughness 0.75
if ($LASTEXITCODE -ne 0) { throw "PackLevel failed" }
& "$game/release/MyGame.exe" --update "$game/Updated.arpkg"
```

成功时先看到 ARP-PACK-PUBLISHED，更新后输出 `ARP-PACK-UPDATED from=0.25 to=0.75 generation=2 released=2`。把 0.75 改成 1.01，制作应报 ARP-PACK-ROUGHNESS；只接受 0 到 1 的有限数。重复使用已存在的包目录报 ARP-PACK-OUTPUT，请改用新目录，不要在制作失败后继续读取旧文件。制作工具留在 build，发布的 MyGame 不依赖它。

**需要两套可独立启动的发布目录时**，把项目 pack_level.cpp 中 `finish.roughnessFactor = 0.25f` 改成 `finish.roughnessFactor = 0.75f`。发布到新的 changed 目录，不覆盖原包。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/changed"
& "$game/release/MyGame.exe" --update "$game/changed/Gallery.arpkg"
& "$game/changed/MyGame.exe" --update "$game/release/Gallery.arpkg"
```

第一条更新应输出 `ARP-PACK-UPDATED from=0.25 to=0.75 generation=2 released=2`。反过来运行则为 `from=0.75 to=0.25`。两个包的场景和材质 UUID 都相同。generation 指本次进程中主场景的切换代次，并非材质的版本号。

1. [levelpack.cpp](levelpack.cpp) 中每个 Gallery 持有自己的 ResourceManager 和运行时场景。updateGallery 先更新原场景，再把指定包读到另一个 Gallery。只有场景能恢复，且唯一激活的 Pedestal 对象引用了指定的就绪材质，宿主才请求换根。
2. 帧边界提交后注销原场景，销毁原运行时对象，先卸载场景资源再卸载材质。检查旧引用已失效，再更新新场景并从组件绑定重新读取材质。
3. 临时改名 changed/Gallery.arpkg/resources/material.arpres.yaml，重跑第一条更新。应看到 `committed=0 records=0`，退出 2。恢复文件后再试。
4. 将 pack_level.cpp 中的 `createObject("Pedestal")` 改为 `createObject("Stand")`，重新编译并安装到另一个新目录。用 release 程序更新到这个包。文件校验成功，候选管理器报告 committed=1，但项目拒绝切换并报告 ARP-PACK-BINDING。恢复约定的对象名再制作包。

两次失败都应有 `ARP-PACK-RETAINED roughness=0.25 generation=1`。原场景实际再更新一次后程序结束。见[更新边界](../../references/api.md#整包更新)。

## mixed 带参调用

从本 Skill 目录创建普通 mixed 项目，不需要 Editor、Player 或其他 Skill：

```powershell
$game = Join-Path $Workspace "Script Contracts"
python scripts/project.py "$ArpRoot" "$game" --profile mixed
$exe = "$game/release/MyGame.exe"
$info = & $exe --describe | ConvertFrom-Json
$info.functions | Where-Object id -eq 'arp-fn:logic/reward'
& $exe --reward 42 2
& $exe --reward 42 0
```

1. arp.mixed-entries/1 来自 ScriptSession::typedIr() 和本次会话的 resolve。sourceSha256 标识实际编入的脚本文本，sceneContract 标识宿主加载的 arp_scene 导出契约。列出的函数不包括模块初始化器；resolved 是入口查找结果，不保证任意调用方式都适用。
2. 项目 mixed.cpp 中的 reward 校验签名后才调用 invoke。默认 `reward(score: int, count: int) -> int` 的两个参数都是非空 int，42 和 2 返回 ARP-GAME-REWARD value=21。把 count 传 0 应报 ARP-GAME-SCRIPT-REWARD，回溯显示 reward 和 logic.arp 的行号。命令行只接收非负 int；非数字报 ARP-GAME-SCRIPT-ARGS。
3. 在 logic.arp 将除法改成加法，执行 `cmake --build "$game/build"` 和 `cmake --install "$game/build" --prefix "$game/release"`。再查 sourceSha256 应变化，42 和 2 现在得到 44。把函数改为只接收一个参数并返回该参数，重建后应报 ARP-GAME-SCRIPT-SIGNATURE。恢复两个 int 参数即可。
4. 定向查询与调用不要求项目存在 create；正常启动仍要求 create。移植时替换函数 ID、参数、返回类型检查及错误处理。入口只属于解析它的那次会话。生成器、闭包和可变参数不能按本例同步调用。其他模板不会自动新增这些命令行参数。

### mixed 场景引用

用默认 mixed 项目运行 `& "$game/release/MyGame.exe" --describe`。sceneContract 和 sceneRegistry 来自注册的 arp_scene；imports 是实际编译的模块依赖；sceneReferences 是带明确绑定 ID 的指令引用，按函数、位置和绑定去重。默认是 Scene.create_object_ref 和 GameObject.set_active。删掉逻辑脚本中的 set_active 行再重新构建和安装，预期只剩前者。即使没有场景引用，宿主也可能安装了场景模块。静态引用不能用来推断分支执行次数。需要反查类型和 SDK 版本时见[玩法 Skill](../../../arp-gameplay/SKILL.md)。

## mixed 同步初始化

默认调用 `logic.arp` 的 `create() -> int`。如项目需初始化，增加无参 `def setup():`，在其中设置模块状态，然后重建安装并运行 `MyGame.exe --setup`。入口查找失败报 `ARP-GAME-SCRIPT-ENTRY`；执行失败报 `ARP-GAME-SCRIPT-SETUP` 并停止，不会继续调用 create。不要对未定义 setup 的默认脚本传此参数。

## 视图图层与方向光

在安装版 arp-native-sdk 目录执行。用空路径创建 lit3d 项目，已有本版工程就跳过第一条。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile lit3d
& "$game/release/MyGame.exe" --light-view world
& "$game/release/MyGame.exe" --light-view map
& "$game/release/MyGame.exe" --light-view stale
```

world 报告 visibleLights=1、intensity=0.75。map 的两项都为 0，模型仍受环境光照亮。用 --show 查看。这里只对方向光做图层过滤，模型仍由 BasicForward 注册；地图分支不切换相机，也不做网格裁剪。

在项目 lit3d.cpp 的 selectLight 中，RenderScene::apply 接收带版本的灯光更新，RenderView::layers 与代理的 layers 相交才会进入 RenderDrawPacket。把代理的 worldLayer 改成 worldLayer | mapLayer，重建并安装到新目录；两种视图都应得到一盏灯。stale 重复发布版本，预期退出 1 并报告 ARP-LIT-REVISION；实际更新应递增 revision。这个练习不与 --shadow 或 --fxaa 混用。

这里用静态场景，只准备一次光照。动态场景在场景所属线程更新；视图或场景变化后重建可见包。GpuDevice 从当前渲染系统借用，材质和 Shader 包使用同一个 kBasicForwardMaterialContract。纹理来自 Resource，首次上传和后续着色读取由 RenderGraph 声明。

## 读取帧采样结果

使用新的工程目录，只在需要查帧时间时运行。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile sprite2d
& "$game/release/MyGame.exe" --instances 1024 --profile 30
```

项目 sprite2d.cpp 的 FrameProfile 分别记录帧间隔、CPU 耗时与已完成的 GPU 时间戳。预期 samples=30；GPU 完成可能滞后，不能把 gpuSamples 当提交数。改成 --profile 1 会触发 ARP-PERF-FRAMES；有效采样数为 30 至 600。这个固定负载不代表其他游戏的性能预算。

## 受光静态网格

在 lit3d.cpp 中，ResourceManager 加载纹理图集，PaintUpload 在首帧通过 RenderGraph 写入材质绑定的纹理。后续帧只声明采样，不能每帧重新上传。要验证两帧，参考[渲染](../../../arp-rendering/SKILL.md)的受光网格示例；--capture-upload 捕获首帧，--capture 捕获第二帧。

阴影在同一 lit3d 项目中验证。创建后运行 `& "$Workspace/Lit Project/release/MyGame.exe" --shadow left`，应得 shadowPasses=1；替换为 off 得 0，invalid 报 ARP-LIT-SHADOW-MODE。--shaders 指定基础 basic_forward 套件；basic_shadow_depth、basic_shadow_lit 和 fxaa 另从 SDK 部署到项目 shaders 目录。切换自制阴影 Shader 时替换对应完整套件后重新安装。材质、D32 预算及回放详见[渲染 Skill](../../../arp-rendering/SKILL.md)。

同一命令追加 `--fxaa --fxaa-threshold 0.25` 可在阴影之后过滤边缘，应得 pass=Fxaa、frames=3、shadowPasses=1、threshold=0.25。负阈值报 ARP-LIT-FXAA-THRESHOLD。仅需受光和抗锯齿时省略 --shadow left。

```powershell
python scripts/project.py "$ArpRoot" "$Workspace/Lit Project" --profile lit3d
& "$Workspace/Lit Project/release/MyGame.exe" --red 0.5
& "$Workspace/Lit Project/release/MyGame.exe" --intensity 1
```

第一条运行应得到 BasicForwardLambert、frames=3、sections=1、red=0.5；第二条因环境光加直射光越界报 BASIC-FORWARD-LDR-IRRADIANCE-RANGE，改用 --intensity 0.5。编辑 lit3d.cpp 可调整透视相机、网格和逐帧方向光。可传 --shaders 指向同版 basic_forward 的六件套。捕获和材质契约见[渲染 Skill](../../../arp-rendering/SKILL.md)。

## 五贴图静态场景

输入为 GLB 2.0 三角网格，有法线、切线、UV0，材质为 OPAQUE 或 MASK，绑定内嵌底色、法线、金属粗糙度、遮蔽和自发光图片。不支持显式 sampler、顶点颜色或外部图片。缺少输入文件报 ARP-PROJECT-PBR-MODEL。以 [arp-3d](../../../arp-3d/SKILL.md) 的双节点 Five.glb 或自有静态模型创建：

```powershell
python scripts/project.py "$ArpRoot" "$Workspace/PBR Project" --profile pbr3d --model "$Workspace/Five.glb"
& "$Workspace/PBR Project/release/MyGame.exe"
& "$Workspace/PBR Project/release/MyGame.exe" --show --intensity 3
```

首条启动自动运行 4 帧，样本结果为 ScenePbr.Static、sections=2、textures=5；第二条持续显示。改为 --intensity nan 应报 ARP-PBR-INTENSITY。将 release/assets/model.glb 移到目录外，首次加载应报 ARP-PBR-MESH，恢复文件后再次运行。只发布整份 release，不复制引擎 DLL 之外的构建目录。实际依赖由 CMake 安装清单决定。

修改项目内 pbr3d.cpp 的 eye、观察点和投影来匹配自有场景。project::prepareMaterials 在 scene_materials.h 里核对 scene_pbr 工件和每个材质，缺贴图会报 SCENE-PBR-TEXTURE-COUNT。--shaders 只能替换匹配的 scene_pbr 完整工件组，display_transfer 另由开发包部署。将项目根目录的 model.glb 换为新模型，重建并安装到新目录。示例的对象 ID 与网格 UUID 只用于单模型项目。

### 3D 物理地形

使用本包的 Ridge 或项目自己的高度场包。已有 Ridge 时跳过第一行：

```powershell
python scripts/author_terrain.py "$Workspace/Ridge"
python scripts/project.py "$ArpRoot" "$Workspace/Drop Project" --profile physics3d --terrain "$Workspace/Ridge/terrain.arpkg"
& "$Workspace/Drop Project/release/MyGame.exe" --terrain-id 38d2a4fd-41f7-475f-9e23-7f63a96eff3e --drop 1
```

应返回 contact=true、cleared=true；改为 --drop 3，ticks 增加。未传 --terrain 时创建失败并提示 ARP-PROJECT-TERRAIN；发布缺整个地形包报 ARP-DROP-PACKAGE，错误 ID 报 ARP-DROP-TERRAIN-ID。地形 UUID 与目录分开声明，不能通过文件名推断。该项目不依赖图形窗口；把落地事件用于画面时，必须在 step 返回后由主线程把物理位姿同步到渲染对象。

### 地形包

从本包目录执行，先按上一节生成 Ridge，再制作单材质 Five.glb；也可直接使用同契约项目素材：

```powershell
python scripts/author_material.py "$Workspace/Five.glb" --metallic 0.25 --roughness 0.75 --scene-pbr
python scripts/project.py "$ArpRoot" "$Workspace/Ridge Project" --profile pbr3d --model "$Workspace/Five.glb" --terrain "$Workspace/Ridge/terrain.arpkg"
& "$Workspace/Ridge Project/release/MyGame.exe" --terrain-id 38d2a4fd-41f7-475f-9e23-7f63a96eff3e
```

输出 ScenePbr.Terrain、vertices=1089、indices=6144；加 --show 保持窗口。只分发 release，保留 assets/terrain.arpkg 整个目录，不能只复制清单；移走该目录应报 ARP-PBR-TERRAIN-PACKAGE。运行时用 --terrain-id 指定包中实际地形 UUID，可加 --terrain 指向另一份完整包。省略两项会绘制静态 GLB 网格。替换高度图后重新封包并重建项目，勿直接覆盖旧包中的二进制块。

### 重发地形与落地检查

在安装版 arp-native-sdk 的目录内执行前两节的建项命令。资源清单只含一个 TerrainAssetResource 时，建项工具用它的 UUID。若有多个，建项时追加 --terrain-id 和项目明确选中的 UUID，不依赖目录名或条目顺序。只对可信工程执行以下操作，--publish 会运行新编译的程序。

```powershell
$ridge = "$Workspace/Ridge Project"
$drop = "$Workspace/Drop Project"
$id = (Get-Content -Raw "$ridge/terrain.binding.json" | ConvertFrom-Json).id
if ($id -ne (Get-Content -Raw "$drop/terrain.binding.json" | ConvertFrom-Json).id) { throw "Terrain mismatch" }
./tools/arp_terrain_asset_tool.exe inspect-terrain "$ridge/terrain.arpkg" "$id"
if ($LASTEXITCODE) { throw "Resource not ready" }
python scripts/project.py "$ArpRoot" "$ridge" --profile pbr3d --publish "$Workspace/View" --receipt
if ($LASTEXITCODE) { throw "Terrain publish failed" }
python scripts/project.py "$ArpRoot" "$drop" --profile physics3d --publish "$Workspace/Collision" --receipt
if ($LASTEXITCODE) { throw "Physics publish failed" }
& "$Workspace/View/MyGame.exe" --check-model --terrain-id "$id"
& "$Workspace/View/MyGame.exe" --terrain-id "$id"
& "$Workspace/Collision/MyGame.exe" --terrain-id "$id" --drop 1
```

两个工程都要保留完整的 terrain.arpkg 和项目根的 terrain.binding.json；后者不进发行包。重发先走 Resource 校验 UUID 和类型，再逐文件核对暂存包。相同 UUID 可以对应不同内容版本，跨包对齐还需比对两份回执中 assets/terrain.arpkg/ 下的全部 sha256。

- pbr3d 的 model.binding.json 中 terrain 为 true、clip 为 null。暂存程序只读自身资产，--check-model --terrain-id 输出 ARP-MODEL-READY terrain，表示已构造 LOD0 网格，不代表实际绘制。此示例只支持单块、单材质、无植被和权重的地形。窗口运行检查 ScenePbr.Terrain 和五个材质槽。Ridge 样片使用 examples/swatch，不能拿 examples/pbr 的角色贴图代替。
- physics3d 暂存程序以 --drop 1 运行中心点采样、射线、刚体接触和解绑。Ridge 预期 grid=33，contact 和 cleared 均为 true。ARP-PROJECT-TERRAIN-DROP 时查看同一命令的 ARP-DROP-* 诊断。它只验证中心点附近的碰撞，不证明所有地块或任意角色均已对齐。
- 在项目副本中将 terrain.binding.json 的 id 改为 dd543b6c-a07c-4ade-a271-8a4f1750f53f 再重发 Ridge，预期 ARP-TERRAIN-ID-NOT-FOUND，且新目录不存在。ARP-TERRAIN-ID-AMBIGUOUS 要求显式选择。ARP-PROJECT-TERRAIN-BINDING 表示绑定缺失或格式错误。恢复之前确认过的绑定，例如 `{"type":"arp.terrain-binding/1","id":"38d2a4fd-41f7-475f-9e23-7f63a96eff3e"}` 仅适用于 Ridge。旧工程使用原始包和已确认的 UUID 执行 inspect-terrain，核对后将 JSON 结果写入项目绑定；若旧宿主不支持检查，先用新版模板重建、迁移项目修改。
- 修改高度：在新目录执行 `python scripts/author_terrain.py "$Workspace/Flat" --scale 0`，将两个项目的整个 terrain.arpkg 分别换成新包，保留原 ID，再发布至两个新目录。预期中心 surfaceY 从约 1.35027 变为 0。不要直接改二进制块或自动接受新 ID。

### 查询骨骼挂点

目标是读取动画中某个挂点的模型坐标。先在安装版 arp-native-sdk 下生成默认角色，再查询导入结果；自有资产应跳过生成步骤并替换文件、片段、骨骼名和局部偏移。

```powershell
python scripts/author_rig.py "$Workspace/Wave.glb" --character
./tools/arp_skinned_sample.exe --input "$Workspace/Wave.glb" --inspect 0
python scripts/project.py "$ArpRoot" "$game" --profile pbr3d --model "$Workspace/Wave.glb" --model-clip Wave
& "$game/release/MyGame.exe" --clip Wave --time 0 --joint-point Arm -1 0 0
& "$game/release/MyGame.exe" --clip Wave --time 0.5 --joint-point Arm -1 0 0
& "$game/release/MyGame.exe" --clip Wave --time 0.5 --joint-point Absent -1 0 0
```

从 clips 选择片段，从 jointNames 选择唯一的骨骼。参数后三个数是**导入后骨骼局部坐标**。这里 GLB 转换已镜像 X，示例的手臂沿负 X 伸展。前两次运行末行 JSON 应有 pass=ScenePbr.Skinned，modelPoint 分别约为 [-1.24279, 0.69396, 0] 和 [-1.15919, 2.28904, 0]。第三次报 ARP-PBR-JOINT-MISSING，改回 Arm。不要用最近似的名字或默认骨骼。缺固定时间报 ARP-PBR-JOINT-TIME；缺坐标或输入非有限数报 ARP-PBR-JOINT-POINT。

**动手改**：把第二条挂点查询的偏移改成 -0.5 0 0，预期 Y 约为 1.87452；改成 0 0 0 时取关节原点。时间取自片段内的秒数，不是帧号。

看项目 pbr3d.cpp 中的 character.sample 和 character.jointPoint，再看 pbr_stage.h 中的 Character。Resource 持有模型，PreparedClipSampler 保留同一资产的片段，SkinnedMeshPlayer 在指定时间 update。读取 modelPose 后用 animation::transformPoint 得到模型坐标；不要使用含逆绑定的 skinMatrices。模型实例有世界变换时还需用它转换模型坐标。本练习不额外绘制挂接物。

### 从模型挂点到世界坐标

从安装版 arp-native-sdk 目录运行。已有本版 Wave 项目可跳过前两行。以下两次采样使用相同的动作、时间和骨骼局部偏移。

```powershell
python scripts/author_rig.py "$Workspace/Wave.glb" --character
python scripts/project.py "$ArpRoot" "$game" --profile pbr3d --model "$Workspace/Wave.glb" --model-clip Wave
& "$game/release/MyGame.exe" --clip Wave --time 0.5 --joint-point Arm -1 0 0.25
& "$game/release/MyGame.exe" --clip Wave --time 0.5 --joint-point Arm -1 0 0.25 --place 0.35 0.2 -0.25 30 0.8
```

看 pbr3d.cpp 的 --place 处理。依次传入世界位置 X、Y、Z、绕 Y 轴偏航角（度）和正的均匀缩放。按 T × R × S 组合，点先缩放、再旋转、最后平移。把结果写入 proxy.properties.worldTransform；先用 Character::jointPoint 从骨骼局部坐标得到 modelPoint，再用 core::transformPoint 和同一份世界矩阵得到 worldPoint。

- 不传 --place 时，两者都是约 [-1.15919, 2.28904, 0.25]。第二次 modelPoint 不变，worldPoint 约为 [-0.35311, 2.03123, 0.38688]。挂接物使用 worldPoint 后不要重复应用角色变换。
- 只把位置 X 从 0.35 改成 1.35，worldPoint.x 应增加 1，其他分量不变。把最后一个参数改成 0，预期退出 1 并报告 ARP-PBR-PLACEMENT；恢复正缩放。这条路径仅供角色使用，不额外绘制挂接物。

**回放验证**：以下规则只适用于上述 Wave 素材和原始参数。需要 RenderDoc。比较同一姿态的两个版本，第二份报告应有 verifiedPlacement=true，表示五个骨骼矩阵的变换、各分段 Post-VS 变化和最终画面都已检查。

```powershell
$exe = "$game/release/MyGame.exe"
$env:ARP_PBR_ANALYZER = (Resolve-Path scripts).Path
renderdoccmd capture -w "$exe" --clip Wave --time 0.5 --joint-point Arm -1 0 0.25 --capture "$game/world-base"
renderdoccmd capture -w "$exe" --clip Wave --time 0.5 --joint-point Arm -1 0 0.25 --place 0.35 0.2 -0.25 30 0.8 --capture "$game/world-placed"
foreach ($name in 'base','placed') {
    $env:ARP_PBR_CAPTURE = "$game/world-${name}_capture.rdc"
    $env:ARP_PBR_PROFILE = if ($name -eq 'base') { 'wave' } else { 'wave-placed' }
    $env:ARP_PBR_BASELINE = if ($name -eq 'base') { '' } else { "$game/world-base_capture.json" }
    Start-Process qrenderdoc.exe -ArgumentList ('--python "{0}/analyze_pbr.py"' -f $env:ARP_PBR_ANALYZER) -WindowStyle Hidden -Wait
}
Get-Content "$game/world-placed_capture.json"
```

### GPU 蒙皮角色

使用相同的五贴图材质，模型需包含场景 0 中的蒙皮、顶点关节和权重、逆绑定矩阵以及具名动作。输入示例为上面 3D Skill 制作的 Wave.glb。以下命令只需本包和已安装的 SDK：

```powershell
python scripts/project.py "$ArpRoot" "$Workspace/Wave Project" --profile pbr3d --model "$Workspace/Wave.glb" --model-clip Wave
& "$Workspace/Wave Project/release/MyGame.exe" --clip Wave
& "$Workspace/Wave Project/release/MyGame.exe" --clip Wave --show
```

首条启动应返回 ScenePbr.Skinned、frames=4、sections=5、textures=5。后者按时钟循环，追加 --time 0.5 固定采样，改为 --time 3 报 ARP-PBR-TIME。发布整个 release，启动时保留 --clip Wave；省略片段参数会选择静态导入并拒绝该模型（ARP-PBR-MESH）。改为不存在的片段名报 ARP-PBR-CLIP。自有角色需同步修改片段名、相机和预算，保持 scene_pbr_skinned 工件版本一致。不得复制其他项目的姿态或在帧循环里重读 GLB。

**替换角色。** 在原生 SDK 包内先查 `./tools/arp_skinned_sample.exe --input "$Workspace/Wave.glb" --inspect 0` 的 clips，再查 `./tools/arp_mesh_inspect.exe --pbr-rig 0 "$Workspace/Wave.glb"` 的 materials 和 textures。建项时将 --model-clip 改为不存在的 Missing，应先报 ARP-PROJECT-PBR-CLIP 且不留下工程目录，恢复 Wave 后可在原路径创建。

旧命令迁移：现在只给 --model 表示静态模型；蒙皮项目必须在建项时提供 --model-clip，并在运行时用 --clip 选片段。项目工具用同一份输入快照检查并部署，不会猜首个片段。场景 0 导入失败查 ARP-PROJECT-PBR-IMPORT，缺图查 ARP-PROJECT-PBR-MATERIAL 后面的 material 与 missing，不能用占位贴图。地形使用单一静态材质，不能合用角色参数。更换自定义 Shader 后仍须单独验证自己的工件。

在工程内，pbr3d.cpp 通过 Resource 导入并按来源代际登记纹理；scene_materials.h 依槽位映射材质；pbr_stage.h 中 Character::bind 绑定骨架和片段，sample 在运行中更新姿态。对象未入镜时先按模型坐标核对 stage.eye 与 stage.target，再查投影、模型姿态和 RenderGraph 的 DisplayTransfer。材质检查通过不能代替实际绘制。

## 音频项目

创建后在项目副本中对照 `--event 1 --sfx-volume 0` 与 `--event 2 --sfx-volume 0`，第二条仍应测到 UI 提示音的非零离线峰值。换成 `--ui-volume 0` 只静音 UI；`--master-volume 0` 同时静音音乐和音效。四条总线音量均在 0 到 1 内，越界报 ARP-SOUND-VOLUME。玩家设置应在变化时交给 AudioSystem::setBusVolume，不用重新导入 WAV。

### 用自己的 WAV

从 Windows 安装版 arp-native-sdk 目录执行。先在可写工作区制作一组不含前奏的循环音乐和一次性确认音。已有素材时跳过前两条，按解码结果设置循环范围。

```powershell
python scripts/author_music.py "$Workspace/Bar.wav" --bar-only
python scripts/author_music.py "$Workspace/Confirm.wav" --cue
./tools/arp_audio_preview.exe wav "$Workspace/Bar.wav"
$game = Join-Path $Workspace "Custom Sound"
python scripts/project.py "$ArpRoot" "$game" --profile audio --music-wav "$Workspace/Bar.wav" --music-loop 0 96000 --cue-wav "$Workspace/Confirm.wav"
& "$game/release/MyGame.exe" --event 2
& "$game/release/MyGame.exe" --music-volume 0 --event 2
& "$game/release/MyGame.exe" --device
```

1. **制作。** 音乐必须指定 --music-loop，单位是解码后的 48 kHz 采样帧，范围为左闭右开，末端不能大于预览的 frames。不要把毫秒数、双声道样本数或其他采样率的原文件位置直接填进来。--cue-wav 不循环。两个素材可单独替换，没指定的角色继续用内置素材；指定后导入失败不会退回旧素材。
2. **验收。** 对上面两份样本，事件 2 应返回 loopStart=0、loopEnd=96000、musicPeak=0.0625，左右声道各约 0.01562。将 Music 静音时只有 musicPeak 变为 0。峰值按实际 WAV 量化样本与总线音量计算，不能照搬给新素材。--device 实际播放，要求 renderedFrames 大于 96000、dropped=0、active=0。
3. **定位。** 新路径把 96000 改为 96001，必须报 ARP-AUDIO-COOK-LOOP 且不创建项目。缺少 --music-loop 报 ARP-PROJECT-AUDIO-LOOP。损坏文件看 ARP-PROJECT-AUDIO-IMPORT 后的 music 或 cue。还原源文件或正确的循环范围后重试。
4. **发布。** 创建时各自 Cook 成 music.arpaudio 和 cue.arpaudio。音频角色沿用模板 UUID，由 audio.cpp 的 ResourceManager 加载，WAV 不进入发行目录。已有工程换素材时用本包工具 Cook 到新文件，核对后替换项目根目录对应的 .arpaudio，重新安装至新目录；不要直接改 release。移走发布副本的 cue.arpaudio 应报 ARP-SOUND-CUE。

### 在项目中重新制作音效

接上面的 audio 项目，保留原版 release。构建出的 CookAudio 使用公开的 ARP::Game，不需要再调用 Skill 工具。下面把原始音频数据保存在资源包中，加载时解码，不改变运行时的资源 UUID 和事件绑定。

```powershell
$cue = "$game/New cue.arpaudio"
& "$game/build/CookAudio.exe" wav "$Workspace/Confirm.wav" --cook-encoded "$cue"
if ($LASTEXITCODE -ne 0) { throw "CookAudio failed" }
cmake -S "$game" -B "$game/build" "-DARP_AUDIO_CUE=$cue"
if ($LASTEXITCODE -ne 0) { throw "Configure failed" }
cmake --install "$game/build" --prefix "$game/encoded"
if ($LASTEXITCODE -ne 0) { throw "Install failed" }
& "$game/encoded/MyGame.exe" --event 2
```

同一份 Confirm.wav 的 left、right 和 musicPeak 应与第一版相同，active=0。发布目录不含 CookAudio 或独立的 WAV 文件。ARP_AUDIO_CUE 会缓存；运行 `cmake -S "$game" -B "$game/build" -UARP_AUDIO_CUE` 恢复默认绑定，然后安装至新目录。

- **PCM 与循环。** `& "$game/build/CookAudio.exe" wav "$Workspace/Bar.wav" --cook "$game/New music.arpaudio" --loop 0 96000` 应与初版 music.arpaudio 一致。cook_audio.cpp 用 importAudioMemory 解码后调用 writeAudioPackage；循环点按 48 kHz 的帧号填写。
- **保留原音源。** --cook-encoded 调用 writeEncodedAudioPackage，先验证格式再保留输入字节，解码发生在 Resource 加载阶段，不是流式播放。不能附带 --loop，否则报 ARP-AUDIO-ENCODED-LOOP。坏音源报 ARP-AUDIO-COOK-ENCODED，已有输出报 ARP-AUDIO-COOK-EXISTS；改用正确的源和新输出名。
- **加载。** 两条路径均由 audio.cpp 从 assets/cue.arpaudio 加载 AudioClipResource。若提示 ARP-SOUND-CUE，检查发布文件是否损坏或缺失，重新制作并安装，不在播放回调里尝试源 WAV。

**接到游戏。** 用新的 $game 路径把创建命令中的 --profile audio 换成 --profile skyrelay，其余参数不变。执行 `& "$game/release/MyGame.exe" --record "$game/first.yaml" --replay clear`。原航线新档应为 score=8、chimes=8、device=true。可用 Get-FileHash 分别比较两份发布包的同名音频。实际触发点见 skyrelay.cpp 的 Sound::tick，项目用得分 cue 播放，不用累计分数触发。限 Windows，不改变 Web 或 Apple 的制作流程。

### 默认素材

在原生 Skill 目录执行 `python scripts/project.py "$ArpRoot" "$Workspace/Audio Project" --profile audio`。运行 `& "$Workspace/Audio Project/release/MyGame.exe" --x -2` 应返回 left=0.03125、right=0、active=0。改为 --event 99 报 ARP-SOUND-EVENT。编辑 audio.cpp 调整注册和混音；音乐与提示音分别使用 music.arpaudio、cue.arpaudio。见[声音制作与设备验收](../../../arp-audio/SKILL.md)。

## 自有 PNG 制作菜单图标

Windows 版，进入安装包的 arp-native-sdk 目录，Python 需有 Pillow 和 PyYAML。$ArpRoot 指向安装根，$Workspace 是可写目录，以下子目录均须不存在。第一次直接用随包图片测试：

```powershell
$game = "$Workspace/Menu"
$art = "$Workspace/Artwork"
$atlas = "$Workspace/Icons"
Copy-Item examples/menu-icon $art -Recurse
python scripts/author_atlas.py "$art/frames.json" "$atlas"
python scripts/project.py "$ArpRoot" "$game" --profile ui --atlas "$atlas/atlas.yaml" "$atlas/atlas.png"
& "$game/release/MyGame.exe" --score 73 --icon badge
```

预期 slices=1、decodedBytes=1748，菜单报告 externalImages=1、score=73。加 --show 查看窗口。换成自己的图片时将静态 RGBA8 直通 Alpha PNG 放在清单目录内，修改 [frames.json](../menu-icon/frames.json) 的 file；按实际编码显式填 srgb，不能带 ICC、gamma、色度或 EXIF 元数据。新资产用新的小写 UUID，更新同一资产时保留 UUID 和切片 name。模板的图标槽为 48×40 逻辑像素，原尺寸居中，奇数宽高时中心像素对齐 (32,68)。不要给 ui 传序列帧、粒子或视口比例参数。

图集经过 Resource 校验，项目按导入回执写 icon_binding.h。运行时 ui.cpp 用绑定的 UUID 加载 assets/atlas.yaml 和 atlas.png，按切片名取 UV，经 RenderGraph 上传和采样。字体仍为单独的 font.atlas.yaml。仅替换图片时，在工作副本 frames.json 里将 beacon.png 改成 ship2.png 或自己的同规格 PNG，保留 badge：

```powershell
$new = "$Workspace/Replacement"
$out = "$Workspace/New menu"
python scripts/author_atlas.py "$art/frames.json" "$new"
python scripts/reimport.py "$game/release" "$out" --atlas "$new/atlas.yaml" "$new/atlas.png"
& "$out/MyGame.exe" --score 73 --icon badge
```

检查 files 中 PNG 的 before 和 after 不同，旧包仍能运行。重导入只更新新发行目录；要从工程重发，先将核准的新 atlas.yaml 和 atlas.png 同步到项目根，再用 --publish。不要沿用旧回执验证已换图的目录。重导入检查 UUID 和旧切片名，尺寸限制由菜单启动检查。负例：将第二次的 name 改为 badge2，重新制作到空目录再替换，报 ARP-ATLAS-SLICE-MISSING；改 resourceId 则报 ARP-ATLAS-ID-CHANGED。恢复原绑定再重试。绕过工具混入其他图集时宿主报 ARP-MENU-ICON-ATLAS。

可选截帧验证：使用默认窗口、--score 73 --icon badge，按菜单截帧流程设置 ARP_MENU_CASE=badge，ARP_MENU_ICON_SHA256 填原 PNG 解码为 RGBA 后的 SHA-256（不是 PNG 文件摘要）。此检查限单张满图切片且同时含透明与不透明像素。比较两次回放：regionHashes.icon 应改变、outsideSlot 及字体 atlasSha256 应相同。

## 菜单外部图标

在安装版 arp-native-sdk 目录，$game 为新路径：

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile ui
& "$game/release/MyGame.exe" --score 73 --icon ship0
& "$game/release/MyGame.exe" --score 73 --icon ship1
```

两次 externalImages=1、score=73。用 --show 查看标题左侧的切片；改用 --icon missing 复现 ARP-MENU-ICON-SLICE，--icon harbor 复现 ARP-MENU-ICON-SIZE。恢复 ship0。修改 ui.cpp 中图标中心位置再发布，确认只影响图标。图集由 Resource 载入，滤波为最近邻，UV 从切片元数据计算，渲染图上传及读取同一张纹理。GuiExternalImage 持有视图、采样器和描述符，必须活到录制结束。GUI-GRAPH-EXTERNAL-PARENT 或 VIEW 表示混用了不同图像的父纹理或描述符，UNDECLARED 表示当前 Pass 没有声明对应读取；用同一个 binding 结果调用 declareGraphInputs 和 recordPassWithExternalTextures。

## 菜单项目

### 按窗口像素点击菜单

在安装版原生 SDK 包目录执行，$game 是尚不存在的工程目录。使用随包的菜单、字体与图集。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile ui
$exe = "$game/release/MyGame.exe"
& $exe --score 73 --size 960 600 --click 100 416
& $exe --score 73 --size 960 360 --click 223 140
& $exe --score 73 --size 960 360 --click 224 140
& $exe --score 73 --size 960 360 --click 960 140
```

1. 第一条回放的画布原点为 (0,30)，缩放 1.5。点到 restart，action=reset、score=0。
2. 宽屏左右各留 160 像素。x=223 落在按钮外，应为 action=none；x=224 恰好命中 resume，应为 action=continue。两者都保留 73，不能仅凭焦点判断点击。
3. 最后一条越过窗口右界，报 ARP-MENU-CLICK-BOUNDS。隐藏窗口的 --click 不能与 --next 或 --show 混用，报 ARP-MENU-CLICK-MODE。交互窗口用 --show 并直接点击鼠标左键。

**修改布局。** 将项目 menu.arpui 里 resume 的 rect.x 从 64 改为 80，重新执行 `cmake --install "$game/build" --prefix "$game/moved"`。使用 moved 下的程序再试宽屏，x=224 不再命中，x=240 才能继续。改回原值并重发即可恢复。

**如何接入。** ui.cpp 的 PauseMenu::load 用 Resource 实例化文档，按源节点 ID、控件类型和事件角色绑定。dispatch 先减去视口原点再除以缩放，将左上角为原点的画布坐标交给 Runtime。命中和点击由控件判断，不是硬编码的矩形。重开通过 setScore 更新数据，commands 同时变换几何和裁剪，最终由 RenderGraph 声明 GUI 输入、录制并呈现。中文字体和动态数字见[中文暂停菜单](#中文暂停菜单)。

### 键盘与布局

在原生 Skill 目录执行 `python scripts/project.py "$ArpRoot" "$Workspace/Menu Project" --profile ui`。运行 `& "$Workspace/Menu Project/release/MyGame.exe" --score 73 --next --size 960 600` 得 score=0、focus=restart、y=30。改为 --size 0 360 报 ARP-MENU-EXTENT。菜单布局在 menu.arpui，数据和输入接线在 ui.cpp。见[菜单与画面验收](../../../arp-ui/SKILL.md)。

## HTTP 房间查询

在 Windows 安装版 arp-native-sdk 下，$game 为尚未创建的项目目录。已创建 network 项目时跳过第一行。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile network
& "$game/release/MyGame.exe" --http room
& "$game/release/MyGame.exe" --http missing
& "$game/release/MyGame.exe" --http disconnect
& "$game/release/MyGame.exe" --http truncated
```

1. 查看 network.cpp 中的 lookup。http::Server 启动前登记 GET 路由，以本次回环端口构造 ClientRequest。不要从游戏线程阻塞等待网络；这里的 Dispatcher::until 是单次查询控制台的驱动方式。
2. Client::async_send 回调先判断 ClientStatus，再检查 HTTP 状态、内容类型，最后交给 Room::update 校验。成功时 revision=1、online=1、x=[25,75]。尝试把加入的槽位由 1 改成 2，重新构建安装后 online 应为 2。
3. 后三条依次报 ARP-NET-HTTP-NOT-FOUND、ARP-NET-HTTP-TRANSPORT、ARP-NET-SIZE，均退出 1，不输出快照。分别检查房间编号、响应是否发出、消息长度；恢复 room 后应正常。异步回调状态保留至双方完成，服务端 stop 后继续派发到 stopped。

这是一次性明文 IPv4 本机回环示例；持续输入、重连和序号校验见下一节。

## 联机项目

在已创建的 network 项目中执行 `python "$game/match.py" --exe "$game/release/MyGame.exe" --trace`。先查 timeline 的 disconnected 与 rejoined，两个阶段序号都是 [1,1]，只变更在线槽位和修订号。重连后故意发送一次 repeat：stale-after-rejoin 应报 ARP-NET-SEQUENCE；before-resume 快照不变，下一条有效移动将序号推进至 [2,1]。对照 network.cpp 的 Room::disconnect、Room::apply 和 join；只在收到权威快照后决定下一条序号。该验证仅需发布目录、项目自带的 match.py 和 Python。

在原生 Skill 目录执行 `python scripts/project.py "$ArpRoot" "$Workspace/Network Project" --profile network`。运行 `python "$Workspace/Network Project/match.py" --exe "$Workspace/Network Project/release/MyGame.exe"` 得 revision=9、sequence=[2,1]、x=[27,74]。改为直接启动 MyGame.exe --join 0 1 报 ARP-NET-ARGUMENT。项目协议和接线在 network.cpp，见[网络验收](../../../arp-network/SKILL.md)。

## 重发骨架与挂点

在安装版 arp-native-sdk 目录执行。$ArpRoot 指向安装根，$Workspace 是外部工作目录。--publish 会执行新编译的项目程序，只用于可信工程。以下基线用于 skinned 和动画版 pbr3d 的场景 0。dock3d 仍按自己的 pilot_binding.h 和角色接地流程检查。

```powershell
$game = "$Workspace/Motion"
$out = "$Workspace/Revised"
python scripts/author_rig.py "$Workspace/First.glb" --height 4 --lift 8
python scripts/project.py "$ArpRoot" "$game" --profile skinned --rig "$Workspace/First.glb"
if ($LASTEXITCODE) { throw "Create failed" }
python scripts/author_rig.py "$Workspace/Higher.glb" --height 6 --lift 8
if ($LASTEXITCODE) { throw "Author failed" }
Copy-Item -LiteralPath "$Workspace/Higher.glb" -Destination "$game/rig.glb"
python scripts/project.py "$ArpRoot" "$game" --profile skinned --publish "$out" --receipt
if ($LASTEXITCODE) { throw "Publish failed" }
& "$out/MyGame.exe" 0 Rise 0.5
& "$out/MyGame.exe" 0 Lift 0.5
```

两个 sampleY 应为 3 和 2。建项把场景 0 中所有可用动作名写入 requiredClips。宿主要求名称唯一、非空且时长为正。重发时暂存宿主导入自己的 rig.glb，检查原动作仍在，并实际采样每个片段的起点。重新制作时去掉 --lift 8，使用新文件名，替换后重发至新目录应报 ARP-PROJECT-RIG-CLIP Lift。恢复包含 Lift 的模型后重试。

**带材质的角色和挂点。** 先查 Resource 导入报告中的 jointNames，不按数组位置猜挂点：

```powershell
$game = "$Workspace/Actor"
$out = "$Workspace/Actor release"
python scripts/author_rig.py "$Workspace/Wave.glb" --character
./tools/arp_skinned_sample.exe --input "$Workspace/Wave.glb" --inspect 0
python scripts/project.py "$ArpRoot" "$game" --profile pbr3d --model "$Workspace/Wave.glb" --model-clip Wave --require-joint Arm
if ($LASTEXITCODE) { throw "Binding failed" }
python scripts/project.py "$ArpRoot" "$game" --profile pbr3d --publish "$out" --receipt
if ($LASTEXITCODE) { throw "Publish failed" }
& "$out/MyGame.exe" --clip Wave --time 0.5 --joint-point Arm -1 0 0.25
```

预期 modelPoint 的 Y 约为 2.28904。将 Arm 改为 Missing 建项应报 ARP-REIMPORT-MODEL-JOINT。pbr3d 的当前动作由 model.binding.json 的 clip 指定，可换同骨架的其他片段。用 --character --offset-rig 制作另一份模型替换项目 model.glb，仍叫 Wave 也会因绑定不一致被拒绝。

**绑定的边界。** rig.binding.json 是建项时确认的 arp.rig-binding/1，仅保留在项目中。关节顺序、名称、父子关系、局部 TRS 和逆绑定矩阵必须保持，--require-joint 声明的命名挂点必须唯一。ARP-REIMPORT-JOINT-* 后检查第一个不匹配的关节；不要为绕过错误而覆盖基线。旧工程缺失基线时，从原始已确认模型创建新工程，再迁移项目修改。这是兼容替换检查，不是骨架重定向，也不验证服装穿插、顶点权重或实时换装。

## 角色外观与材质绑定

安装版 arp-native-sdk 目录，$ArpRoot 为开发包根，$Workspace 为外部已有目录。目标是把 Wave 角色的手臂改成蓝色，保持动作、绑定姿态和挂点。先创建原始发行包：

```powershell
$game = "$Workspace/Appearance"
$base = "$Workspace/Orange"
$blue = "$Workspace/Blue"
python scripts/author_rig.py "$Workspace/Original.glb" --character
./tools/arp_mesh_inspect.exe --pbr-rig 0 "$Workspace/Original.glb"
python scripts/project.py "$ArpRoot" "$game" --profile pbr3d --model "$Workspace/Original.glb" --model-clip Wave --require-joint Arm --require-material Arm
if ($LASTEXITCODE) { throw "Binding failed" }
python scripts/project.py "$ArpRoot" "$game" --profile pbr3d --publish "$base" --receipt
if ($LASTEXITCODE) { throw "Publish failed" }
```

检查报告中 sectionMaterials[i] 是第 i 个网格区段的材质下标。按该下标查询 materials 中的 name、baseColorFactor、emissiveFactor 和 slots，再通过 slots 访问 textures。只用导入后确认过的唯一材质名。不要假设材质表顺序恒定。示例的 Arm 材质用于第 4 号区段（从 0 开始），同名关节的索引为 2，两者无隐式绑定。

```powershell
python scripts/author_rig.py "$Workspace/Blue.glb" --character --paint Arm 0 0.25 1 0 0.125 1
if ($LASTEXITCODE) { throw "Paint failed" }
./tools/arp_mesh_inspect.exe --pbr-rig 0 "$Workspace/Blue.glb"
python scripts/reimport.py "$base" "$blue" --model "$Workspace/Blue.glb" --model-clip Wave --require-joint Arm --require-material Arm
if ($LASTEXITCODE) { throw "Replacement failed" }
& "$base/MyGame.exe" --clip Wave --time 0.5 --joint-point Arm -1 0 0.25
& "$blue/MyGame.exe" --clip Wave --time 0.5 --joint-point Arm -1 0 0.25
```

--paint 接收本示例中的材质名、线性底色 RGB 和自发光 RGB，各分量 0 到 1，可重复指定不同材质。预期回执 materialSections.Arm 为 [4]；两次 modelPoint 均约为 (-1.15919, 2.28904, 0.25)。改成 --paint Missing 复现 ARP-RIG-PAINT-MATERIAL。对自有素材使用自己的 DCC 制作 GLB，--paint 仅用于制作本包示例。

- 项目重发：将新模型放到工程 model.glb 后重新 --publish。带 --require-material 建项时，rig.binding.json 使用 arp.rig-binding/2，增加 materialSections。未声明时沿用版本 1，不假定部件身份。
- 发行包离线替换：reimport.py 不读取项目基线，每次都应明确传入期望保留的材质和挂点。新目录与原回执不同，不可用原始文件摘要证明新包有效。以上两条流程均不是运行时换装。
- 同名材质重复或不存在报 ARP-MODEL-MATERIAL-NAME，未被区段引用报 ARP-MODEL-MATERIAL-UNUSED。将 Arm 和 Trim 的名称互换后重发会报 ARP-MODEL-MATERIAL-SECTIONS。恢复原分区关联；即使变更有意，也要先核对新模型的所有区段和绑定。
- 自动回放：对上述两条启动命令分别加 --capture 和不同前缀，在 RenderDoc 注入下运行。用本包 scripts/analyze_pbr.py，原版设置 ARP_PBR_PROFILE=wave，新版为 wave-paint，ARP_PBR_CAPTURE 为对应 rdc，第二次 ARP_PBR_BASELINE 指向原版 JSON。verifiedPaint=true 表示此特定姿态的骨骼、各区段 Post-VS、右侧像素统计保持一致，左侧平均红色下降、蓝色上升。自有角色不要套用该颜色检查。

## 骨骼动作混合

从同一 GLB 取得 Rise 和 Lift 双片段（[制作方法](../../../arp-animation/SKILL.md)）。使用 `--profile skinned --rig "$Workspace/Motion.glb"` 创建项目，进入 release，执行 `./MyGame.exe --blend Lift 0.5 0 Rise 0.5`。对高度 4、8 的标准素材，预期 state=Motion、phase=0.5、sampleY=3。改成不存在的目标名报 ARP-RIG-BLEND-CLIP。项目不依赖制作脚本。

## 2D 精灵

### 替换后的整包回执

安装版 arp-native-sdk 目录中执行，$ArpRoot 为安装根，$Workspace 是已有外部目录。假定已经按[角色外观与材质绑定](#角色外观与材质绑定)生成了原始 $game 工程和 Blue.glb。只构建可信项目。以下各路径应尚不存在：

```powershell
$old = "$Workspace/Original delivery"
$new = "$Workspace/Blue delivery"
$oldReceipt = "$Workspace/Original.json"
$newReceipt = "$Workspace/Blue.json"
$built = python scripts/project.py "$ArpRoot" "$game" --profile pbr3d --publish "$old" --receipt
if ($LASTEXITCODE) { throw "Build failed" }
$built | Set-Content -LiteralPath $oldReceipt -Encoding utf8
$changed = python scripts/reimport.py "$old" "$new" --base-receipt "$oldReceipt" --model "$Workspace/Blue.glb" --model-clip Wave --require-joint Arm --require-material Arm
if ($LASTEXITCODE) { throw "Replacement failed" }
$changed | Set-Content -LiteralPath $newReceipt -Encoding utf8
python scripts/verify_release.py "$new" "$newReceipt"
if ($LASTEXITCODE) { throw "Unexpected content" }
& "$new/MyGame.exe" --check-model --clip Wave
```

预期 status=ok，宿主返回 ARP-MODEL-READY skinned。把新版目录移到含空格的路径后更新 $new 再校验。负例：用旧回执检查蓝色版，应报 ARP-RELEASE-CONTENT，changed 仅含 assets/model.glb。旧版配旧回执应仍然通过。

替换 sprite2d、mixed2d、ui 的主图集时，输入为对应模板的可信回执和原包，$yaml 和 $png 为保持原身份的修订图集：

```powershell
$changed = python scripts/reimport.py "$old" "$new" --base-receipt "$oldReceipt" --atlas "$yaml" "$png"
if ($LASTEXITCODE) { throw "Atlas replacement failed" }
$changed | Set-Content -LiteralPath $newReceipt -Encoding utf8
python scripts/verify_release.py "$new" "$newReceipt"
```

此操作只更新 assets/atlas.yaml、assets/atlas.png，或模型流程中的 assets/model.glb。Sky Relay 使用不同的图集文件名，走工程重发。新版回执仍是 arp.project-build/1，reimport 字段记录最近这次修改，package.sha256 为全量校验依据。下次替换使用最新可信回执。不要用同一文件接收标准输出和提供输入。

- ARP-REIMPORT-CONTENT：原包、复制件或修改后的暂存目录与预期不符，按 missing、extra、changed 排查，不生成交付目录。勿用待验目录自己计算的哈希作为可信原件。
- ARP-REIMPORT-RECEIPT：使用外部保存的完整回执，不能传仅含差异的 arp.reimport/1。ARP-REIMPORT-PROFILE：模板、目标或资产种类不符。
- 校验不执行游戏，不证明签名、图像表现或运行时依赖完备。发行包和回执分开保管，确保验证及重导入时无并发写入。

### 重新导入发行素材

从安装版 arp-native-sdk 目录执行。输入为已关闭、没有个人存档的 Windows 项目干净发行目录，输出为尚不存在的同级目录。工具复制整个发行目录，不启动游戏，拒绝目录内的链接。回执 type=arp.reimport/1，files 按文件给出替换前后的 SHA-256。失败时检查错误后再用原包重试。

**2D 更换切片。** 用[逐帧时长与音画联动](#逐帧时长与音画联动)原始项目。将图集 YAML 副本里 ship1 和 ship3 的 name 对调，保持 UUID 不变。可用原 PNG，也可换成与新清单匹配的 PNG。

```powershell
python scripts/reimport.py "$game/release" "$game/Changed" --atlas "$Workspace/new.yaml" "$game/release/assets/atlas.png"
if ($LASTEXITCODE) { throw 'Atlas rejected' }
& "$game/Changed/MyGame.exe" --animation loop --cue-event 26 --particles 1 --burst-event 26 --trace-events
```

两版图集分别经过 ResourceManager 导入，必须保留旧图集的全部切片名。第 2 步截帧应看到角色切片从 [44,184,44,30] 变为 [132,184,44,30]，粒子仍为 [182,185,19,23]，firstCueFrame=12000。删除 beacon 会报 ARP-ATLAS-SLICE-MISSING beacon，改了 UUID 会报 ARP-ATLAS-ID-CHANGED。恢复原有绑定后重试。需要改名或改变身份时，更新项目引用并重建。此路径针对 assets/atlas.yaml 和 atlas.png，不处理字体或其他命名布局。

**3D 更换材质。** 使用[五贴图静态场景](#五贴图静态场景)的 pbr3d 项目 $room。准备采用相同材质契约的 GLB，例如改变金属度与粗糙度后重新导出的模型。

```powershell
python scripts/reimport.py "$room/release" "$room/Changed" --model "$Workspace/New.glb"
if ($LASTEXITCODE) { throw 'Material rejected' }
& "$room/Changed/MyGame.exe"
```

检查 ScenePbr.Static 与 textures=5。缺少贴图槽时检查 SCENE-PBR-TEXTURE-COUNT，补齐源模型再导出。带地形的模板仍须单材质。

**角色重导入与挂点检查。** 使用 pbr3d 的 Wave 角色项目 $room。先用 --offset-rig 制作故意改变肩部位置的版本，再用原始模型做成功对照。

```powershell
python scripts/author_rig.py "$Workspace/Moved.glb" --character --offset-rig
python scripts/reimport.py "$room/release" "$room/Changed" --model "$Workspace/Moved.glb" --model-clip Wave --require-joint Arm
python scripts/reimport.py "$room/release" "$room/Changed" --model "$room/model.glb" --model-clip Wave --require-joint Arm
& "$room/Changed/MyGame.exe" --clip Wave --time 0.5 --joint-point Arm -1 0 0
```

首次替换应报 ARP-REIMPORT-JOINT-POSE 2 Arm，不生成 Changed。第二次回执 joints=5，jointIndices.Arm=2。这里是导入后的索引，包含生成的蒙皮节点，不是 GLB 节点编号。0.5 秒时挂点约为 [-1.15919,2.28904,0]。用自己的素材时将第二个 --model 换成同骨架的实际版本，逐个 --require-joint 指定必须唯一的名字。

两个模型在场景 0 都要有唯一的正时长同名片段。直接替换要求关节数量、排列、名称、父索引、局部绑定姿态和逆绑定矩阵逐项相同。ARP-REIMPORT-MODEL-JOINT 表示挂点缺失或重名，JOINT-PARENT 表示层级改变。用 tools/arp_skinned_sample.exe --input 文件路径 --inspect 0 比较 jointNames 和 bindings。动作关键帧可以不同，仍需检查挂点轨迹和接地。换骨架或单位时应重新绑定并构建项目，这不是自动重定向。

**同骨架替换动作曲线。** 在同一个 Wave 角色项目中让手臂从挥手改为伸出。--motion 选用示例的关键帧，--clip-name 保留项目引用的片段名。两版均用 --clip Wave 采样，不改脚本或宿主。

```powershell
python scripts/author_rig.py "$Workspace/Reach.glb" --character --motion Reach --clip-name Wave
python scripts/reimport.py "$room/release" "$room/Motion" --model "$Workspace/Reach.glb" --model-clip Wave --require-joint Arm
if ($LASTEXITCODE) { throw 'Rig rejected' }
foreach ($version in 'release','Motion') {
    foreach ($time in '0','0.5','1','2') {
        & "$room/$version/MyGame.exe" --clip Wave --time $time --joint-point Arm -1 0 0
    }
}
```

本例默认放置时 modelPoint 与 worldPoint 相同，Z 均为 0。比较中间关键帧，不能只看首尾。

| 秒 | 原版 XY | 替换后 XY |
|---|---|---|
| 0 与 2 | -1.24279, 0.69396 | -1.24279, 0.69396 |
| 0.5 | -1.15919, 2.28904 | -1.60000, 1.46000 |
| 1 | -1.49879, 1.89837 | -1.34314, 0.79087 |

按 GPU 蒙皮角色的 RenderDoc 流程分别在 --time 0.5 捕获，使用 wave 配置单独回放。两份报告的 palette 应不同，sectionHashes 前四项相同，最后一项不同。去掉 --clip-name Wave 并用新文件名重新制作时，新片段名默认为 Reach，旧的 --model-clip Wave 应报 ARP-REIMPORT-MODEL-CLIP。空白片段名报 ARP-RIG-CLIP-NAME。

**采用或回退。** 试用失败直接运行原包。通过后将候选包 assets 中已验的 atlas.yaml 和 atlas.png 或 model.glb 同步到项目资产源目录，并用 CMake 重新安装到另一个新目录。工具不修改工程源文件，不处理运行中进程的缓存或热更新。

### 从外部图集创建项目

在本 Skill 目录使用已有 PNG 和 arp.sprite-atlas/1 清单。先用 Sky Relay 的素材接入一个没有游戏规则的新宿主，不需要另装制作 Skill。把 $ArpRoot 和 $Workspace 指向安装根和可写工作区。

```powershell
$game = Join-Path $Workspace "Custom Atlas"
python scripts/project.py "$ArpRoot" "$game" --profile sprite2d --atlas examples/project/relay.atlas.yaml examples/project/relay.png --frame ship0 25 --frame ship1 26 --frame ship2 27 --frame ship1 28 --view-ppu 4 --particle-slice beacon
& "$game/release/MyGame.exe" --animation loop
& "$game/release/MyGame.exe" --animation once --frame-seconds 0.0625
& "$game/release/MyGame.exe" --particles 1
```

1. 替换自己的素材时，先在清单确认图集 UUID、宽高、nearest 采样、straight 透明度、srgb、切片矩形、轴心与 pixelsPerUnit。两个输入按 YAML、PNG 顺序传入。工具通过 Resource 导入并检查所有指定切片，项目保留已验证的 atlas.yaml 与 atlas.png。新建目录不能已存在。
2. 每个 --frame 指定一个切片名和一个十进制 uint32 事件 ID，顺序即播放顺序，允许复用同一切片。每帧等长，默认 0.125 秒。--particle-slice 是 spark.yaml 使用的粒子图形。名字按原文匹配，不接受路径分隔符。--view-ppu 是每世界单位的屏幕像素数，与切片的每单位素材像素数分开指定。例如宽 44、素材密度 1、显示密度 4，对应宽 176 屏幕像素。
3. 编辑项目的 sprite_binding.h 调整帧表和事件。帧精灵 UUID 用图集 UUID 作命名空间，对 `arp.sprite/1:` 加切片名取 UUIDv5；同名重复帧共享资源，事件可不同。模板保留末尾 003、004、005 的示例 UUID 给粒子精灵、片段与特效。改完重建并重新安装。启动时由 ResourceManager 加载图集、精灵和相应资源，绘制经 RenderGraph。
4. 三条运行命令分别验证：第 2 帧索引（从零计）、lastEventId=27；末帧索引 3、lastEventId=28、completed=true；spawned=1、retired=1。用 RenderDoc 捕获第二次采样，按本包 analyze_sprite.py 的 project 模式查看 rects。loop 对应 [44,184,44,30]，时长减半后对应 [88,184,44,30]，粒子对应 [182,185,19,23]。换图后按实际清单更新断言。

### 场景精灵文字

用静态标牌验证真正的场景排序。需要单字体 TTF/OTF 使用权，制作依赖同中文菜单。已有包含所需字集的 ui.menu 工件时，直接在项目复用同一套 font.yaml、font.atlas.yaml、font.png，不再制作图集。

```powershell
$game = Join-Path $Workspace "Sign Label"
python scripts/project.py "$ArpRoot" "$game" --profile sprite2d
& "$game/release/MyGame.exe" --world-text A17A
& "$game/release/MyGame.exe" --world-text "得分 73"
python scripts/rasterize_ui_bitmap_font.py --source "$Font" --output "$game" --token ui.menu --size 24 --atlas-id 36236de0-5cd5-42b1-a6e1-9f25554dbcc5 --font-id 5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee --characters "得分 0123456789"
cmake --install "$game/build" --prefix "$game/release"
& "$game/release/MyGame.exe" --world-text "得分 73"
& "$game/release/MyGame.exe" --world-text "得分 73" --behind
```

1. 默认字体 A17A 有 4 个实例、3 个唯一字形，中文应报 ARP-SIGN-GLYPH-MISSING。制作后应为 glyphs=5、draws=2。--behind 将 layer 从 1 改为 -1，背景盖住标牌。捕获用 analyze_sprite.py 的 project 模式，按绘制顺序核对两个图集。分发时附上所用字体的授权声明。
2. 移植 sprite2d.cpp 的 worldText：ResourceManager 加载 UI 字体和同一张图集；每个码点只需一个 SpriteResource。UiBitmapFontResource::appendSpriteGlyph 根据切片、字形偏移和字距生成 SpriteFontResourceDesc 数据。若切片或像素密度不匹配，检查 ARP-SIGN-GLYPH-BINDING，不能靠手动调整间距修补。
3. 绑定 SpriteTextComponent，设置对象变换，再用 SceneSpriteExtractor 提取。示例只收录输入字符串用到的码点，最多 128 个 UTF-8 字节。动态分数应提前把 0 到 9 登记进 SpriteFontResource，调用 set_text 后重新提取；不要每帧加载字体。此路径按基础汉字标签排版，不提供复杂塑形。

### 逐帧时长与音画联动

同一组图可以先停留、再快速切换。把声音和粒子都挂到进入第二帧的事件 26 上，改变第一帧时长就能一起移动触发时刻。使用 Windows 安装版 arp-native-sdk、Vulkan 和匹配的 MinGW。$ArpRoot 是安装根，$Workspace 是可写目录，$game 是新工程绝对路径。

```powershell
$wav = Join-Path $Workspace 'Frame cue.wav'
python scripts/author_music.py "$wav" --cue
python scripts/project.py "$ArpRoot" "$game" --profile sprite2d --atlas examples/project/relay.atlas.yaml examples/project/relay.png --timed-frame ship0 25 0.25 --timed-frame ship1 26 0.0625 --timed-frame ship2 27 0.125 --particle-slice beacon --view-ppu 4 --cue-wav "$wav"
& "$game/release/MyGame.exe" --animation loop --cue-event 26 --particles 1 --burst-event 26
& "$game/release/MyGame.exe" --animation loop --cue-event 26 --particles 1 --burst-event 26 --frame-seconds 0.125
```

隐藏窗口采样 0、0.125、0.25 秒。看最后一行 JSON：

| 时长来源 | 最后 spriteFrame | firstCueFrame | cues / triggers / spawned |
|---|---:|---:|---|
| 项目中每帧 0.25、0.0625、0.125 秒 | 1 | 12000 | 1 / 1 / 1 |
| 命令行统一覆盖为 0.125 秒 | 2 | 6000 | 1 / 1 / 1 |

firstCueFrame 是离线 48 kHz 混音器在接收该事件时已经处理的采样帧数，cuePeak 应大于 0。它反映的是游戏步进时刻，不保证在两步之间精确调度，也不证明扬声器发声。设备播放见下节。

**查出效果在哪一步发生。** 从上述原版项目运行：

```powershell
$exe = "$game/release/MyGame.exe"
$options = '--animation','loop','--cue-event','26','--particles','1','--burst-event','26','--trace-events'
& $exe @options
& $exe @options --frame-seconds 0.125
```

末行 JSON 的 steps 按 0、1、2 顺序记录。每项的 events 保留 SpriteAnimator 事件顺序，格式是 [类型、从零开始的帧索引、事件 ID]。Loop 和 Completed 不是帧事件。刚开始播放不派发 Frame。cues 是本步接受的音效次数，bursts 是命中的爆发事件次数，spawned 是发射器实际产生的粒子数，不能用一次爆发推断一个粒子。

| 原版步骤 | 秒 | spriteFrame | events | cues / bursts / spawned |
|---|---:|---:|---|---|
| 0 | 0 | 0 | [] | 0 / 0 / 0 |
| 1 | 0.125 | 0 | [] | 0 / 0 / 0 |
| 2 | 0.25 | 1 | [["Frame",1,26]] | 1 / 1 / 1 |

第二条游戏命令中，事件 26 提前到步骤 1；步骤 2 收到事件 27。自己的动画可能在一次推进中跨过多帧，也可能在这段时间内还没到目标帧。检查 events，再对照项目 sprite_binding.h。事件有而 cues 为零，检查 --cue-event；bursts 有而 spawned 少，查 dropped 和容量。spawned 正常却看不见时，核对同一步的渲染实例、切片、位置和排序。

**对照画面。** 在安装版 arp-native-sdk 下使用本包分析器，RenderDoc 工具需在 PATH。--capture-step 只选择截帧时刻，不改变模拟或整段回执。

```powershell
$env:ARP_SPRITE_EXPECT = "project"
$env:ARP_SPRITE_ANALYZER = (Resolve-Path scripts).Path
foreach ($i in 1,2) {
    renderdoccmd capture -w "$exe" @options --capture-step $i --capture "$game/tick$i"
    $env:ARP_SPRITE_CAPTURE = "$game/tick${i}_capture.rdc"
    Start-Process qrenderdoc.exe -ArgumentList ('--python "{0}/analyze_sprite.py"' -f $env:ARP_SPRITE_ANALYZER) -WindowStyle Hidden -Wait
    Get-Content "$game/tick${i}_capture.json"
}
```

第 1 步只有 ship0，第 2 步有 ship1 和 beacon，两次都是一次绘制。省略 --capture-step 默认截第 1 步，不能据此认定第 2 步没有特效。--capture-step 要求隐藏窗口动画、--capture 和有效索引 0..2，否则报 ARP-SPRITE-CAPTURE-STEP。--trace-events 仅用于隐藏窗口动画的离线检查，与 --show 或 --device 同用报 ARP-SPRITE-TRACE-MODE。

**如何迁移。** 换成自己的图集 YAML、PNG 和短音效 WAV。逐项给出 `--timed-frame 切片名 事件编号 秒数`，排列顺序就是播放顺序。每次可选等时的 --frame 或逐帧的 --timed-frame，不能混用。生成的 sprite_binding.h 用同一个精灵 UUID 表示重复使用的切片，每次出现的时长、事件可以不同。粒子切片也要在同一图集中。

**按一次事件读项目。** 在自己的工程中按下面的顺序读，所有入口都在项目文件内。

1. sprite_assets.h 的 SpriteAssets::load 通过 Resource 加载图集、精灵和特效。loadClip 将 sprite_binding.h 的切片身份、时长、事件按顺序组成 SpriteAnimationResource。切片 UUID、数组下标和事件号是三种不同的标识。
2. sprite2d.cpp 的 animator.play 只选中首帧。每次 advance 后遍历 animator.events()，只消费 Frame；一步可能跨过多帧，停在同一帧也不能重复触发。
3. 声音看 FrameCue::start、trigger、step。AudioCuePresenter 把事件号映射到 Resource 的音频视图，混音器停止前必须保留音频资源。粒子看 matches 和 ParticleScene::applyAnimation，按命中次数请求 burst。两者独立订阅同一个事件号。
4. ParticleScene::step 先 fixedUpdate，再提取场景、构建绘制包。Scene2DRenderPipeline::renderGraphFrame 通过 RenderGraph 提交，呈现等待图提交的完成信号。不要为粒子绕过图单独建渲染目标。

**改时长。** 将项目 sprite_binding.h 中第一帧的 0.25 改为 0.125，仍保留第二帧 0.0625，重建后不传覆盖参数：

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/changed"
& "$game/changed/MyGame.exe" --animation loop --cue-event 26 --particles 1 --burst-event 26
```

预期 firstCueFrame=6000、spriteFrame=2。若将建项命令的首帧秒数改为 0，应得到 ARP-PROJECT-ATLAS-SECONDS，改成有限正数再创建。若替换事件后仍用旧的 26，检查 ARP-SPRITE-BURST-EVENT 和 ARP-SPRITE-CUE-EVENT，按实际帧事件同步两处绑定。

**改事件，保持画面节奏。** 恢复首帧 0.25。在 sprite_binding.h 仅将 `"ship1", 26u, 0.0625` 中的 26u 改成 126u，保留原切片和 UUID。重建后使用新目录启动，避免误跑旧版。

```powershell
cmake --build "$game/build"
cmake --install "$game/build" --prefix "$game/rebound"
$exe = "$game/rebound/MyGame.exe"
& $exe --animation loop --cue-event 26  --particles 1 --burst-event 26
& $exe --animation loop --cue-event 26  --particles 1 --burst-event 126
& $exe --animation loop --cue-event 126 --particles 1 --burst-event 126
```

前两次都应在启动检查中失败：先拒绝过期的粒子编号，再拒绝过期的声音编号。最后一次应恢复 spriteFrame=1、firstCueFrame=12000、cues=triggers=spawned=1、cuePeak>0。若命令成功但没有声音，先检查事件是否在本次采样窗口内实际发生；能在完整动画中到达不代表本次已经到达。

**复核画面。** 按外部图集章节的 RenderDoc 流程分别捕获第一组两条启动命令，模式 project。第 2 次提交对应 0.125 秒。逐帧版只有 ship0，UV 像素矩形为 [0,184,44,30]；等时版是 ship1 [44,184,44,30] 和 beacon [182,185,19,23]。换图后按新图集清单核对。

### 动画事件触发音效

在安装版 arp-native-sdk 目录运行。只需要默认图集时，用 `--profile sprite2d` 创建项目，运行 `& "$game/release/MyGame.exe" --animation loop --cue-event 102`。预期 cues=1、firstCueFrame=6000、cuePeak=0.25。以下演示换成自己的 PNG、图集和音效：

```powershell
$game = Join-Path $Workspace "Frame Sounds"
$wav = Join-Path $Workspace "Ship cue.wav"
python scripts/author_music.py "$wav" --cue
python scripts/project.py "$ArpRoot" "$game" --profile sprite2d --atlas examples/project/relay.atlas.yaml examples/project/relay.png --frame ship0 25 --frame ship1 26 --frame ship2 27 --frame ship1 28 --view-ppu 4 --particle-slice beacon --cue-wav "$wav"
& "$game/release/MyGame.exe" --animation loop --particles 1 --burst-event 26 --cue-event 26
& "$game/release/MyGame.exe" --animation loop --particles 1 --burst-event 26 --cue-event 27
& "$game/release/MyGame.exe" --animation loop --cue-event 99
```

用已有 WAV 时跳过 author_music.py。图集与音效经各自的 Resource 导入器校验后再创建项目。发布目录只需要 assets/cue.arpaudio，不需要源 WAV。sprite2d 只处理一次性音效，背景音乐与循环区间见[用自己的 WAV](#用自己的-wav)。

1. 前两次都在第二次采样触发一组粒子（triggers=1）。声音由 26 改到 27，cues 都为 1，firstCueFrame 从 6000 变为 12000。默认离线混音 48 kHz，每步 0.125 秒，三步共 18000 个立体声音频帧。firstCueFrame 是提交声音时的混音帧位置，不是波形第一个非零采样。用 28 运行时还没进入第四个动画帧，cues=0、cuePeak=0。
2. 最后一条应报 ARP-SPRITE-CUE-EVENT。选择非零且能进入的事件；once 不会重新进入首帧。循环包误用会报 ARP-SPRITE-CUE-LOOP。不要用当前切片名决定发音，ship1 在这段动作里会出现两次。
3. 需要实际听到声音，在第一条游戏命令后加 `--device`，检查 device=true、cues=1；连续预览再加 `--show`。设备回调与离线 render 互斥。设备模式不提供离线峰值或采样位置，设备不可用时报 ARP-SPRITE-CUE-DEVICE。
4. 移植时查 sprite2d.cpp 的 FrameCue 和 Frame 分支。ResourceManager 持有 PCM，AudioCuePresenter 只借用视图。按进入事件逐次 present，在销毁资源前结束混音器和回调。一个游戏步内跨多帧时，这些事件一起交给混音器，不提供步内的采样级调度。

### 动画事件触发粒子

使用上面的 Custom Atlas 或 Frame Sounds 项目，把发射绑定到 ship1 的第一次出现，再只改事件 ID：

```powershell
& "$game/release/MyGame.exe" --animation loop --particles 1 --burst-event 26
& "$game/release/MyGame.exe" --animation loop --particles 1 --burst-event 28
& "$game/release/MyGame.exe" --animation loop --particles 1 --burst-event 26 --show
```

同一张 ship1 对应两个不同的进入事件。三次采样只到 ship2，所以第一条 triggers=1、spawned=1，第二条均为 0；持续预览时两种绑定都会在相应时刻触发。在第二次采样捕获，前者应同时出现 ship1 和 beacon 的矩形，后者只有 ship1。把事件改成 99 应报 ARP-SPRITE-BURST-EVENT。检查 sprite_binding.h 的事件列，不要按图集里的切片顺序猜事件号。

不传图集参数的默认 sprite2d 项目改用 `--animation loop --particles 1 --burst-event 102`。在 sprite2d.cpp 的 Frame 分支按事件计数，ParticleScene::applyAnimation 更新精灵并发射，step 提取同一场景再交给 RenderGraph。若只播一次，初始帧不会产生进入事件。

负例：用新目录把 beacon 改为 missing，应报 ARP-ATLAS-SLICE-MISSING，修正切片名后再创建。移走发布副本 assets/atlas.png，应报 ARP-SPRITE-ATLAS；从项目重新安装，不能用默认图集补缺。

### 从 Sky Relay 提取单项练习

不需要运行整局或复制航线。在安装版 arp-native-sdk 目录下，把 `$ArpRoot` 和 `$Workspace` 分别设为安装根与可写工作区的绝对路径。先用同一个项目分开观察动画与粒子：

```powershell
$game = Join-Path $Workspace "Sprite Lab"
python scripts/project.py "$ArpRoot" "$game" --profile sprite2d
& "$game/release/MyGame.exe" --animation loop
& "$game/release/MyGame.exe" --animation once
& "$game/release/MyGame.exe" --animation loop --frame-seconds 0.25
& "$game/release/MyGame.exe" --particles 1
```

| 修改目标 | 看项目中的哪里 | 保持其他输入不变时的结果 |
|---|---|---|
| 角色循环或只播一次 | sprite2d.cpp 中的 sequence 与事件消费 | loop 在三帧后回到第 0 帧，loops=1。once 停在第 1 帧，completionEvents=1。 |
| 改动画节奏 | 同一处的帧时长，先用命令行对照 | 第二个采样点是 0.125 秒。默认时长显示右切片，改为 0.25 秒仍显示左切片。不要用最后一帧的 JSON 反推中间帧。 |
| 接取时发出火花 | spark.yaml 的 spriteId、寿命、图层，和 sprite2d.cpp 的发射调用 | 一次发射后 spawned=1、retired=1、alive=0。末帧没有存活粒子是正常结果，第二帧可见。 |

负例：对 loop 追加 `--event-budget 1` 应报 ARP-2D-ANIMATION-EVENT-CAPACITY，恢复到 2；把粒子数改为 0 应报 ARP-SPRITE-BURST，恢复到 1。需要验证提示音时用[音频项目](#音频项目)单独运行 `--event 2`，观察左右声道均为 0.03125；无效事件 99 应报 ARP-SOUND-EVENT。此处是离线混音。

回到[整游戏接线](#练习一次接取如何触发四个系统)时，按固定步消费一次得分 cue，把同一事件交给发射器与声音。动画由时间推进，不要把循环事件当作得分事件。改素材时保留 Resource 身份与类型，渲染仍走 RenderGraph。

### 调整图集和粒子

粒子：在 sprite2d 项目目录运行 `./release/MyGame.exe --particles 300`，预期 spawned=256、dropped=44、retired=256。切换至 --particles 1 --world 使中间帧 X 由 0.5 变为 0。特效源 spark.yaml 与图集一同安装到 assets；修改后重新安装。详见[粒子 Skill](../../../arp-vfx/SKILL.md)。

创建 `--profile sprite2d` 后，在项目目录运行 `./release/MyGame.exe --animation loop`，三帧后应为 spriteFrame=0、loops=1、lastEventId=101。替换成 once 则停在末帧，completionEvents=1。loop 追加 --event-budget 1 会在回环时报 ARP-2D-ANIMATION-EVENT-CAPACITY，至少需 2。编辑 sprite_binding.h 调整顺序与事件，在 sprite2d.cpp 的 sequence 中修改时长，详见[序列帧制作](../../../arp-animation/SKILL.md)。

使用自制 Slang 工件时运行 `python scripts/project.py "$ArpRoot" "$Workspace/Custom Sprite" --profile sprite2d --shaders "$Workspace/Tinted Shader"`。输入目录须包含同一次发布的 scene_2d_sprites.slang、.spv、.metal、.wgsl、.reflection.yaml、.artifact-set.yaml；缺文件报 ARP-PROJECT-SHADER-MISSING。省略 --shaders 时使用 SDK 同名套件。项目持有 shaders 副本，更新项目工件后重新执行 cmake --install，发布目录不再引用原始输入路径。

从 Skill 目录用 `python scripts/project.py "$ArpRoot" "$Workspace/Game" --profile minimal`，将最后一个参数换成任一模板名。输出目录须不存在；重复创建报 ARP-PROJECT-EXISTS。运行 release/MyGame.exe 应输出 ARP-GAME-READY 和模板名。physics2d 输出正向位移，scene3d 输出 z=5，mixed 输出 value=42。

## 独立 Vulkan 宿主

```powershell
python scripts/project.py "$ArpRoot" "$Workspace/Sprite Project" --profile sprite2d
& "$Workspace/Sprite Project/release/MyGame.exe" --camera-x 0.5
& "$Workspace/Sprite Project/release/MyGame.exe" --clear
```

独立运行不需要 Player。默认三帧后退出，--show 持续显示。第一条运行预期 Scene2D、draws=1、screenX=256；第二条 ProjectClear、draws=0。传 --camera-x nan 应报 ARP-SPRITE-CAMERA。换图时保持 atlas.yaml 和 PNG 一致，修改 sprite_binding.h 中的图集 UUID 与切片绑定。移走发布副本 shaders/scene_2d_sprites.spv，默认精灵路径必须报 ARP-SPRITE-PIPELINE；从项目重新安装同版完整工件。捕获参考 [渲染 Skill](../../../arp-rendering/SKILL.md)。

## 输入与物理

### 从菜单焦点到场景事件

在本包执行，$game 为新目录。这个回放不绘制按钮，检查的是 UI 焦点、动作和场景组件的实际投递。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile controls
& "$game/release/MyGame.exe" --route
& "$game/release/MyGame.exe" --route-full
```

第一条回放打印 `{"menu":0,"down":1,"held":1,"up":1}`。数字是 RoundInput::onEvent 收到 Begin 的累计次数，不是键值。按下面的顺序读 controls.cpp：

1. replay 绑定 start；routeClick 创建可聚焦的按钮和场景里的 RoundInput。先更新场景使组件启动，再派发消息。
2. 点击按钮后输入 Enter。routeKeys 把 dispatchFrame 返回的 eventConsumption 和原帧一起传给 beginFrame，不能先删掉被消费的事件。按钮持有焦点时组件未收到 Begin。
3. cancelInput 后重新按下 Enter。只在 pressed("start") 时向场景对象 ID 投递一次 Begin；在宿主确定的派发边界调用 dispatchEvents。按住时即使窗口没有新消息，也要让输入系统处理空帧。释放时不再投递。
4. --route-full 故意用 Ready 占满一个事件槽，应退出 1 并报 ARP-INPUT-SCENE-QUEUE。把练习中的 configureEventCapacity(1) 改成 2，重建并重新发布，再运行 --route-full，应得到同一份 0、1、1、1 结果。实际项目按同一派发边界的最大发送量规划容量，失败时不可假定已送达。

迁移到 [玩法与存档](#玩法与存档) 的 gameplay 项目时，将投递目标换成该场景的 Round 对象，**替换** runRound 中主动投递 Begin 的步骤，不能保留两个发送方。Round 在处理结束事件时入队的 RoundCleared 由下一次派发结算。不要跨场景保留组件指针。两个模板可独立构建，并不互相运行。

### 窗口与设备回放

```powershell
python scripts/project.py "$ArpRoot" "$Workspace/Controls" --profile controls
& "$Workspace/Controls/release/MyGame.exe" --check
& "$Workspace/Controls/release/MyGame.exe" --devices
```

回放应得到 x=0.1、y=-0.05、uiConsumed=true。修改项目 controls.cpp 中的速度后重建，按固定步长核对位移。传 --bad-binding 应报 INPUT-BINDING-KIND；--bad-routing 报 INPUT-CONSUMPTION-COUNT-MISMATCH。--devices 使用隐藏窗口，返回 connected 和 touchCapacity，不把零设备视为真实手柄和触屏已验收。按 [arp-input](../../../arp-input/SKILL.md) 接入设备采样。

### 窗口消息与焦点

在本 Skill 目录验证上面生成的 controls 项目，Windows 下无需手动切窗口：

```powershell
$game = "$Workspace/Controls"
python scripts/verify_window.py --exe "$game/release/MyGame.exe"
python scripts/verify_window.py --exe "$game/release/MyGame.exe" --wrong-key
```

在 controls.cpp 的 windowProbe 中，初始化时用窗口 ID 绑定 InputSystem，逐帧将 pumpEvents 的结果经 applyWindowInputToInputFrame 交给 beginFrame。移植到真实游戏时直接用主循环驱动，去掉标准输入同步。第一条验证应返回 lost.released=1、regained.held=0、newPress.pressed=1。第二条仍用改键前的 D，应报 ARP-INPUT-PROBE-STATE pressed；将投递键与 rebindAction 对齐。脚本向本项目的隐藏窗口投递消息，不证明物理设备或桌面焦点切换已验收。

## 晚到的计分回调

从安装版 arp-native-sdk 目录运行。已有本版 gameplay 工程时跳过第一条。

```powershell
python scripts/project.py "$ArpRoot" "$game" --profile gameplay
& "$game/release/MyGame.exe" --pending deliver
& "$game/release/MyGame.exe" --pending replace
& "$game/release/MyGame.exe" --pending expired
& "$game/release/MyGame.exe" --pending full
```

看项目 gameplay.cpp 的 pendingReward。deliver 给原接收者加 12 分。replace 先注销再登记新接收者，虽然复用了同一槽位，但旧代次解析失败。expired 释放整个接收表，弱引用锁定失败。两者都应输出 `{"delivered":0,"original":0,"replacement":0}`。full 未注销就申请第二个槽，进程退出 1 并报告 CORE-POOL-CAPACITY；改用 replace 先注销。

把 pendingReward 的 award 改成 25，重新构建安装。只有 deliver 的 original 应改为 25。回调在场景线程执行，不能把弱引用当成线程同步，也不要跨场景保存句柄或捕获组件裸指针。

## 玩法与存档

从本 Skill 目录创建项目，工作区选择未使用的存档路径：

```powershell
python scripts/project.py "$ArpRoot" "$Workspace/Round Game" --profile gameplay
& "$Workspace/Round Game/release/MyGame.exe" --check
& "$Workspace/Round Game/release/MyGame.exe" --save "$Workspace/Round Score.yaml" 37
& "$Workspace/Round Game/release/MyGame.exe" --resume "$Workspace/Round Score.yaml"
```

--check 预期 phase=Cleared、starts=1、uiTicks=2、liveTimers=0。保存成功看最后一行 committed=true；恢复应为 scene=Results、points=37。改 37 为 83 再验证。0 分会报 ARP-ROUND-POINTS。仅在测试存档中把 contractVersion 改为 2，再次保存必须报 ARP-SAVE-UNSUPPORTED-CONTRACT，不能覆盖旧数据。替换玩法时修改项目 gameplay.cpp 的 Round 规则、计时和 Score 接收逻辑；修改存档格式时同步更新 RoundScore 并显式迁移。程序只读写指定的存档，不依赖启动目录或 SDK。

### 续局与存档保护

在上面的 gameplay 项目中，令 $game 指向工程根目录。使用尚未使用的测试路径：

```powershell
$slot = Join-Path $Workspace "Progress.yaml"
& "$game/release/MyGame.exe" --save "$slot" 83
& "$game/release/MyGame.exe" --continue "$slot" 14
& "$game/release/MyGame.exe" --resume "$slot"
```

--continue 在 Results 读回 83，销毁旧场景，再将数值交给 Round。Score::onStart 初始化已有分数，下一次派发 RoundCleared 后才加上 14，最后提交 97。再用 --continue 指定奖励 9999，必须报 ARP-ROUND-TOTAL-LIMIT；--resume 应仍为 97。若文件在读取后被修改，saveIfUnchanged 以原始字节检查并报告 ARP-FILE-PRECONDITION-CHANGED。此机制不能替代写入者互斥，不要自动重试奖励。修改玩法时改 gameplay.cpp 的事件逻辑及 RoundScore 校验，不让场景引用跨进程。

## 动画项目

skinned 模板要求提供带皮肤和动画的 GLB。以下例子使用场景 0、片段 Rise、1 秒上移 4 个单位的公开项目输入，工作目录为本 Skill。自有模型需替换输入、索引、片段名和预期数据。

```powershell
python scripts/author_rig.py "$Workspace/Rise.glb" --height 4
python scripts/project.py "$ArpRoot" "$Workspace/Rig Game" --profile skinned --rig "$Workspace/Rise.glb"
& "$Workspace/Rig Game/release/MyGame.exe" --inspect 0
& "$Workspace/Rig Game/release/MyGame.exe" 0 Rise 0.5
```

首次用新路径制作样本，已有模型跳过制作步骤。目录输出 `type=arp.rig/1`，clips 按导入顺序列出名称、秒数和通道数。不要根据文件名选择动作。将制作参数换成 `--height 4 --lift 8` 并用新路径重建，目录应列出 Rise（1 秒）和 Lift（2 秒）。采样不存在的片段返回 ARP-RIG-SAMPLE。目录按指定场景导入，不加载或检测其他场景。该项目通过 ARP::Game 取得 JSON 头和依赖，项目不需要自行寻找第三方 include 路径。

预期最后一行 JSON 包含 sampleY=2、clips=1，含义为首顶点第一个关节槽的蒙皮矩阵作用于原点的 Y 值。制作样本见 [arp-animation](../../../arp-animation/SKILL.md)。缺少 --rig 时创建报 ARP-PROJECT-RIG-MISSING。发布包含 assets/rig.glb。把发布副本中的该文件改为无效内容，运行应非零退出并报 ARP-RIG-IMPORT；恢复项目原件后重新安装。此模板用命令行读回 CPU 姿态，不创建窗口。

### 运行中替换同一角色

以同名动作、1 秒上移 6 个单位的 Rise6.glb 为候选。在同一进程中先加载发布包的角色，再请求同 UUID 的候选：

```powershell
& "$Workspace/Rig Game/release/MyGame.exe" --reload "$Workspace/Rise6.glb" 0 Rise 0.5
```

预期 reload=committed、initialY=2、sampleY=3、generation=previousGeneration+1。换成原件时返回 unchanged，代际不增加。将候选换成损坏文件或不含 Rise 的有效动画文件，预期退出 1，标准错误报 ARP-RIG-RELOAD，JSON 为 rejected、sampleY=2、代际不变。后一种情况还应报 RESOURCE-TRANSACTION-ADMISSION-REJECTED。修复候选的导出或动作名后重试；这个命令不覆盖发布文件。

## 从资源类型选项目

先确认输入是制作源还是发行封包。表中的入口均通过 ARP::Game 消费。制作先完成 Resource 导入或 Cook，运行时用资源标识和内容版本绑定；导入路径不能替代已发布资源的 UUID。

| 输入和目的 | 模板与接口 | 第一次修改与判断 |
|---|---|---|
| 单个 GLB，核对材质和内嵌图像 | [静态材质模型](#静态材质模型)，scene3d，mesh_asset_resources.h 和 gltf_material_resources.h | 先检查纹理接纳，再按材质槽位查资源 ID，不根据图片顺序猜绑定。 |
| 角色 GLB，替换动作 | [骨骼动作混合](#骨骼动作混合)，skinned，mesh_asset_resources.h 与 skinned_mesh_player.h | 比较动作名、骨架与采样姿态。替换被拒绝时不能推进资源代际。 |
| 已封包贴图，查询并加载 | [异步贴图项目](#异步贴图项目)，cooked，cooked_resource.h、resource_manager.h 与 resource_domain.h | 用 --catalog 返回的 UUID，比较内容版本和释放结果。 |
| 材质和贴图依赖 | [按材质依赖加载](#按材质依赖加载)，cooked，prefab_asset_resources.h 与 resource_domain.h | 选材质 UUID；额外持有的贴图租约不应随材质释放。 |
| 多块贴图，视口移动 | [按视口流送](#按视口流送)，cooked，2d/scene_2d_streaming.h 与 resource_domain.h | 调整驻留预算，区分容量不足和资源类型不匹配。 |

以上资源头在 resource/ 下，skinned_mesh_player.h 在 animation/ 下。路径及分组见[公开清单](../../references/public.json)。贴图加载成功不等于 GPU 已显示；绘制时仍须让 RenderGraph 管理渲染过程的资源。

## 重发关卡与资源包

从安装版 arp-native-sdk 目录执行，$ArpRoot 指向开发包，$Workspace 是已有的外部工作目录。每次建项和发布选择新路径。--publish 会执行工程构建和暂存程序，只对可信项目运行。以下检查均为 CPU 加载，不需要窗口，不代表画面已验证。

**文件关卡和依赖包。** 选择 levels 或 levelpack。首次运行后修改工程副本，再发布。

```powershell
$profileName = "levels"
$game = "$Workspace/$profileName project"
$out = "$Workspace/$profileName delivery"
python scripts/project.py "$ArpRoot" "$game" --profile $profileName
if ($LASTEXITCODE) { throw "Create failed" }
python scripts/project.py "$ArpRoot" "$game" --profile $profileName --publish "$out" --receipt
if ($LASTEXITCODE) { throw "Publish failed" }
& "$out/MyGame.exe"
```

- levels 比对 station.yaml 和 garden.yaml 的发行字节，再恢复两个关卡并切换。修改 garden.yaml 中出生点 translation.fields.x 为 9，预期 ARP-LEVELS-READY from=-3 to=9 generation=2 released=2。用 station.yaml 内容替换 garden.yaml 后重发，应报 ARP-SCENE-ASSET-CONTRACT，恢复正确的场景 UUID 和出生点。
- levelpack 用 PackLevel 生成 Gallery.arpkg，再从暂存目录同步和异步恢复同一个场景与材质。修改 pack_level.cpp 中 finish.roughnessFactor 为 0.75f，预期 ARP-LEVELPACK-READY entries=2 roughness=0.75。运行 `& "$out/MyGame.exe" --async` 应只有一次成功提交。将创建对象的 Pedestal 改成 Stand 应报 ARP-PACK-BINDING，恢复宿主实际查找的对象名。构建工具不随游戏交付。

**制作并重发贴图包。** 用本包工具从示例 PNG 生成已声明为线性、不透明的测试贴图。自己的素材按实际采样与透明度约定选择参数。

```powershell
$id = "20c4ae28-245f-488f-bc55-299187a18227"
$game = "$Workspace/Texture build"
$out = "$Workspace/Texture delivery"
./tools/arp_texture_cook.exe examples/atlas.png "$Workspace/Loose" $id linear opaque
if ($LASTEXITCODE) { throw "Cook failed" }
./tools/arp_resource_cook.exe --pack "$Workspace/Loose" "$Workspace/Packed Texture"
if ($LASTEXITCODE) { throw "Pack failed" }
python scripts/project.py "$ArpRoot" "$game" --profile cooked --delivery "$Workspace/Packed Texture"
if ($LASTEXITCODE) { throw "Create failed" }
python scripts/project.py "$ArpRoot" "$game" --profile cooked --publish "$out" --receipt
if ($LASTEXITCODE) { throw "Publish failed" }
& "$out/MyGame.exe" --check-package
& "$out/MyGame.exe" $id
```

检查结果为 arp.cooked-binding/1，随后单贴图返回 released=true。建项写入项目根的 cooked.binding.json，只记录 UUID、类型、schema 和带用途的依赖，不进发行包。重发时同时替换 catalog.arpbin 和 payload.arpbin。内容版本可变；改变 UUID、类型、schema 或材质依赖会报 ARP-PROJECT-COOKED-BINDING。暂存程序从自身 assets 读取并逐项加载、检查依赖和释放。

1. 在副本中只替换 payload.arpbin 为不同内容的同长度载荷。--catalog 仍可能成功；--check-package 应报 ARP-COOKED-LOAD。恢复同次封包的两个文件，再重发至新目录。
2. 有意改变绑定时，用 `./tools/arp_cooked_texture.exe --input "$game" --check-package` 核对新清单中的资源身份、expectedType 和 usage。与项目需求逐项确认后才将该 JSON 作为新 cooked.binding.json。不要自动更新基线以跳过检查。旧宿主不支持此命令时，使用新版模板迁移。

## 异步贴图项目

输入为 [arp-resources](../../../arp-resources/SKILL.md) 已发布的单贴图封包目录。以下从本 Skill 目录创建独立工程，再从发行目录查询真实 UUID，验证加载后的内容版本和租约释放：

```powershell
$game = Join-Path $Workspace "Texture Game"
python scripts/project.py "$ArpRoot" "$game" --profile cooked --delivery "$Workspace/Packed Texture"
$exe = "$game/release/MyGame.exe"
$catalog = & $exe --catalog | ConvertFrom-Json
if ($LASTEXITCODE -ne 0 -or $catalog.type -cne 'arp.cooked-catalog/1') { throw 'Catalog unavailable' }
$textures = @($catalog.entries | Where-Object resourceType -CEQ TextureResource)
if ($textures.Count -ne 1) { throw 'Bind the intended texture UUID explicitly' }
$entry = $textures[0]
$actual = & $exe $entry.resourceId | ConvertFrom-Json
if ($LASTEXITCODE -ne 0 -or !$actual.released -or $actual.version -cne $entry.contentVersion) { throw 'Texture mismatch' }
$actual
```

模板只部署 catalog.arpbin、payload.arpbin 和运行程序所需文件。缺少封包文件时创建报 ARP-PROJECT-DELIVERY-MISSING。样例预期 rgbaBytes=512、released=true。替换资源时同步替换项目根的两个文件，重新安装到新目录，用新 UUID 与 version 核对结果。错误身份报 ARP-TEXTURE-NOT-FOUND；在发布副本中仅改动贴图载荷内容应报 ARP-TEXTURE-LOAD。不要绕过 Resource 加载原始 PNG。

查询走 CookedResourceLoader::plan，输出的 dependencies 含依赖 UUID、预期类型和用途；实际载荷由后续 acquireAsync 验证。尝试 `& $exe ([guid]::NewGuid().ToString())` 应报 ARP-TEXTURE-NOT-FOUND。多贴图包按应用显式指定的 resourceId 与 resourceType 筛选，并拒绝零匹配或多匹配。目录顺序不表示业务用途。

### 按材质依赖加载

输入为[资源管理](../../../arp-resources/SKILL.md)“材质与底色贴图”中制作的 Palette 封包，或具有相同绑定的项目输入。包中有多张纹理，先定位材质，不能按贴图列表顺序选取。

```powershell
$game = Join-Path $Workspace "Material project"
python scripts/project.py "$ArpRoot" "$game" --profile cooked --delivery "$Workspace/Palette"
$exe = "$game/release/MyGame.exe"
$catalog = & $exe --catalog | ConvertFrom-Json
$materials = @($catalog.entries | Where-Object resourceType -CEQ MaterialResource)
if ($materials.Count -ne 1) { throw "Bind a specific material UUID" }
$material = $materials[0]
$bindings = @($material.dependencies | Where-Object usage -CEQ 'texture/baseColor')
if ($bindings.Count -ne 1 -or $bindings[0].expectedType -cne 'TextureResource') { throw "Invalid base color" }
$result = & $exe --material $material.resourceId | ConvertFrom-Json
if ($LASTEXITCODE -or !$result.retained -or !$result.released -or $result.baseColorTextureId -cne $bindings[0].resourceId) { throw "Binding mismatch" }
$result
```

cooked.cpp 中 inspectMaterial 用 ResourceDomain::acquire 加载材质，核对 baseColorTextureId 对应的依赖在独立申请前就已经 Ready。随后单独持有底色贴图的租约，释放材质并 collect。贴图仍可读，释放最后一份租约后回到 Declared，关闭资源域。样本预期 rgbaBytes=512、srgb=true；用改绑后的 Palette B 应变为 false。不要把同步冷加载放进帧循环。未绑定底色时检查 ARP-MATERIAL-BASE-COLOR，传入贴图 UUID 则报 ARP-MATERIAL-NOT-FOUND。本例不证明 GPU 资源已上传。

### 按视口流送

项目输入 Grid Pack 是包含下列三个贴图 UUID 的封包，制作方法见 [arp-resources](../../../arp-resources/SKILL.md)。UUID 顺序对应左、中、右三块。

```powershell
python scripts/project.py "$ArpRoot" "$Workspace/Grid Game" --profile cooked --delivery "$Workspace/Grid Pack"
& "$Workspace/Grid Game/release/MyGame.exe" --stream 2 b142bd69-8598-4cc5-921d-29745064eb4e b142bd69-8598-4cc5-921d-29745064eb4f 3c1346f6-4836-45b6-b9a1-823295449887
```

预期 loads=4、keeps=2、unloads=4、peak=2、released=true。将预算 2 改为 1 会报 ARP-STREAM-PLAN，恢复预算后重试。替换地图时同步修改 cooked.cpp 中的分块绑定、世界范围、视口路径和预算。本例测 CPU 资源驻留，不提交绘制。

**调换左右块。** 用下面的命令核对显式绑定，不按目录顺序或文件名推断位置。换包时从自己的关卡数据提供三个 UUID，不能拿查询结果的前三项代替。

```powershell
$exe = "$Workspace/Grid Game/release/MyGame.exe"
$left = 'b142bd69-8598-4cc5-921d-29745064eb4e'
$middle = 'b142bd69-8598-4cc5-921d-29745064eb4f'
$right = '3c1346f6-4836-45b6-b9a1-823295449887'
$catalog = & $exe --catalog | ConvertFrom-Json
if ($LASTEXITCODE -or $catalog.type -cne 'arp.cooked-catalog/1') { throw 'Invalid catalog' }
foreach ($first in $left,$right) {
    $last = if ($first -ceq $left) { $right } else { $left }
    $expected = @($catalog.entries | Where-Object { $_.resourceId -ceq $first -and $_.resourceType -ceq 'TextureResource' })
    if ($expected.Count -ne 1) { throw 'Invalid texture binding' }
    $result = & $exe --stream 2 $first $middle $last | ConvertFrom-Json
    if ($LASTEXITCODE -or !$result.released -or $result.version -cne $expected[0].contentVersion) { throw 'Invalid first chunk' }
    $result
}
& $exe --stream 2 $left $middle $left
```

最后一条应报 ARP-STREAM-DUPLICATE，恢复右块绑定再运行。两次成功结果的 version 分别对应各自的首块；内容相同的块不保证版本不同。cooked.cpp 的 TextureWindow::moveTo 在卸载区归还租约、collect 后才请求新区。acquireAsync 只接纳请求；在资源域所属线程 dispatchFor，回调把结果和租约交给槽位。示例 CLI 会等待完成，游戏循环应跨帧派发。读取贴图期间持有租约，最后移出整个地图并关闭域。

## 建项回执与干净重发

在安装版 arp-native-sdk 目录执行。以下为 Windows 示例，$ArpRoot 为 SDK 绝对路径，$game 为尚不存在的项目路径。仅构建可信工程，CMake 会执行其中的构建规则。

```powershell
$created = python scripts/project.py "$ArpRoot" "$game" --profile component --receipt | ConvertFrom-Json
if ($LASTEXITCODE -ne 0 -or $created.type -ne 'arp.project-build/1') { throw "create failed" }
& (Join-Path "$game/release" $created.package.entry) --motion replace
```

预期 positions=1,1,2,1 live=0。host 和 script 相对项目根，纯 C++ 项目的 script 为 null。在项目 logic.arp 里把 `4.0 * dt` 改为 `8.0 * dt`。可以把工程源文件与素材搬到新位置，更新 $game，无需原来的 build 和 release。SDK 更换位置后也要更新 $ArpRoot。

```powershell
$out = Join-Path $game 'changed'
$published = python scripts/project.py "$ArpRoot" "$game" --profile component --publish "$out" --receipt | ConvertFrom-Json
if ($LASTEXITCODE -ne 0 -or $published.type -ne 'arp.project-build/1') { throw "publish failed" }
& (Join-Path $out $published.package.entry) --motion replace
```

改动后应为 positions=2,2,4,2 live=0。未修改则与原版相同。package.entry 和 package.files 都相对实际发行目录（首次为项目下 release，重发为 $out）。回执只列安装结果，不保证运行成功。交付整个目录，并在独立环境运行。标准输出只含成功回执，构建日志在标准错误；先看退出码，不能把含日志当作失败。

--publish 在临时目录重新配置、编译和安装，只使用当前项目文件与指定 SDK，不依赖原始制作用素材，不覆盖旧包。与 --lesson、--check、--list-profiles 或导入参数不能混用。ARP-PROJECT-PUBLISH-OUTPUT 表示目录已存在或位置不允许，换到 SDK、旧 build 和旧 release 之外的新目录。ARP-PROJECT-SOURCE-MISSING 先核对模板名和源文件。ARP-PROJECT-CONFIGURE、BUILD、INSTALL 分别检查 CMake 配置、编译和部署日志；例如逻辑脚本含保留分隔符会报 ARP-PROJECT-SCRIPT-DELIMITER。修正后重试原命令。

### 重发模型与骨骼动画

Windows，在安装版 arp-native-sdk 目录执行。$ArpRoot 是安装根，$Workspace 是可写目录，工程和发布目录须尚不存在。--publish 只用于可信项目，会执行暂存的 MyGame.exe 做 CPU 资源检查。以下示例不使用引擎源码、旧构建或外部播放器：

```powershell
$game = Join-Path $Workspace "Actor"
$out = Join-Path $Workspace "Actor release"
python scripts/author_rig.py "$Workspace/Wave.glb" --character
python scripts/project.py "$ArpRoot" "$game" --profile pbr3d --model "$Workspace/Wave.glb" --model-clip Wave
python scripts/project.py "$ArpRoot" "$game" --profile pbr3d --publish "$out" --receipt
& "$out/MyGame.exe" --check-model --clip Wave
& "$out/MyGame.exe" --clip Wave --time 0.5 --joint-point Arm -1 0 0.25
```

预期检查返回 ARP-MODEL-READY skinned，第二次运行的 modelPoint 约为 [-1.15919, 2.28904, 0.25]。--check-model 校验 GLB、五贴图材质、资源版本、骨骼和动作起始姿态，随后退出，不验证最终着色或运动表现。可把 --clip Wave 改成 --clip Missing 复现 ARP-PBR-CLIP。

**换动作。** 将新的场景 0 GLB 放入项目的 model.glb，运行 `./tools/arp_skinned_sample.exe --input "$game/model.glb" --inspect 0` 查 clips。用实际名称更新项目根 model.binding.json 的 clip，然后重新发布到新目录。原工程配置为 `{"type":"arp.pbr-model/1","clip":"Wave","terrain":false}`。这份清单只用于项目重发，不进发行包。移走原始 GLB 和旧 build、release 之后仍可重发。运行时仍显式传 --clip，不猜第一个片段。若只替换同骨架动画并保留挂点，还要按“重新导入发行素材”验证骨架兼容性。

**其他模板。**

- 静态 pbr3d 的 clip 为 JSON null，--check-model 不传 --clip，预期 ARP-MODEL-READY static。terrain 为布尔值，必须与工程的 terrain.arpkg 一致。开启地形仅允许单材质、静态模型。见[重发地形与落地检查](#重发地形与落地检查)。
- dock3d 用 pilot_binding.h 选择场景、动作和脚底锚点。重新发布后用 --check-model 检查 pilot.glb 和 deck.glb，预期 ARP-MODEL-READY dock。将角色换成只含 Reach 的模型而保留 Wave 绑定会报 ARP-PBR-CLIP，修复绑定再发布。用 --replay cross 验证游戏。
- scene3d 使用 plant.glb，--publish 调用 --scene 验证静态场景和引用的贴图，输出 ARP-GAME-READY scene3d。它不要求五贴图 PBR。

**诊断和旧项目。** ARP-PROJECT-PBR-BINDING 表示清单缺失或格式错误。旧项目按原建项参数恢复清单，不从文件名推断资源类型。ARP-PROJECT-PBR-CLIP 检查名称、时长、唯一性和地形互斥；ARP-PROJECT-PBR-MATERIAL 后看实际缺失的纹理槽。ARP-PROJECT-MODEL 表示暂存宿主拒绝模型或不支持自检。旧版 pbr3d 或 dock3d 可在新目录生成同模板，合并相应 cpp 的 --check-model 分支，保留自己的资源绑定。ARP-PROJECT-PUBLISH-MEDIA 检查安装文件名和字节。失败不生成新发行目录。

### 独立检查粒子和动画

Windows，在安装版原生 Skill 目录执行。$Workspace 为可写的外部目录。仅构建、发布和运行可信项目。

```powershell
$game = Join-Path $Workspace "Animation bindings"
$out = Join-Path $Workspace "Animation release"
python scripts/project.py "$ArpRoot" "$game" --profile sprite2d
& "$game/release/MyGame.exe" --check-sprites
python scripts/project.py "$ArpRoot" "$game" --profile sprite2d --publish "$out" --receipt
& "$out/MyGame.exe" --check-sprites
```

两次检查均应以退出码 0 返回单行 ARP-SPRITE-PACKAGE-READY。--publish 先比对安装前后的图集、效果配置等文件，再从暂存程序所在目录加载资源。即使省略 --receipt 也会执行。失败时保留旧目录，不发布新包。可单独移动整个发行目录后重试；不需安装 SDK 或 Player。

- **sprite2d、mixed2d**：sprite_binding.h 的 particleSlice 是图集切片名称，spark.yaml 中的 spriteId 是该切片对应的 SpriteResource UUID，不能填成图集 UUID。sprite_assets.h 的 SpriteAssets::checkPackage 复用 load 和 loadClip，检查所有已编译帧、切片身份、动画时长、特效与精灵依赖。
- **skyrelay**：skyrelay.cpp 的 loadAssets 使用 relay.atlas.yaml、relay.png、relay.trail.yaml，绑定 spark 及四个动画帧，也会核对同一加载流程的音频、文字资源。--check-sprites 不开启窗口或音频设备，不写存档，不证明画面、发射数量或脚本玩法正确。

**失败练习。** 在 sprite2d 项目的 spark.yaml 中把 lifetimeSeconds 改成 0，换一个新输出目录重发。预期 ARP-PROJECT-SPRITES 和 ARP-2D-EFFECT-PROPERTIES；恢复原值再试。直接改动项目源文件不会改变旧发行包。

| 诊断 | 修复 |
|---|---|
| ARP-PROJECT-MEDIA-MISSING / ARP-PROJECT-PUBLISH-MEDIA | 检查效果文件名和 CMake 安装目标。前者为源文件缺失，后者为发布文件缺失或内容变化。 |
| ARP-SPRITE-SLICE / ARP-SPRITE-SLICE-ID | 检查 particleSlice 与动画帧的切片名、重复使用的 UUID 是否始终指向同一切片。 |
| ARP-2D-EFFECT-CONTRACT / RELAY-TRAIL | 核对 type、contractVersion、resourceId、spriteId。使用对应宿主的效果与粒子精灵 ID，不在两个模板间直接互换 YAML。 |
| ARP-2D-EFFECT-YAML / ARP-2D-EFFECT-PROPERTIES | 恢复合法的字段和向量形状，检查寿命、尺寸为正，速度扩散非负。 |
| ARP-PROJECT-SPRITES | 先看后续宿主诊断。旧工程不支持 --check-sprites 时，在新目录创建同模板，对照合并入口分支和 sprite_assets.h 中的 checkPackage；Sky Relay 复用项目自己的 loadAssets。保留自己的绑定和玩法，不能只打印成功文本。 |
| ARP-PROJECT-HOST-CHECK | 宿主自检修改了暂存目录。将存档等可写数据移到包外再重发。 |

### 重发时检查字体和声音

Windows 原生 SDK，命令从本 Skill 目录执行。对可信工程运行 --publish；CMake 会执行项目构建规则，ui、skyrelay 和 mixed2d 还会运行暂存的 MyGame.exe --font-characters 读取实际文案。这个入口必须只输出非空 UTF-8 字集，不写入包，不打开窗口或设备。sprite2d 的文字由启动参数决定，只验证字体绑定，动态文本须另测。直接 cmake --install 不执行这些检查。

```powershell
$game = "$Workspace/Menu"
$out = "$Workspace/Checked menu"
python scripts/project.py "$ArpRoot" "$game" --profile ui
./tools/arp_bitmap_font_check.exe --project ui "$game" "Score 73"
python scripts/project.py "$ArpRoot" "$game" --profile ui --publish "$out" --receipt
& "$out/MyGame.exe" --score 73
```

原版预期 ARP-UI-FONT-READY 和 score=73。负例：将项目 menu.arpui 的 PAUSED 改为“游戏暂停”，用另一个新目录重发。旧字体应报 GUI-BITMAP-TEXT-GLYPH-MISSING。按本页中文菜单流程导出文案并重制 font.yaml、font.atlas.yaml 和 font.png，保持原始 UUID 和 ui.menu，重试。ARP-UI-FONT-PROJECT-ID 指向绑错的字体或图集，ARP-UI-FONT-PROJECT-BINDING 检查 token，Sky Relay 还要求 24 像素。预览文本上限 512 个 UTF-8 字节。ARP-PROJECT-TEXT-EXPORT 需先单独检查宿主导出是否成功。

```powershell
$sound = "$Workspace/Sound"
python scripts/project.py "$ArpRoot" "$sound" --profile audio
./tools/arp_audio_mix.exe --check-package audio "$sound"
python scripts/project.py "$ArpRoot" "$sound" --profile audio --publish "$Workspace/Checked sound" --receipt
```

预期 ARP-SOUND-PACKAGE-READY，成功回执含两个 .arpaudio 摘要。检查使用 AudioClipResource，不打开设备。audio、skyrelay 的 music.arpaudio 需有循环区间，audio 离线双声道比较还要求立体声。上述两个模板和 sprite2d、mixed2d 均要求 cue.arpaudio 为单次音效。Sky Relay 每个音频包的加载预算为 16 MiB，其他模板 64 MiB。用副本将音乐换成音效重发报 ARP-SOUND-MUSIC-LOOP，反向替换报 ARP-SOUND-CUE-LOOP。按角色恢复并重试。解码错误检查 ARP-SOUND-MUSIC 或 ARP-SOUND-CUE 后的诊断。

ARP-PROJECT-MEDIA-MISSING 表示缺少输入；ARP-PROJECT-PUBLISH-MEDIA 表示安装结果和通过 Resource 检查的输入不一致。核对文件名与安装规则，不要删掉检查。失败不发布新目录。验包不能替代显示、设备播放或任意运行时文案测试。

### 重发项目图集

Windows 下，ui、sprite2d、mixed2d 的 atlas.yaml 与 atlas.png，以及 skyrelay 的 relay.atlas.yaml 与 relay.png 均走此流程。建项时保留 Resource 接受的初始清单 atlas.baseline.yaml。它只在项目里，和源代码一起管理，不装入游戏。重发时工具读取基线的 UUID 与全部切片名，再用 Resource 校验当前清单和 PNG；允许调整尺寸、位置、内容或新增切片，原切片不能丢。字体是另一份图集，字集、图标槽尺寸、游戏逻辑仍按各模板实测。

```powershell
$game = Join-Path $Workspace "Menu revision"
$out = Join-Path $Workspace "Approved release"
python scripts/project.py "$ArpRoot" "$game" --profile ui
python scripts/project.py "$ArpRoot" "$game" --profile ui --publish "$out" --receipt
& "$out/MyGame.exe" --score 73 --icon ship0
```

原版预期 externalImages=1。用另一个新输出路径，在项目的 atlas.yaml 中将 ship0 改名后重发应报 ARP-ATLAS-SLICE-MISSING ship0。恢复名字再试。也可按[自有 PNG 制作菜单图标](#自有-png-制作菜单图标)准备合法替换文件，只替换当前 YAML 和 PNG，不改基线。成功后从新目录启动游戏验证。

| 诊断 | 修复 |
|---|---|
| ARP-PROJECT-ATLAS-BASELINE / ARP-ATLAS-BASELINE | 从版本控制恢复原始清单。旧版没有基线时，从经可信回执校验过的同一工程发行包的 assets 目录取原始图集清单，按上面的模板对应关系命名为项目根的 atlas.baseline.yaml。没有可信原件则用原始素材重新建项，不要把待验文件当基线。 |
| ARP-ATLAS-ID-CHANGED / ARP-ATLAS-SLICE-MISSING | 检查制作清单的 UUID 和全部原始切片名；更换资源身份需要重新绑定项目。 |
| ARP-ATLAS-REJECTED / ARP-ATLAS-SOURCE | 恢复可读的同批 YAML 和 PNG，按导入器给出的 Resource 诊断修复。 |
| ARP-PROJECT-PUBLISH-ATLAS | 暂存包里的资源缺失或字节与通过校验的输入不一致，检查 CMake 安装路径及并发写入。 |

失败时不产生新发行目录或成功回执；修正后可以重试同一路径。不使用 --receipt 也会核对。单独执行 cmake --install 不包含这道发布检查。

## 运行时依赖

在安装版 arp-native-sdk 目录执行，$ArpRoot 是开发包根，$game 是尚未创建的外部工程路径。需要 Windows、匹配版本的 MinGW g++ 及同目录的 objdump.exe。构建工具不随游戏分发。

```powershell
$check = python scripts/project.py "$ArpRoot" --check | ConvertFrom-Json
if ($LASTEXITCODE) { throw "SDK check failed" }
$check.sdkTarget.runtimeSha256
python scripts/project.py "$ArpRoot" "$game" --profile component
if ($LASTEXITCODE) { throw "Build or dependency check failed" }
cmake "-DEXE=$game/release/MyGame.exe" -P scripts/check_release.cmake
if ($LASTEXITCODE) { throw "Imports failed" }
& "$game/release/MyGame.exe" --motion replace
```

1. --check 核对 SDK 的 bin 文件与 share/ArpGame/target.json 中的 runtimeSha256，并编译链接最小项目。建项和 --publish 另外要求交付目录中的运行库与相同清单一致。即使某个宿主没有直接导入这份 DLL，也应保留 ARP_GAME_RUNTIME_FILES 的安装规则。
2. 安装完成后、执行项目检查前，project.py 用本包的 check_release.cmake 核对 MyGame.exe 的 PE 导入依赖。它只允许发布目录和系统目录，不通过开发者 PATH 补缺。单独运行上面的 cmake 命令时让 objdump 在 PATH 中。检查通过输出 ARP-RELEASE-IMPORTS-OK；宿主预期 positions=1,1,2,1 live=0。此检查不能识别运行时动态选择的插件、图形驱动或素材，仍需在目标环境启动。
3. 负例：在测试工程副本的 CMakeLists.txt 中去掉 `install(FILES ${ARP_GAME_RUNTIME_FILES} DESTINATION .)`，将 --publish 指向新目录，预期 ARP-PROJECT-RUNTIME-MISSING 指出 libwinpthread-1.dll，且不产生目标目录。恢复安装规则后重试。

ARP-PROJECT-RUNTIME-CONTENT 表示字节与 SDK 清单不一致；按报告路径分别恢复匹配的开发包或重建交付目录。MANIFEST 表示 SDK 清单缺失或无效，TOOL 表示 objdump 或包内脚本缺失。ARP-PROJECT-RUNTIME-IMPORTS 前的 ARP-RELEASE-MISSING 或 EXTERNAL 指出导入表依赖问题。项目额外链接的动态库应通过自身的 CMake 安装规则交付，不要把开发目录加入运行环境。

## 独立包校验与启动

Windows / Sky Relay。在本 Skill 目录中，$Workspace 指向可写工作区。首次建项如下；已有工程可直接用上一节的 --publish 加 --receipt 发布到新目录，使用新目录作为 $out。原始 JSON 只保存到包外可信位置，不能从收到的可疑文件倒推校验值。

```powershell
$game = Join-Path $Workspace "Sky Relay"
$out = Join-Path $game "release"
$receipt = Join-Path $Workspace "Sky Relay.build.json"
$json = python scripts/project.py "$ArpRoot" "$game" --profile skyrelay --receipt
if ($LASTEXITCODE -ne 0) { throw "build failed" }
$json | Set-Content -Encoding utf8 -LiteralPath $receipt
python scripts/verify_release.py "$out" "$receipt"
if ($LASTEXITCODE -ne 0) { throw "check failed" }
& "$out/MyGame.exe" --record "$Workspace/check.yaml" --replay clear --offline
```

移动整份 $out 后更新路径。检查机只需 Python 3 和本包的 [verify_release.py](../../scripts/verify_release.py)，不需 SDK、编译器或项目源码。校验只读普通文件，不运行包内程序。退出 0 且 arp.release-check/1 返回 status=ok、files 为文件数才通过。原版新档回放应得 8 分、96 个粒子、8 次音效；按[接取练习](#练习一次接取如何触发四个系统)修改末航道后重发，应得 7 分、84 个粒子、7 次音效。--offline 只验混音。

负例：在测试副本中把 assets/font.png 移到包外，重跑检查，预期非零并报告 ARP-RELEASE-CONTENT，missing 中有 assets/font.png。还原再测。extra 为多出的文件，changed 为同名但 SHA-256 不同的文件；不要在包内写存档、回执或日志。还原原版，或从可信工程重新发布并留存新回执。

ARP-RELEASE-RECEIPT：检查是否为原始 UTF-8 JSON、package.files 与 package.sha256 是否完整，旧版无摘要回执须重发。ARP-RELEASE-PATH：检查链接、目录联接或特殊文件。ARP-RELEASE-IO：检查目录与读取权限。摘要对比证明的是普通文件与本次构建一致，不是签名，也不能发现构建时已缺的依赖。使用静止的目录核对，在目标环境另验启动、资源加载和回放。

## 重新构建

从项目目录修改源文件，重新运行（skinned 追加场景索引、片段名和时间，cooked 追加 UUID）：

```powershell
cmake --build build
cmake --install build --prefix "$PWD/release"
& ./release/MyGame.exe
```

混合项目默认输出 value=42 objects=1，表示 Interpreter 在 C++ 场景中创建了对象。将 logic.arp 的返回值改为 73，构建后应得到 value=73。改成非法语句再构建，运行应报 ARP-GAME-SCRIPT-BUILD 和行列号；ARP-GAME-SCRIPT-CALL 带运行时回溯，ARP-GAME-SCRIPT-RESULT 检查返回类型。ARP-GAME-SCRIPT-BINDINGS 表示宿主注册失败，应检查 scope、服务和插件版本。按 [arp-gameplay](../../../arp-gameplay/SKILL.md) 的诊断样本修复后重建并重新安装。将 release 搬至其他目录，再从项目之外执行。无须 Editor、引擎 checkout 或 SDK 路径。

## 2D 刚体与图层查询

在安装版 arp-native-sdk 目录执行，$game 指向一个尚不存在的目录：

```powershell
$game = "$Workspace/Layer Probe"
python scripts/project.py "$ArpRoot" "$game" --profile physics2d
& "$game/release/MyGame.exe" --query-layer actor
& "$game/release/MyGame.exe" --query-layer terrain
& "$game/release/MyGame.exe" --query-layer unknown
```

前两次均为 x=0.1 pixels=128，命中数依次是 hits=1、hits=0。最后一次应报告 ARP-GAME-QUERY-LAYER 并退出 2，改回 actor 即可。该例不创建窗口，图集加载与物理查询是两个独立步骤。

1. [physics2d.cpp](physics2d.cpp) 用 Resource 加载图集后创建零重力世界。给 Dynamic 刚体设置速度 (6,0)，step 一次再用 state 读回位置。将速度改为 (3,0) 后重新构建安装，预期 x=0.05，命中数不变。
2. shape.filter 将圆归入 actorLayer，同时允许 probeLayer 查询。探针类别为 probeLayer，掩码选 actorLayer 或 terrainLayer。这里没有地形碰撞体，位置和半径完全相同也只有前一次能命中。
3. overlap 返回 false 时看 diagnostic；返回 true 时才读 queryResults，下一次查询前取走所需数据。移走图集后如果先看到 ARP-GAME-ATLAS，应按下一节恢复资源，调整过滤器不会修复缺图。

## 带素材发布

从已安装的本 Skill 目录执行，目标目录必须不存在：

```powershell
python scripts/project.py "$ArpRoot" "$Workspace/physics2d" --profile physics2d
& "$Workspace/physics2d/release/MyGame.exe"
python scripts/project.py "$ArpRoot" "$Workspace/scene3d" --profile scene3d
& "$Workspace/scene3d/release/MyGame.exe"
```

两个项目都按启动程序路径定位 assets，使用完整路径或带目录的相对路径启动。输出为 CPU 数据，不创建窗口。

* physics2d 输出 pixels=128。换图时将校验后的 atlas.yaml 和 atlas.png 一起放回项目根，保持 atlasId 与 resourceId 一致、存在 left 切片，重新安装到 release。移走 release/assets/atlas.png 应退出 1 并报 ARP-GAME-ATLAS。
* scene3d 输出 vertices=3。用满足 static-glb-geometry/v1 的纯静态模型替换 plant.glb，重新安装后按导出数据核对顶点数。将发布副本的 plant.glb 改为无效字节，应退出 1 并报 ARP-GAME-MESH。两种错误均可从未损坏的项目重新安装到新目录修复。

## 静态材质模型

输入为已制作的 static-glb-scene-source/1 静态 GLB，例如两节点的 Swatch.glb。保留场景变换，嵌入图片，JSON 使用 ASCII，不能带蒙皮、动画或顶点颜色。在新建的 scene3d 项目根目录执行：

```powershell
Copy-Item "$Workspace/Swatch.glb" ./plant.glb
cmake --install build --prefix "$PWD/scene-release"
& ./scene-release/MyGame.exe --scene
```

样本输出 vertices=6 materials=1 textures=1 images=1 和底色 srgb=1 rgbaBytes=512。去掉 --scene，纯几何模式必须拒绝该样本并报 ARP-GAME-MESH。两种模式都先读 Resource，不会在失败时切换导入器。真实项目为每个模型配置独立 UUID，模型句柄 ready 后才可读取材质与贴图，处理索引前检查是否存在绑定。贴图解码失败时检查内嵌字节与 MIME，不能把元数据读回当作成功入库。
## 结构版本

`minimal.cpp` 的项目组件 TickCounter 只订阅固定步。一次普通更新和一次固定更新后应有 `ticks=1`。把声明中的 fixed 改成 false 再编译，普通启动应退出 1 并报告 `ARP-GAME-FIXED-TICK`；恢复为 true 后重编。预算拒绝时不会进入固定步回调。

生成 minimal 后运行 `release/MyGame.exe`，预期 `ARP-GAME-READY minimal structure=stable`。新建 Actor 改变结构版本，移动只改变渲染版本。修改位移后重编，检查 `refreshTraversalSnapshot` 在原快照中更新根节点下 Actor 的世界坐标。运行 `release/MyGame.exe --root-only` 只给根节点预留预算，固定步和快照刷新都必须拒绝，快照不得留下部分节点，应返回 1 和 `ARP-GAME-SCENE-BUDGET`。移除参数恢复，缓存命中也不会忽略预算。

