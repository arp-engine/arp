# 渲染管线接入

## 纹理从资源到帧图

使用 sprite2d 时，先由 ResourceManager 加载 SpriteAtlasResource，再交给 2D 渲染器。静态菜单字体和 PBR 五贴图也由各自的资源类型提供。普通命令路径下，渲染器在准备阶段通过独立的上传图提交 CopyDst 写入并声明退出状态 ShaderRead；绘制图按同一持久纹理的身份导入并声明读取。不要在宿主重复上传或自行切换状态。专用的不可变初始化接口与普通上传是不同契约。

自定义渲染器使用 renderer/materials/texture_upload.h 时，先用 packRgba8TextureRows 校验来源、宽高、行距和字节预算；uploadTextureRgba8Graph 只接受完整单层、单 mip 的 RGBA8 或 RGBA8 sRGB 纹理。RGBA8-GRAPH-LAYOUT 表示元数据不匹配，即使对齐后的总字节数相同也不能按另一宽度解释。用返回的完成对象跟踪提交；即便返回错误，已接纳的提交仍须按完成信号管理。若在首帧绘制图中上传，按 [受光网格](../examples/lit3d.md#首帧上传与后续复用) 的方式直接声明复制和后续采样，不再额外调用准备阶段上传。

## FXAA 后处理

使用 renderer/postprocess/fxaa_renderer.h，链接 ARP::Game。示例：[命令与捕获](../examples/post.md)、[宿主](../examples/lit3d.cpp)。适用于线性 LDR 颜色，不提供 HDR 映射、历史帧或 TAA。不要在同一帧额外调用独立提交的 drawFrame。

1. 在设备所有者线程用 ResourceManager 登记独立的 ShaderPackageResource（fxaa，arp/post/fxaa，版本 1）。按 SDK 原样部署六件套。用其 slangPath、最终输出格式、像素尺寸调用 FxaaRenderer::create，失败时终止准备。
2. 将 BasicForward 的输出格式改为 Rgba8Unorm。准备两个帧槽，每槽一张相同尺寸、单采样、GpuOnly、RenderAttachment | Sampled 纹理，初态 Undefined。640×360×4×2 共 1843200 字节逻辑颜色预算，不代表实际 GPU 占用。对每个槽调用 prepareInput(slot, texture)，提前创建视图与绑定；缺 Sampled 报 FXAA-INPUT-USAGE。
3. 仅在 frameInputsReady(frameIndex) 后使用 slot = frameIndex % 2。用 graph.importTextureRef 导入该槽颜色作为 BasicForward 的目标。随后调用 post.addPass(graph, color, swapchainTarget, slot, settings)，图声明颜色写、片元采样读与最终附件写。输出不能复用输入（FXAA-TARGET-ALIAS），格式须与 create 一致（FXAA-OUTPUT-TARGET）。输入与准备时不一致报 FXAA-INPUT-NOT-PREPARED。UV 方向由图路径按 RHI 坐标契约选定。
4. enabled 必须为真，contrastThreshold 为 [0,1] 内的有限值，否则报 FXAA-SETTINGS。关闭时直接将 BasicForward 指向最终目标，省去中间图和 FXAA。命令预算包括全屏三角形、动态视口/裁剪、描述符、常量、附件和转换，示例比直出增加 10 条命令及 5 个资源所有者名额。
5. 检查各步返回值。只执行一次图并用同一提交完成凭据呈现。保持 renderer、纹理及绑定不变直至执行结束，真实 GPU 完成后才可复用对应槽。此处 BasicForward 的槽跟踪整图完成；单独使用时项目须自行跟踪。尺寸变化时先等旧提交退休，再重建纹理、绑定和管线；模板对变化报 ARP-LIT-EXTENT。

## BasicForward 阴影

使用普通 createGraph 和[双 Pass 示例](../examples/shadows.md)。准备时传入 BasicForwardPipelineDesc::shadows，contractVersion=1。BasicForwardShadowDesc::caster 使用独立 UUID 的 ShaderPackageResource，接口 arp/depth/basic-shadow 版本 1，模块 basic_shadow_depth。接收端使用 basic_shadow_lit，保持 Lambert 材质接口。材质必须为 Opaque，投影以双面几何为准，接收按材质的 doubleSided 处理。混合材质报 BASIC-FORWARD-SHADOW-OPAQUE-REQUIRED。不能与 ordered execution 混用。

每个帧槽预建一张可采样的 D32 图及其视图。maxDepthBytes 是所有槽的逻辑纹素预算，至少 resolution × resolution × 4 × frameSlots 字节，不代表后端实际分配大小。缺预算报 BASIC-FORWARD-SHADOW-BUDGET。资源由槽保持，图声明深度写和片元读，真实完成后才能复用。录制命令和索引观测容量须覆盖两次绘制。

每帧同时提供 lighting 和 shadowView。后者指定世界焦点、正交半宽、近远裁剪面和归一化深度偏移 [0,1)。光线不能平行于世界 Y 轴；焦点应在光源深度范围内。错误分别报 BASIC-FORWARD-SHADOW-FRAME、-LIGHT、-FOCUS 或 -VOLUME。光源距离沿用 computeShadowLightViewProjection，不是相机的近远面。示例半宽 1.5，深度区间 [150,190]，偏移为一个光源纹素的世界长度除以该深度区间长度。

addPass 先写 BasicShadowDepth，再由 BasicForwardLambert 采样。投影和接收共用同一 row-major 矩阵，硬阴影只影响直接光，光照范围外不执行遮挡。修改矩阵、目标分辨率或偏移时重新捕获，核对接收区域与帧槽的纹理身份。当前不是级联或软阴影。

## BasicForward 普通图形路径

[lit3d](../examples/lit3d.md) 使用 renderer/pipeline/basic_forward_pipeline.h。所有资源和设备操作在宿主所有者线程。先用 ResourceManager 加载 MeshAssetResource、SpriteAtlasResource、ShaderPackageResource 和 MaterialResource。为资源显式填写 UUID、状态与依赖。材质和 Shader 接口均为 arp/material/basic-forward-lambert 版本 1，金属度 0、粗糙度 1，不能传入法线贴图或金属粗糙度贴图。

1. 按项目容量声明 BasicForwardPipelineDesc、匹配的 CpuMemoryQuota 及 shaderPackageId。用 createGraph(context, shaderHandle) 创建自有管线，颜色格式 Rgba8Unorm 或 Bgra8Unorm，深度 D32Float。不要同时传入 ordered execution 或外部管线。只在准备期读同版 basic_forward 工件、按明确预算打包纹理行并上传。Shader 热替换使旧句柄失效，应重新准备管线。
2. registerMesh 校验 BasicWorldMeshProfile、分段材质槽、纹理 UUID 与 Shader 资源身份。BasicForwardLighting 版本 1，maxLights=1；lightCount=0 时 intensity 必须为零；一盏方向光需有限非零方向，颜色、强度、环境光非负且逐通道 ambient + color * intensity 不超过 1。每帧可通过 BasicForwardFrame::lighting 覆盖注册时的灯光，不修改已有材质。
3. 复用帧槽前需释放上一张图的回调引用并检查 frameInputsReady。为每帧录制设置顶点槽、命令、资源保活和索引观测预算；maxIndexContentMetadataBytes 用 CommandEncoderDesc::indexContentMetadataBytesRequired 计算。图中导入交换链颜色目标，调用 addPass；不传 depth 时图创建瞬态深度附件。材质贴图、相机、顶点、索引均通过图声明读访问。可继续追加消费同一颜色目标的 Pass，再执行整张图。只使用真实 submissionCompletion 呈现和回收。资源管理器与管线需覆盖整个使用期；退出按模板释放图引用并排空 GPU。

## 项目 Shader 契约

使用包内 [shader.py](../scripts/shader.py) 的 compile 和 verify。输入为单文件、UTF-8、无外部依赖的 Slang，文件名使用 ASCII 标识符。graphics 入口为 vertexMain 和 fragmentMain，compute 为 computeMain。保留模块名需匹配已登记的入口组合。工具离线调用 Vulkan SDK 的 slangc 和 spirv-reflect，沿用引擎 FileService 输入清单和反射生成器。矩阵使用默认 float4x4 和 mul(M, v)，CPU 提供 row-major 字节，所有目标显式使用 -matrix-layout-row-major。不要在 push constant 结构体内部写注释。

GeneratedShaderArtifactSet/1 记录 source、spirv、metal、wgsl、reflection 五个同目录文件及 SHA-256。ShaderReflection/3 的 sourcePath、targets 必须与清单的 reflectionBindings 一一对应。verify 检查文件角色、散列及路径一致性，不证明来源可信或运行时 ABI 兼容。发布时保留清单及五份文件，禁止只替换 SPIR-V。资源布局变更需同步项目管线、设备能力判断和 RenderGraph 访问声明，并在准备期重建管线。

Scene2DSprites 使用 set 0 的 binding 0 SpriteAtlas、binding 1 SpriteSampler，顶点投影参数为单个 float4。保持实例输入、顶点和片元入口、混合与预乘 alpha 约定。编译其他模块不等于此宿主可以加载它们。计算工件仅验证生成，Metal 与 WebGPU 输出不代表对应平台运行通过。

## 帧内资源管理

每个 pass 在录制前通过 RenderGraph 声明纹理和缓冲区的读写、阶段、访问范围及边界状态。图据此验证并编排依赖、同步和瞬态生命周期。

| 资源 | 接入方式 |
|---|---|
| 项目纹理、网格缓冲区、材质引用的 GPU 资源 | 从 `resource` 获取已就绪的资产，由 renderer 准备对应 GPU 资源，再以外部资源导入图并声明实际访问。 |
| 交换链图像、跨帧历史纹理和外部缓冲区 | 所有者提供当前对象和有效状态。图导入并编排当前帧的读写及终态，交换链仍负责获取与呈现。 |
| 深度、阴影中间结果、后处理纹理和临时计算缓冲区 | 通过图声明本帧的生产和消费。临时资源用图内瞬态分配，跨帧复用的阴影图和后处理输入按槽预建、导入图。物理分配、提交后保活和真实 GPU 完成后的回收由 RHI 后端负责。 |

将绑定表和间接访问能触及的资源纳入声明。热重载后，在下一次提交前核对资源代际并更新对应导入。持久资源的原所有者负责跨帧身份和引用，RenderGraph 负责它在 pass 之间的访问。

## 安装版路径

项目宿主参考 [sprite2d](../examples/sprite2d.md)，链接 ARP::Game。在拥有窗口的主线程初始化 WindowSystem，取得有效的设备与交换链。用 ResourceManager 加载 SpriteAtlasResource、SpriteResource，检查 UUID、切片、ready 和解码预算；SpriteDrawPlan 以稳定对象 ID 和世界变换生成 SpriteDrawPacket。图集变化时重新准备对应代际，不缓存旧句柄。Viewport2DMapping 使用物理像素尺寸、逻辑分辨率、相机世界坐标及像素密度；世界 Y 正向朝上。示例一个实例、一个图集、两个帧槽，预留一次上传的 64 KiB 元数据。

在准备期创建 Scene2DRenderPipeline 并 prepareAtlas，复用 FrameGraph 和绘制包。常规帧先确认 readyForFrame，再获取交换链图像，交给 renderGraphFrame 导入图像、实例缓冲和图集。另一条互斥路径 ProjectClear 在 resetForNextFrame 后显式设置录制预算、导入交换链、声明 ColorAttachment 的 Clear/Store、注册回调并 execute。不要把它作为前置 pass 塞进会重置同一图的 renderGraphFrame；组合多 pass 必须在同一张图内完成声明再提交。只用该次 graph.submissionCompletion() 呈现，释放图和管线后 drainGpuForShutdown。捕获在采集帧 acquire 之前开启，present 后结束。项目不读取后端原生句柄。

Window2D 使用发布目录的相机、Sprite 组件和图集资源。Player 根据窗口与相机配置视口，从场景提取精灵并解析资源，生成绘制包，向 Vulkan 交换链绘制并呈现。使用发布清单的 `window` 字段指定窗口大小、像素比例及精灵 shader 工件。项目按公开模板设置相机、图层和对象资源。

点击拾取配方在启动清单登记图集和字体的 SHA-256 指纹，示例宿主通过 ResourceManager 加载图集、精灵和位图字体。RenderGraph 导入图集纹理、实例缓冲区和交换链图像，声明采样、顶点读取、颜色写入和 Present 终态。呈现从图提交获取完成凭据。Windows Vulkan 捕获验证了场景与 HUD 的两笔实例化绘制。

调试空画面时依次核实场景资源身份、相机覆盖范围、shader 工件与反射、RenderDoc 绘制事件和颜色输出。支持 RenderDoc 注入的安装版 Player 可通过环境变量 `ARP_RENDERDOC_CAPTURE_PATH` 指定首帧捕获路径。先定待验证物体、输出尺寸与像素范围，再在捕获回放检查 Draw、输出目标、资源绑定和错误诊断。UI、半透明和后处理按实际目标画面逐项比对。

## 项目精灵截帧

适用于使用标准 scene_2d_sprites 实例管线的 Windows Vulkan 项目。先在项目中确定一个事件帧，例如第一次命中后火花仍然存在的一帧。准备此帧的一份可信 RenderDoc 捕获，放在可写证据目录，使用新文件名。以下从安装版 arp-rendering 根目录执行，`$capture` 为该文件，`$rd` 为 RenderDoc 安装目录。

```powershell
$env:ARP_SPRITE_CAPTURE = (Resolve-Path -LiteralPath $capture).Path
$env:ARP_SPRITE_ANALYZER = (Resolve-Path ./scripts).Path
$env:ARP_SPRITE_EXPECT = "project"
$run = Start-Process -WindowStyle Hidden "$rd/qrenderdoc.exe" -ArgumentList '--python','analyze_sprite.py' -WorkingDirectory $env:ARP_SPRITE_ANALYZER -PassThru -Wait
if ($run.ExitCode -ne 0) { throw "See $env:ARP_SPRITE_CAPTURE.error.txt" }
$report = Get-Content -Raw -LiteralPath ([IO.Path]::ChangeExtension($env:ARP_SPRITE_CAPTURE, "json")) | ConvertFrom-Json
$report.batches | Select-Object event,atlas,width,height,instances
```

同名 BMP 是 Present 画面。JSON 的 batches 按绘制顺序列出绑定纹理 ID、尺寸和实例数；每批 rects 按实例顺序给出图集像素坐标 `[x,y,width,height]`，不是屏幕坐标。纹理 ID 只在本次捕获内有效。借助项目 atlas 的切片定义和回放输入验证这些值，不能从捕获结果反推期望值。

例如，项目图集为 480×360，火花切片是 `[350,274,7,7]`，该帧预期 16 个。接上面的命令执行：

```powershell
$art = @($report.batches | Where-Object { $_.width -eq 480 -and $_.height -eq 360 })
if ($art.Count -ne 1) { throw "PROJECT-ATLAS" }
$sparks = @($art[0].rects | Where-Object { ($_ -join ',') -eq '350,274,7,7' })
if ($sparks.Count -ne 16) { throw "PROJECT-SPARKS" }
```

把 16 改成 17 应得到 PROJECT-SPARKS。换项目时改成自己的尺寸、切片和计数；多批次或同尺寸图集需按已知绘制事件区分。实例数不代表可见像素数，另对照 BMP 检查遮挡、HUD 内容和布局。

此模式要求单个 Present、RGBA8/BGRA8 输出，所有 Draw 为标准 6 顶点、96 字节实例、启用混合且各自绑定一张图集。3D、额外后处理或自定义顶点布局不能混用，报 ARP-SPRITE-LAYOUT 时核对事件及管线；ARP-SPRITE-ATLAS 表示纹理绑定不唯一或缺失；ARP-SPRITE-UV 表示切片不是有效的整数像素区域。分析成功只证明捕获可解析。

Windows Vulkan 当前提供独立 Window2D。3D 场景的相机和对象制作可走 Editor。新建 3D 渲染路径或自定义 RenderGraph pass 需要安装版本公布的入口和对应平台后端证据。需要发布时从 [arp-run-debug-publish](../../arp-run-debug-publish/SKILL.md) 选择配方。
