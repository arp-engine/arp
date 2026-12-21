# 材质预检回执

静态 `--pbr FILE` 和骨骼 `--pbr-rig SCENE FILE` 走 Resource 导入、纹理加载、材质映射及对应 Shader 契约。成功时 stdout 为 JSON，失败先查退出码和 stderr。不要把动画可采样、图片可解码或纹理数量等于 5 当作此项通过。

1. 用区段编号 s 查询 `i = sectionMaterials[s]`，再选择 `materials[i]`，下标从 0 开始。核对 name、baseColorFactor 和 emissiveFactor。读取 `slots.baseColor`、`normal`、`metallicRoughness`、`occlusion`、`emissive`。值是纹理表下标，不是图片下标、文件后缀或绘制次序。
2. 例如 `$m = $report.materials[0]`，再取 `$report.textures[$m.slots.normal]`。用 sourceImage 核对 GLB 的图片，resourceId 标识该次导入的资源，width、height、rgbaBytes 为解码结果。底色和自发光按 sRGB，其他三个按线性数据。两个线性槽可引用同一张符合通道契约的图。勿将颜色与数据用途混到同一纹理身份。
3. `SCENE-PBR-TEXTURE-COUNT material=4 missing=occlusion` 表示第 5 个材质未绑定遮蔽。回到制作端将实际遮蔽数据连到该材质并重新导出；若素材本就没有这种语义，改用符合素材的其他管线。不要生成占位图蒙混通过。预检报告第一个失败材质，修复后需复跑。
4. 图片解码或色彩空间冲突可能在材质映射之前被拒绝；按导入诊断检查图片 MIME、载荷及引用。ARP-PBR-SHADER 要检查同版工具旁的 shaders 文件集，不应修改模型来规避。

预检不提交 GPU 工作，不保证蒙皮、相机、光照或画面正确。通过后运行对应窗口并查 RenderDoc。ScenePbr 是显式 opt-in 的 Prototype 路径，五槽限制不代表所有 GLB 都必须有这些贴图。

# 项目级截帧

**混用静态与蒙皮 GLB 时先验证方向。** 静态场景的节点变换和 AnimatedMeshSourceResource 的 X 镜像不是同一件事。不要把为骨骼导入准备的坐标修正应用到静态文字或路标上，也不要重复翻转已导入的关节。先在模型中标出不对称的左右参照物，固定相机和实例变换，分别核对两侧顶点的 Post-VS 投影和最终画面。例如从 +Z 看向原点、+Y 向上，未旋转的静态标牌上左边的字母应投到右边字母的左侧。正面文字镜像时检查制作坐标、节点变换和相机，不用翻转整个视图补偿单个物体。模型中心相同不能证明字形方向正确。

适用于 Windows Vulkan 标准 ScenePbr 和 ScenePbr.Skinned 路径：非索引、每次一个实例、同一 HDR 目标与 D32 深度，最终一次全屏显示转换后 Present。帧内不能混有其他绘制管线。需要本机 RenderDoc。从本包根目录执行，`$capture` 是可写目录中可信的单帧 .rdc，`$rd` 是 RenderDoc 安装目录。

```powershell
$env:ARP_PBR_ANALYZER = (Resolve-Path ./scripts).Path
$env:ARP_PBR_CAPTURE = (Resolve-Path -LiteralPath $capture).Path
$env:ARP_PBR_PROFILE = "project"
$p = Start-Process -WindowStyle Hidden "$rd/qrenderdoc.exe" -ArgumentList '--python','analyze_pbr.py' -WorkingDirectory $env:ARP_PBR_ANALYZER -Wait -PassThru
if ($p.ExitCode -ne 0) { throw "See $env:ARP_PBR_CAPTURE.error.txt" }
$report = Get-Content -Raw -LiteralPath ([IO.Path]::ChangeExtension($env:ARP_PBR_CAPTURE, 'json')) | ConvertFrom-Json
$report.sections | Select-Object event,vertices,inside,behind,bounds
$report.sections[0].slots
```

使用不同文件名保存对照帧，检查进程退出码，避免读到旧报告。分析器按反射名读取五个纹理槽，核对底色、自发光的 sRGB 与另外三个线性槽。slots 中的 resource 只在该捕获内有意义，不能当成游戏资产 UUID。sections 中的 event 是该帧绘制事件，transfer 为显示转换，presentHash 为输出像素摘要。

**怎样判断问题？**

