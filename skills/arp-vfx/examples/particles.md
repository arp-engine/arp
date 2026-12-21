# 独立项目的精灵粒子

在 Windows Vulkan 安装包的 arp-vfx 目录运行，或将 $game 换成原生 sprite2d 模板的 release/MyGame.exe。所有资源相对程序自身定位。模板与工具使用同一份 [特效配置](spark.yaml)。

```powershell
$game = (Resolve-Path ./tools/arp_sprite_frame.exe).Path
& $game --particles 1
& $game --particles 1 --world
& $game --particles 1 --behind
& $game --particles 300
& $game --particles 0
& $game --particles 1 --clear
```

读取末行 JSON。固定步长 0.125 秒，首步生成，第二步对象沿 X 移动 0.5，第三步寿命达到 0.25 秒。使用原始配置时：

| 参数 | spawned | dropped | retired | alive | middleX | layer |
|---|---:|---:|---:|---:|---:|---:|
| 1 | 1 | 0 | 1 | 0 | 0.5 | 1 |
| 1 --world | 1 | 0 | 1 | 0 | 0 | 1 |
| 1 --behind | 1 | 0 | 1 | 0 | 0.5 | -1 |
| 300 | 256 | 44 | 256 | 0 | 0.5 | 1 |

最后两条分别非零退出并报 ARP-SPRITE-BURST、ARP-SPRITE-EFFECT-MODE。使用正整数，粒子测试不能与 --clear 同时开启。可在项目副本的 assets/spark.yaml 将 lifetimeSeconds 改为 0.5，此时第三步 alive=1、retired=0；改为 0 则应报 ARP-2D-EFFECT-PROPERTIES。还原为 0.25 再做下列像素检查。

动画联动：运行 `& $game --animation loop --particles 1 --burst-event 102`，此时不在启动时发射，而是进入第二帧时发射。第三步 triggers=1、alive=1、retired=0。改成 999 报 ARP-SPRITE-BURST-EVENT，换回项目帧表中可进入的事件 ID。组合模式可加 --show 连续预览，单独粒子模式只做三帧采样。

## RenderDoc

令 $Workspace 指向全新绝对路径空目录。使用默认相机和图集。分析器读取第二次呈现的实际图像，验证全帧像素、遮挡、透明混合与实例数。

```powershell
$rd = "C:/Program Files/RenderDoc"
$env:ARP_SPRITE_ANALYZER = (Resolve-Path ./scripts).Path
foreach ($mode in "front","world","behind","limit") {
    $prefix = "$Workspace/sprite-$mode"
    $options = @("--particles","1")
    if ($mode -eq "limit") { $options[1] = "300" }
    if ($mode -in "world","behind") { $options += "--$mode" }
    & "$rd/renderdoccmd.exe" capture -w $game --capture $prefix @options
    $env:ARP_SPRITE_CAPTURE = "${prefix}_capture.rdc"
    $env:ARP_SPRITE_EXPECT = "particles-$mode"
    & "$rd/qrenderdoc.exe" --python "$env:ARP_SPRITE_ANALYZER/analyze_sprite.py"
    if ($LASTEXITCODE) { throw (Get-Content "$env:ARP_SPRITE_CAPTURE.error.txt") }
    Get-Content "${prefix}_capture.json"
}
```

前景可见 4096 像素，背后可见 2048，世界模式中心 X=320、跟随模式 X=384。压力模式一次绘制 257 个实例，含 1 个底图。修改项目时先核对[资源与预算契约](../references/sprite-effect.md)，再按自己的坐标、颜色和步长修改断言。
