# 静态 3D 网格、材质和方向光

从本 Skill 目录执行 `./tools/arp_lit_frame.exe --light-view world`，再换成 map。两次仅修改 RenderView 的图层掩码；visibleLights 从 1 变成 0，环境光保持。查看 [selectLight](lit3d.cpp)，把代理图层从 worldLayer 改成 worldLayer | mapLayer 后重建独立工程，map 也应读到 1。stale 复现旧版本提交被拒绝，诊断为 ARP-LIT-REVISION。此例不与阴影和后处理选项叠加。

安装版 Windows Vulkan、有图形设备的桌面会话。在本 Skill 目录执行，默认隐藏窗口，--show 持续显示。无需 Editor、Player 或源码。

```powershell
./tools/arp_lit_frame.exe
./tools/arp_lit_frame.exe --intensity 0
./tools/arp_lit_frame.exe --red 0.5
./tools/arp_lit_frame.exe --intensity 1
```

前三条退出 0，最后一行 JSON 的 pass 为 BasicForwardLambert、frames=3、sections=1；intensity 和 red 对应传入值。最后一条必须失败：环境光 0.25 加方向光 1 超出 LDR 范围，报 BASIC-FORWARD-LDR-IRRADIANCE-RANGE。将强度改为 0.75。--red -1 报 BASIC-FORWARD-MATERIAL-COLOR，改回 [0,1]。在发布副本移走 assets/plant.glb、assets/atlas.yaml、shaders/basic_forward.spv 分别导致 ARP-LIT-MESH、ARP-LIT-TEXTURE、ARP-LIT-PIPELINE；每次恢复后再测下一项。

## 改成项目素材

从[原生 SDK](../../arp-native-sdk/SKILL.md)创建 lit3d，编辑 [lit3d.cpp](lit3d.cpp)。

1. 替换 plant.glb。模板用严格几何导入，世界空间、单实例，外部材质槽 0，最多 65536 顶点、196608 索引、64 段；保留非零法线与 UV。不要把内嵌 PBR 材质当成外部 Lambert。更换几何时把 lookAt 的位置和目标改到模型所在范围。
2. 替换 atlas.yaml 和 PNG，元数据 UUID、尺寸、切片必须匹配。此处采样整张线性直通 alpha 图，不使用精灵切片坐标。修改 surface 的 baseColorR/G/B；保持 shaderPackageId 和 baseColorTextureId 对应真实输入。
3. 先以纯环境光注册网格，首帧沿用该光照。后续帧设置 frame.lighting，无需重建网格。sun.direction 是光传播方向，示例沿 -Z，双面材质取法线点积绝对值；单面材质负点积截为零。修改相机或光照前先读[管线契约](../references/pipeline.md)。

## 首帧上传与后续复用

从 [lit3d.cpp](lit3d.cpp) 的 SpriteAtlasResource 开始。ResourceManager 导入图集，packRgba8TextureRows 校验数据与行距预算。材质持有跨帧纹理；首帧用 importTextureRef 引入同一对象，由 PaintUpload 复制 Pass 声明 CopyDst，回调通过上下文录制上传。BasicForward 通过材质读取同一纹理，图据此排序并转换状态。不要在项目中另起队列提交、手动插入屏障或每帧上传静态图。FXAA 用的中间颜色按在途槽复用，同样导入图并声明读写。

以下在 Windows 安装版 arp-rendering 目录运行，$Workspace 为新建的绝对路径目录。用同一场景比较首帧和第二帧。不要在同一次运行中混用两个捕获选项，否则会报 ARP-LIT-ARGS。

```powershell
$rd = "C:/Program Files/RenderDoc"
$game = (Resolve-Path ./tools/arp_lit_frame.exe).Path
$env:ARP_SPRITE_ANALYZER = (Resolve-Path ./scripts).Path
foreach ($mode in "upload-shadow","reuse-shadow") {
    $prefix = "$Workspace/$mode"
    $flag = if ($mode -eq "upload-shadow") { "--capture-upload" } else { "--capture" }
    & "$rd/renderdoccmd.exe" capture -w $game $flag $prefix --shadow left --fxaa
    $env:ARP_SPRITE_CAPTURE = "${prefix}_capture.rdc"
    $env:ARP_SPRITE_EXPECT = $mode
    & "$rd/qrenderdoc.exe" --python "$env:ARP_SPRITE_ANALYZER/analyze_sprite.py"
    if ($LASTEXITCODE) { throw (Get-Content "$env:ARP_SPRITE_CAPTURE.error.txt") }
    Get-Content "${prefix}_capture.json"
}
```

分析器从受光绘制的片元描述符找到实际采样的颜色纹理。首帧 paintCopies 只有一个事件且早于 receiver，第二帧数组为空；两帧都须通过同一阴影和 FXAA 像素检查。误用第二帧作为 upload-shadow 应失败。资源 ID 只在单份捕获内比较。

## 自动检查显示结果

仅用于原始模板。$Workspace 指向新的空目录；可把可执行文件替换为已发布的 MyGame.exe。在本 Skill 目录运行：

```powershell
$rd = "C:/Program Files/RenderDoc"
$env:ARP_SPRITE_ANALYZER = (Resolve-Path ./scripts).Path
& "$rd/renderdoccmd.exe" capture -w ./tools/arp_lit_frame.exe --capture "$Workspace/lit"
& "$rd/renderdoccmd.exe" capture -w ./tools/arp_lit_frame.exe --capture "$Workspace/ambient" --intensity 0
& "$rd/renderdoccmd.exe" capture -w ./tools/arp_lit_frame.exe --capture "$Workspace/tint" --red 0.5
foreach ($mode in "lit","ambient","tint") {
    $env:ARP_SPRITE_CAPTURE = "$Workspace/${mode}_capture.rdc"
    $env:ARP_SPRITE_EXPECT = $mode
    & "$rd/qrenderdoc.exe" --python "$env:ARP_SPRITE_ANALYZER/analyze_sprite.py"
}
```

每个回放使用独立进程并退出。检查同名 JSON 与 BMP，失败看 .rdc.error.txt。三次均为一次索引绘制、三索引、D32 深度附件，模型范围相同。像素检查按贴图原色、光照与材质乘积计算，允许 UNORM 最近值舍入。默认红色区域为 (255,50,20)，ambient 为约 (64,12,5)，tint 为约 (128,50,20)；不是按命令行输出判断。