- 先用下方 Wave 双帧命令生成 rest 和 lift，然后分别以 project 重放两份捕获的副本。两帧都应有五段；相机静止时前四段 postVS 摘要相同，第五段与 presentHash 变化。换模型后按项目自己的段数、角色构成和相机运动设预期，不能继续套用第五段。
- inside 是裁剪体内的顶点数，behind 为 w 非正的顶点数。bounds 按全屏视口给出裁剪前的像素投影 [最小 x, 最大 x, 最小 y, 最大 y]，可超出画面。存在 w 非正的点时不做透视除法，返回 null。顶点全部在外仍可能有三角形穿过屏幕；还要检查同名 BMP、深度和遮挡。
- 传入精灵管线的帧应被拒绝。ARP-PBR-DRAW-LAYOUT 核对实例、索引与末次全屏绘制，ARP-PBR-SLOTS 或 COLORSPACE 核对槽名和视图格式，ARP-PBR-POSTVS 核对顶点输出，ARP-PBR-NO-DEPTH-WRITES 或 UNIFORM-FRAME 检查相机、深度及呈现。任意后处理、额外 UI 或其他格式需另定捕获契约。

# 单地块地形

[制作脚本](../scripts/author_terrain.py)输出 ridge.yaml、ridge.f32le 与 terrain.arpkg。输入 terrain.authoring/v1，X、Z 范围均为 [-3,3] 米，33×33 个小端 float32 高度值；先沿 X 递增，行沿 Z 递增。修改源文件后用本包工具重建，使用包含父目录的路径和新目标目录：

```powershell
./tools/arp_terrain_asset_tool.exe build "$Workspace/Ridge/ridge.yaml" "$Workspace/Edited.arpkg"
./tools/arp_terrain_asset_tool.exe sample "$Workspace/Edited.arpkg" 38d2a4fd-41f7-475f-9e23-7f63a96eff3e 0 0
```

自有地块在 YAML 里设置 resourceId、minX、minZ、tileWorldSize、samplesPerEdge、input.width 和 input.height，保持两个边长和格点数相同，声明 rowDirection、scale 和 offset。不同的逻辑资源应使用不同 UUID。TERRAIN-HEIGHTMAP-LAYOUT 核对行向及格点，TERRAIN-HEIGHTMAP-BYTE-COUNT 核对字节数。高度包之外，由 --model 指定恰好一个符合五槽契约的静态 GLB 材质。按新范围修改项目 pbr3d.cpp 中的相机；不会自动平移或归一化地形。

加载时用公开的 InternalAssetPackageReader::load 将完整包导入同一 ResourceManager，按 UUID 查询 Ready 的 TerrainAssetResource。对其 snapshotSurface 建立 TerrainStreamer，采集 LOD0，不加裙边或接缝；产生 N² 顶点、6(N−1)² 索引，分别不得超过 65536、196608。通过 TerrainProxy 将不可变快照与所选材质交给静态 PBR 帧图。ARP-PBR-TERRAIN-PACKAGE 检查包的清单和依赖，-ID 检查 UUID 和类型，-MATERIAL 要求单材质，-BUDGET 检查网格上限，-PROFILE 拒绝多地块、分层表面、植被或混用 --clip。不验证地形流送、碰撞或地表多层混合。

## RenderDoc 高度对比

先按 SKILL.md 生成 Five.glb 和 Ridge。在安装版本包目录，用同一材质和相机分别捕获平地及山脊：

```powershell
python scripts/author_terrain.py "$Workspace/Flat" --scale 0
$env:ARP_PBR_ANALYZER = (Resolve-Path ./scripts).Path
$env:ARP_PBR_PROFILE = "ridge"
Remove-Item Env:ARP_PBR_BASELINE -ErrorAction SilentlyContinue
foreach ($name in "Flat","Ridge") {
    renderdoccmd capture -w ./tools/arp_pbr_frame.exe --model "$Workspace/Five.glb" --terrain "$Workspace/$name/terrain.arpkg" --terrain-id 38d2a4fd-41f7-475f-9e23-7f63a96eff3e --capture "$Workspace/$name"
    $env:ARP_PBR_CAPTURE = (Resolve-Path "$Workspace/${name}_capture.rdc").Path
    qrenderdoc --python ./scripts/analyze_pbr.py
    $env:ARP_PBR_BASELINE = (Resolve-Path "$Workspace/${name}_capture.json").Path
}
```

Ridge_capture.json 必须含 verifiedRelief=true：6144 个网格顶点索引对应 1089 个不同的变换位置，顶点输出及两侧像素均随地形改变，最高点向上移动，确认深度写入、五贴图采样和 HDR 显示转换。此分析仅针对原始样例。

