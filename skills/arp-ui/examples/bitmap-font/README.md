# 2D 游戏字体资源

**复用已有绑定。** --binding 读取项目单页 UiBitmapFontCook/1 的字体 ID、图集 ID、字号和 token。$Font 是有授权的单字体 TTF/OTF，$Project 是项目目录，$Menu 与 $Game 是自己编译的可信程序绝对路径。它们必须支持 --font-characters。

```powershell
python scripts/rasterize_ui_bitmap_font.py --source "$Font" --binding "$Project/font.yaml" --output "$Project/Cooked" --text-exe "$Menu" --text-exe "$Game"
```

一个使用方只传一次 --text-exe。脚本逐一执行程序，按首次出现顺序去重，保留空格与数字。不能与 --characters 同用。超过 95 个不同码点报 UI-BITMAP-FONT-GLYPH-BUDGET。--binding 与手填绑定参数混用报 UI-BITMAP-FONT-BINDING；atlasPage 不为 0 报 UI-BITMAP-FONT-BINDING-PAGE。检查退出码再成套替换。旧字体的图像和字形表不参与生成。

HUD、菜单和计分板可以通过 `fontToken` 绑定 UI 字体。固定字集使用 `UiBitmapFontResource`，Cook 工具从 TTF/OTF 生成字形图集、切片和真实字形度量。玩家输入、动态字号等需求可以在支持的平台用 `UiFontSetResource` 与 `UnifiedUiAtlasRuntime` 管理字体源和字形缓存。场景中的路牌等世界空间文字用 `SpriteFontResource` 和 `SpriteTextComponent`。[字体绑定参考](../../references/fonts.md)

## 从字体文件制作并验证 HUD 字体

在已安装的 `skills/arp-ui` 目录执行。示例使用包内自带的 Droid Sans，生产时将 `--source` 改为有发行许可的项目字体。Cook 使用 Python 的 Pillow、PyYAML 和 fontTools，运行游戏不需要这些库。

```powershell
python -m pip install Pillow PyYAML fontTools
$work = Join-Path $env:TEMP ([guid]::NewGuid().ToString('N'))
$source = (Resolve-Path ./examples/bitmap-font/DroidSans.ttf).Path
python ./scripts/rasterize_ui_bitmap_font.py --source "$source" --output "$work/font-demo" --token ui.hud --size 24 --atlas-id 36236de0-5cd5-42b1-a6e1-9f25554dbcc5 --font-id 5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee
& ./tools/arp_bitmap_font_check.exe "$work/font-demo" 'SCORE 0123'
& ./tools/arp_bitmap_font_check.exe "$work/font-demo" 'SCORE 中'
```

首个验收命令应输出 `ARP-UI-FONT-READY glyphs=10 token=ui.hud sizePx=24`。第二个命令应以 `GUI-BITMAP-TEXT-GLYPH-MISSING` 退出。该 Cook 示例覆盖 U+0020 至 U+007E。把输出目录移动到另一路径后再次验证，运行时只需 `font.atlas.yaml`、`font.png` 和 `font.yaml`。`font.authoring.yaml` 可留在制作目录用于重新 Cook。

将三份运行时文件列入游戏的发布资产清单，并由宿主加载对应的两种资源。保留字体和图集 UUID，控件以 `fontToken: ui.hud` 选择字体。重新 Cook 时用同一版本的三个输出替换原有文件。验收具体游戏时，截取菜单或计分过程，核对实际文字和图集纹理绑定。

## 把菜单标题改成 MENÚ

使用上面的 `$work` 和 `$source`。先在新目录复制独立的菜单宿主及其资源，不在安装包里修改。保持菜单的 `fontToken: ui.menu`、字号 24 和 UUID 不变。两个练习使用不同目录，不把 ui.hud 和 ui.menu 两份工件登记进同一个 ResourceManager。

```powershell
$demo = Join-Path $work 'Menu Demo'
Copy-Item -LiteralPath ./tools -Destination $demo -Recurse -ErrorAction Stop
```

只在副本 `assets/menu.arpui` 把标题 `text: PAUSED` 改为 `text: MENÚ`，保存为 UTF-8。执行 `& "$demo/arp_ui_menu.exe" --score 73` 应报 `GUI-BITMAP-TEXT-GLYPH-MISSING`。这次是默认字集没收录 Ú，不代表源字体没有这个字符。

从 [菜单文档](../menu.arpui) 汇总标题和两个按钮，再从 [宿主](../ui.cpp) 的 setScore 补齐 `Score ` 后的全部十个数字。只收录本次得分 73 会导致其他分数失败。

```powershell
$chars = 'MENÚScore 0123456789ResumeRestart'
$cooked = Join-Path $work 'Cooked'
$receipt = python ./scripts/rasterize_ui_bitmap_font.py --source "$source" --output "$cooked" --token ui.menu --size 24 --atlas-id 36236de0-5cd5-42b1-a6e1-9f25554dbcc5 --font-id 5cb8fc7c-4ea2-4c37-b702-3dd4722a8fee --characters "$chars" | ConvertFrom-Json
if ($LASTEXITCODE -or $receipt.type -ne 'arp.ui-font-receipt/1') { throw 'Cook 失败' }
& ./tools/arp_bitmap_font_check.exe "$cooked" "$chars"
if ($LASTEXITCODE) { throw '字体资源检查失败' }
Copy-Item -LiteralPath "$cooked/font.yaml","$cooked/font.atlas.yaml","$cooked/font.png" -Destination "$demo/assets" -ErrorAction Stop
& "$demo/arp_ui_menu.exe" --score 73
& "$demo/arp_ui_menu.exe" --score 999999
```

成功：Cook 回执 `glyphs=26`（去重码点数），预检 `glyphs=33`（文本长度），两次运行分别为 `quads=28` 和 `quads=32`，操作都为 `continue`。正式项目应将工件放回制作项目并重新构建发布，不能直接改已封包的资源。保留字体对应的许可和声明。

失败练习：用新输出目录，改为 `--characters "中"`。随包字体应在写入前报 `UI-BITMAP-FONT-SOURCE-MISSING U+4E2D`。应选择覆盖该码点的授权字体；不能把替代方框当成成功。更多边界见[字体契约](../../references/fonts.md)。

## 截帧复验

将 RenderDoc 加入 PATH，沿用上面的变量。此检查针对本课指定的字集顺序、文档和分数。

```powershell
$env:ARP_MENU_SCRIPTS = (Resolve-Path ./scripts).Path
$env:ARP_MENU_CASE = 'font'
$env:ARP_MENU_CAPTURE = "$work/menufont_capture.rdc"
$env:ARP_MENU_FONT_SHA256 = $receipt.rgba8Sha256
& renderdoccmd capture -w "$demo/arp_ui_menu.exe" --capture "$work/menufont" --score 73
Start-Process qrenderdoc.exe -ArgumentList ('--python "{0}/analyze_menu.py"' -f $env:ARP_MENU_SCRIPTS) -WindowStyle Hidden -Wait
Get-Content "$work/menufont_capture.json"
```

检查 `indexed=28`、`atlasSize=[768,96]`、`atlasSha256` 与回执一致、errors 为空；同名 BMP 应显示带重音的标题。校验对象是实际采样的 RGBA 字节，不是 PNG 文件字节。失败时查看 `.rdc.error.txt`。
