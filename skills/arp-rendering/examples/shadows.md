# 独立项目的方向光阴影

Windows Vulkan。定位到安装版 arp-rendering，令 $Workspace 指向已有空目录。直接运行本包工具，或从[原生 SDK](../../arp-native-sdk/SKILL.md)生成 lit3d 项目，将 $game 换成 release/MyGame.exe。无需 Editor 和 Player。

```powershell
$game = (Resolve-Path ./tools/arp_lit_frame.exe).Path
& $game --shadow off
& $game --shadow left
& $game --shadow right
& $game --shadow invalid
```

前三次都应输出 frames=3。off 使用同一几何，不投影，shadowPasses=0；left 和 right 各有一个阴影 Pass，directionX 为 0.75、-0.75。最后一条非零退出并报 ARP-LIT-SHADOW-MODE。省略 --shadow 会切回原始单网格灯光示例，不用于阴影对照。

## 修改素材

```powershell
python scripts/author_shadow.py "$Workspace/raised.glb" --height 0.5
python scripts/author_shadow.py "$Workspace/rejected.glb" --height 0
```

第一条生成 8 个顶点、12 个索引的 GLB，材质槽 0 使用模板的外部贴图。前四个顶点是接收平面，后四个是高出平面的矩形。高度必须在 (0,0.75]，否则 ARP-SHADOW-HEIGHT；已有文件拒绝覆盖。换用高度 0.4 时选择新输出名，将生成物作为项目 shadow.glb 重新安装，阴影中心应靠近屏幕中央。模板通过 MeshAssetResource 导入。修改投影体积、焦点和预算见[管线参考](../references/pipeline.md)与[项目源码](lit3d.cpp)。

在独立测试副本中移走 shaders/basic_shadow_depth.spv，--shadow left 必须报 BASIC-FORWARD-SHADOW-SOURCE。恢复后移走 basic_shadow_lit.spv，必须报 BASIC-FORWARD-SOURCE-IDENTITY。替换时整体部署各自六件套，不能静默退回无阴影路径。

## RenderDoc 验收

仅对原始高度 0.5、默认相机、材质和分辨率使用下列断言。每次使用新目录。

```powershell
$rd = "C:/Program Files/RenderDoc"
$env:ARP_SPRITE_ANALYZER = (Resolve-Path ./scripts).Path
foreach ($mode in "off","left","right") {
    $prefix = "$Workspace/shadow-$mode"
    & "$rd/renderdoccmd.exe" capture -w $game --capture $prefix --shadow $mode
    $env:ARP_SPRITE_CAPTURE = "${prefix}_capture.rdc"
    $env:ARP_SPRITE_EXPECT = "shadow-$mode"
    & "$rd/qrenderdoc.exe" --python "$env:ARP_SPRITE_ANALYZER/analyze_sprite.py"
    Get-Content "${prefix}_capture.json"
}
```

回放检查 12 索引绘制、最终颜色、遮挡区域和资源身份。off 一次绘制、shadowPixels=0。开启后两次绘制，接收 Pass 必须采样第一条 Pass 写入的同一张 512×512 D32 图。相机距平面 2，垂直 FOV 45°，光线水平偏移量为高度乘 0.75，对应屏幕中心左右约 81.48 像素。分析器允许一个光源纹素的投影误差和像素舍入。查看同名 BMP、JSON 或失败时的 .rdc.error.txt。