# static-glb-geometry/v1

使用单一 GLB 的静态几何子集，不自动推断材质、外部贴图或皮肤语义。示例预算：文件 16 MiB、工作内存 128 MiB、20 万顶点、60 万索引、128 个图元、JSON 深度 64、10 万值。超限需调整项目的显式预算，禁止截断输入或换用 Legacy 读取。

安装内的 plant.glb 是三顶点、三索引的几何契约样例。源字节以逻辑名 model.glb 登记，MeshGlbSourceDesc 声明路径和预算，ResourceManager 按 UUID 管理 MeshAssetResource。预检 UUID 仅用于单资源隔离进程，制作时使用项目自己的唯一身份。调用方在句柄 Ready 后读取 mesh() 和 sourceIdentities()，卸载后不保留裸指针。
## static-glb-scene-source/1

显式指定 --scene。使用嵌入资源的 GLB 2.0，场景可以有变换和重复网格节点。导出静态三角网格、法线、UV、切线和材质，JSON 使用 ASCII 名称，不使用 Unicode 转义。此配置拒绝 COLOR_0、蒙皮与动画。不能用纯几何身份保留选项：重复节点没有唯一的原始区间。工具预算为源 16 MiB、导入 128 MiB、解码 64 MiB，最多 200000 顶点、600000 索引、128 图元、4096 次节点访问、100000 JSON 值，节点和 JSON 深度上限均为 64。

材料的 baseColorTexture 是纹理数组索引，null 表示没有绑定；sourceImage 是图片索引，不能当作 UUID。工具使用样本 UUID，项目必须用自己的网格 UUID，纹理 UUID 由网格身份和纹理索引推导。检查失败保留底层诊断，禁止自动切换导入模式。

## 嵌入贴图入库

在项目的资源准备阶段调用 resource/gltf_material_resources.h 的 admitGlbTextures(manager, mesh, manager.generationOf(mesh.reference().id), maxDecodedBytes)。必须是同一 manager 中的 Ready 实例。示例额外给整批 RGBA8 像素 128 MiB 预算，含复用项。禁止逐帧调用。先校验所有引用并暂存解码结果，整批成功才发布；检查 success、admittedCount、reusedCount，失败时输出 gltfTextureAdmissionDiagnosticCode 和 detail。

底色和自发光按 sRGB 读取；法线、金属粗糙度和遮蔽按线性数据读取。未被引用的条目返回 unused=true，不生成占位纹理。用 mesh.textureResourceIds()[index] 查询 TextureResource，核对 sourceResourceId、sourceGeneration 与 decodedSrgb。换代后先释放消费句柄，卸载旧纹理并对新网格重新入库。沿用 ARP-EDITOR-VIEWPORT-TEXTURE- 诊断前缀，不依赖 Editor：DECODE-FAILED 检查内嵌字节、MIME 和剩余预算，EXISTING-CONFLICT 检查旧代或 UUID 占用，SOURCE-GENERATION-MISMATCH 重新获取当前网格。

材质转换是独立步骤。mapGltfPbrMaterial 接受导入材质、同一网格的 textures() 和 textureResourceIds()、源 UUID、Shader 包 UUID 及对应的 ShaderPackageResource。只接受 PBR 金属粗糙度契约、UV0 和无显式 sampler 的已支持语义。转换成功不等于 Shader 所需全部贴图都已绑定；按具体渲染管线再次检查，不得补造贴图。

## 五个槽位

--pbr 先通过 GeneratedShaderArtifactSet 校验随包发布的 scene_pbr 工件和摘要。报 ARP-PBR-SHADER 时恢复同版本的完整 tools/shaders 文件组，不能从构建目录拼凑单个文件。工具预算：单文件 4 MiB、总输入 16 MiB、元数据 16 MiB、64 绑定、8 入口。

工具的 --pbr 在 --textures 基础上加载包内 scene_pbr ShaderPackageResource，调用 mapGltfPbrMaterial 后交给 renderer::ScenePbrGeometry::material 检查每个材质。textureBindingCount 按实际绑定的槽位计数，不按 images 数量计数。无材质报 ARP-PBR-MATERIAL-MISSING。当前只接受 OPAQUE 或 MASK；BLEND 报 SCENE-PBR-ALPHA-PROFILE。此处检查材质，未验证 GPU 上传和 Shader 执行。

