# 受光与阴影之后的 FXAA

在 Windows Vulkan 安装包的 arp-rendering 目录运行。也可把 $game 指向自己编译的 lit3d 项目 release/MyGame.exe。输入沿用[受光示例](lit3d.md)，组合模式使用[阴影几何](shadows.md)。工作流与预算见[管线参考](../references/pipeline.md)。

```powershell
$game = (Resolve-Path ./tools/arp_lit_frame.exe).Path
& $game --fxaa
& $game --shadow left --fxaa
& $game --fxaa --fxaa-threshold 1
& $game --fxaa --fxaa-threshold -1
```

前三条最后一行均为 JSON，pass=Fxaa、frames=3，第二条 shadowPasses=1，另两条为 0。阈值默认 0.125，表示线性亮度差；调高会减少参与过滤的边缘。最后一条必须非零退出并报 ARP-LIT-FXAA-THRESHOLD，改为 0.25 可恢复。仅传阈值而不开启会报 ARP-LIT-FXAA-DISABLED。在独立副本移走 shaders/fxaa.spv 时，开启必须报 ARP-LIT-FXAA-SHADER，直出仍可运行。恢复同版整套工件。

## 回放

固定原始素材、相机、默认照明和分辨率。将 $Workspace 指向新的绝对路径空目录。以下命令捕获第二帧。

```powershell
$rd = "C:/Program Files/RenderDoc"
$env:ARP_SPRITE_ANALYZER = (Resolve-Path ./scripts).Path
foreach ($mode in "fxaa","fxaa-shadow","fxaa-high") {
    $prefix = "$Workspace/lit-$mode"
    $options = @("--fxaa")
    if ($mode -eq "fxaa-shadow") { $options += @("--shadow","left") }
    if ($mode -eq "fxaa-high") { $options += @("--fxaa-threshold","1") }
    & "$rd/renderdoccmd.exe" capture -w $game --capture $prefix @options
    $env:ARP_SPRITE_CAPTURE = "${prefix}_capture.rdc"
    $env:ARP_SPRITE_EXPECT = $mode
    & "$rd/qrenderdoc.exe" --python "$env:ARP_SPRITE_ANALYZER/analyze_sprite.py"
    if ($LASTEXITCODE) { throw (Get-Content "$env:ARP_SPRITE_CAPTURE.error.txt") }
    Get-Content "${prefix}_capture.json"
}
```

回放验证最后一次绘制为非索引全屏三角形，采样前一次绘制的颜色，并直接写入呈现目标。分析器读取输入和输出纹理，核对中心与上下左右五个样本决定的混合结果，保留 -input.bmp 和 .bmp。原始三角形应有 changedPixels > 0；阈值为 1 时应为 0；带阴影的图应有三次绘制和非空 shadowPixels。修改场景后需为自己的相机、几何与颜色更新输入断言。