| 样本 PNG | GLB 字段 | 解释 |
|---|---|---|
| 0 | pbrMetallicRoughness.baseColorTexture | 底色 sRGB |
| 1 | normalTexture | 切线空间法线，线性 |
| 2 | pbrMetallicRoughness.metallicRoughnessTexture | G 粗糙度、B 金属度，线性 |
| 3 | occlusionTexture | R 遮蔽，线性 |
| 4 | emissiveTexture | 自发光 sRGB |

examples/swatch 的五张单像素样片仅用于显式 --scene-pbr 制作模式，与角色贴图 examples/pbr 分开。Ridge 回放要求两侧可见表面以蓝色为主且未全部饱和，ARP-PBR-RIDGE-SWATCH 时检查是否误用角色自发光贴图。自有 GLB 依赖材质引用关系而不是文件命名或索引顺序，使用 project 回放模式，不套用样片颜色约束。

## 窗口帧图

五张贴图先按材质槽声明的颜色空间经 Resource 导入。ScenePbrWindowPipeline 在创建阶段用上传图准备每个纹理，保留提交完成对象；等贴图就绪后再向绘制图添加 Pass。不要把 create 成功等同于 GPU 已完成，也不要在项目宿主按文件名重解码或重传纹理。RGBA8-GRAPH-LAYOUT 时应检查对应图像的原始尺寸、打包行距和目标描述。

ScenePbrWindowPipeline/2 是显式 opt-in 的静态或蒙皮场景窗口路径。依赖 RHI 的存储缓冲、sRGB 采样、D32 深度、RGBA16F 颜色附件和采样能力。不支持时返回底层设备诊断，不自动切换 Lambert 或 CPU 绘制。此处只验证 Windows Vulkan。它使用普通 FrameGraph，不接受 OriginalFrameGraphExecution 的命令源或外部贴图视图。

1. 加载阶段在同一个 ResourceManager 中获取 Ready 网格、贴图和 ShaderPackageResource。网格 UUID、代际、路径与贴图来源必须一致。准备 SurfaceMeshResourceCapture 冻结网格和材质，再按 RenderDrawPacket 生成 ScenePbrGeometry。重复节点对应不同区段，不能重复提交相同对象 ID。
2. 项目侧调用 ScenePbrWindowAssets::capture(resources, geometry, budget, assets)，设置 contractVersion=2、prototypeOptIn=true。按 UUID 复用解码结果，冻结 Shader 工件路径、对齐后的上传行和区段绑定。模板限制 65536 顶点、196608 索引、64 区段、16 MiB 纹理、16 MiB 累计 staging、32 MiB CPU 配额、2 个在途帧槽。失败不替换输出。交付前调用 assets->validateCurrent(resources)，成功后调用 pipeline.create(context, assets)，创建完成即可释放 assets。旧的 /1 直接传 ResourceManager 的签名不再可用，需重新编译。
3. glTF 相机使用 lookAtRightHanded、perspectiveRightHanded，投影按 RHI 坐标约定调整。示例 eye=(3.375,0.5,3.5)，观察点=(3.375,0.5,0)，只用于这组双节点输入。自有场景按实际世界坐标和目标范围修改相机、近平面和远平面。传给 ScenePbrView 的眼点必须和 view 矩阵相同。
4. 主线程先用 frameInputsReady 检查真实完成，按帧导入显示目标，addPass 读写帧图中的顶点、材质、贴图、HDR 和瞬时深度，随后 DisplayTransfer 读取 HDR 写交换链。每区段使用独立的顶点切片，着色器 SV_VertexID 从零开始。结束时先排空 GPU 再销毁管线和资源；换代或尺寸变化需重建，示例拒绝窗口尺寸变化。

SCENE-PBR-DECODED-SOURCE-METADATA 检查源网格是否被换代或路径、颜色空间不一致。SCENE-PBR-WINDOW-BUFFER-BUDGET 检查展开后顶点和材质数量。ARP-PBR-MESH 检查模型路径与静态导入限制。ARP-PBR-PIPELINE 同时打印具体失败原因。

资源所有者在加载或热更新边界完成捕获和校验，渲染线程不再持有借用的 Resource 句柄。已发布帧不会因上游卸载自动重定向；替换模型、贴图或 Shader 时暂停新提交，保留旧在途帧，重新捕获并创建管线。用 `./tools/arp_pbr_frame.exe --model "$Workspace/Five.glb" --unload-before-publish` 模拟快照生成后 Shader 被卸载，预期退出 1、SCENE-PBR-WINDOW-SHADER-STALE。网格或贴图失效对应 SCENE-PBR-TEXTURE-GENERATION-OWNER。去掉该参数、重新加载完整依赖后应返回 0。

## RenderDoc 双节点回归

仅对示例默认相机和 Five.glb 使用以下分析器。在本包目录运行，要求 RenderDoc 命令在 PATH 上，输出前缀未占用：

```powershell
renderdoccmd capture -w ./tools/arp_pbr_frame.exe --model "$Workspace/Five.glb" --capture "$Workspace/pbr"
$env:ARP_PBR_PROFILE = "static"
$env:ARP_PBR_ANALYZER = (Resolve-Path ./scripts).Path
$env:ARP_PBR_CAPTURE = (Resolve-Path "$Workspace/pbr_capture.rdc").Path
qrenderdoc --python ./scripts/analyze_pbr.py
```

[分析脚本](../scripts/analyze_pbr.py)输出同名 BMP 和 JSON；错误写入 .rdc.error.txt。必须有两次独立网格绘制、一个显示转换、一次 Present、两张 sRGB 和三张线性贴图。检查 Post-VS 的 x 分属两侧且深度有写入；只有清屏色或两个区段复用第一组三角形都不通过。修改 --intensity 为 3，用新的捕获前缀再测，两个区域的 averageRgb 应改变，bounds 不变。

## 角色绑定与双帧验证

1. 显式 --clip 切到 AnimatedMeshSourceResource，选择场景 0。使用五槽材质、三角网格、法线、切线、UV0、JOINTS_0、WEIGHTS_0、逆绑定矩阵和同一骨架上的命名片段。导入器沿 X 转换坐标及绕序，不要在宿主再次镜像。Wave 的两个创作关节不等于导入后的五个骨架节点；按导入结果索引。导入预算见随包的 examples/character_limits.h，源文件 16 MiB、导入 128 MiB、解码 64 MiB、512 个关节上限，绘制同时受窗口预算约束。ARP-PBR-RIG 需看随附的导入诊断。
2. 加载时用 admitGlbTextures 发布纹理。通过 mesh.clip(index) 取得原片段的共享引用，选中唯一同名且时长为正的片段。重复名报 ARP-PBR-CLIP-AMBIGUOUS，缺失报 ARP-PBR-CLIP。不要复制片段给 PreparedClipSampler，播放器要求同一源身份。保留原资源到播放器销毁；换代需完整重建。
3. 主线程创建一次 AnimationRigCapture、SkinMeshResource 和姿态捕获器。frameInputsReady 后采样、更新 packet 的姿态版本，再 addPass。scene_pbr_skinned 由帧图读取各区段对应的权重和本帧矩阵缓冲。ARP-PBR-POSE 检查采样器和资产的身份。固定时间范围为 [0,片段时长]；无 --time 时窗口按时钟循环，隐藏模式用 0、0.25、0.5、0.75 秒。示例相机看向 (0,1.45,0)。

以下回归只适用于 Wave.glb、默认相机及光照，在本包执行。对独立发布版，用项目 release/MyGame.exe 替换工具且移除 --model 参数。

```powershell
$env:ARP_PBR_ANALYZER = (Resolve-Path ./scripts).Path
$env:ARP_PBR_PROFILE = "wave"
Remove-Item Env:ARP_PBR_BASELINE -ErrorAction SilentlyContinue
renderdoccmd capture -w ./tools/arp_pbr_frame.exe --model "$Workspace/Wave.glb" --clip Wave --time 0 --capture "$Workspace/rest"
$env:ARP_PBR_CAPTURE = (Resolve-Path "$Workspace/rest_capture.rdc").Path
qrenderdoc --python ./scripts/analyze_pbr.py
$env:ARP_PBR_BASELINE = (Resolve-Path "$Workspace/rest_capture.json").Path
renderdoccmd capture -w ./tools/arp_pbr_frame.exe --model "$Workspace/Wave.glb" --clip Wave --time 0.5 --capture "$Workspace/lift"
$env:ARP_PBR_CAPTURE = (Resolve-Path "$Workspace/lift_capture.rdc").Path
qrenderdoc --python ./scripts/analyze_pbr.py
```

lift_capture.json 的 verifiedMotion 必须为 true：每帧五次蒙皮绘制和一次显示转换，矩阵缓冲变化，前四个区段 Post-VS 完全不变，末区段抬起，左半画面改变而右半不变。第二次去掉 --time 0.5 并换用新的前缀可检查自动推进。仅看到非空画面不证明动画有效。

