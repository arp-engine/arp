# 独立暂停菜单和计分 HUD

## 菜单外部图标

在本包目录，运行 `./tools/arp_ui_menu.exe --score 73 --icon ship0`；预期 externalImages=1、score=73，标题左边有图标。改为 ship1 后应显示下一帧。--icon missing 报 ARP-MENU-ICON-SLICE，--icon harbor 超出 48×40 预留槽报 ARP-MENU-ICON-SIZE，改回 ship0 即可。省略 --icon 保留普通菜单。

[项目代码](ui.cpp) 使用 Resource 加载 assets/atlas.yaml 及配套 PNG，将切片的像素矩形换算成归一化 UV。独立贴图通过 uploadTextureRgba8Graph 准备，GuiExternalImage::create 以图集规定的最近邻过滤创建绑定。使用 icon.binding(iconAtlasId) 得到同一份绑定供声明和录制，保持 icon 到录制完成。不要手填描述符或拼接多个对象的视图和纹理。RenderDoc 检查沿用本页流程，将 ARP_MENU_CASE 设为 ship0 或 ship1，默认 640×360、分数 73；检查 regionHashes.icon 变化且字体图集摘要不变。

工具自带图集的 UUID 在 [icon_binding.h](icon_binding.h)。需要把自己的 PNG 绑定到可发布工程时，切换到[原生 SDK](../../arp-native-sdk/SKILL.md) 的“自有 PNG 制作菜单图标”。

字体资源的初始上传由 GuiRenderer 负责。用 UiBitmapFontResource 及其关联图集准备字体，普通命令路径通过上传图将整张图集置为 ShaderRead。绘制时仍须调用 declareGraphInputs 声明字体图集读取，再在菜单 Pass 内调用 recordPass。不要在项目里重建字体图集或再次提交上传。这里不涉及运行时增量字形更新。

## 场景锚点与固定 HUD

在安装版 arp-ui 中运行。以 title 标签模拟角色名牌，分数仍是固定 HUD。两者共用同一份由 Resource 加载的字体和图集：

```powershell
./tools/arp_ui_menu.exe --score 73 --camera-x 0
./tools/arp_ui_menu.exe --score 73 --camera-x 1
./tools/arp_ui_menu.exe --score 73 --camera-x 2
```

前两条 anchorX 从 70 变为 30，anchorY=40，得分和焦点不变。第三条超出模板预留区域，报 ARP-MENU-ANCHOR-BOUNDS。还原相机或调整目标位置。视口缩放前的数字使用画布坐标。

对照 [ui.cpp](ui.cpp) 中的 projectTitle：把非交互标签的 WidgetId 交给场景对象的 World2DAnchorComponent。用同一份场景快照解析正交相机并调用 WorldAnchorProjector::project。将投影矩形与裁剪区域一起应用到该标签的绘制命令，再与分数一起交给 BitmapTextResolver。不要为场景标签创建第二份字体图集。动态对象应在相机或物体变化时重新投影并标记命令需要更新。本例是静态镜头对照，不负责重定位交互控件的命中区域或实现透视遮挡。

## 菜单和焦点

在安装包 skills/arp-ui 下运行。Windows、Vulkan，工具不依赖别的 Skill。默认隐藏窗口跑三帧，第二帧激活当前焦点。读标准输出 JSON 和进程退出码。

```powershell
& ./tools/arp_ui_menu.exe --score 73
& ./tools/arp_ui_menu.exe --score 73 --next --size 960 600
& ./tools/arp_ui_menu.exe --score 999999 --size 960 360
& ./tools/arp_ui_menu.exe --show
```

第一条返回 score=73、focus=resume、action=continue、quads=30。第二条切换焦点并触发 reset，score=0、focus=restart、scale=1.5、y=30、quads=29。第三条两侧各留 160 像素，quads=34。可见窗口用上下键或 Tab 移动焦点，Enter 激活，或用鼠标左键点击，Esc 退出后读最后的操作。示例只发出操作，不启动另一个关卡。

回放窗口像素点击：`./tools/arp_ui_menu.exe --score 73 --size 960 600 --click 100 416` 应重开并清零。改为 --click 960 416 报 ARP-MENU-CLICK-BOUNDS。用 --size 960 360 对照 --click 223 140 与 --click 224 140，只有后者触发 continue。修改菜单中 resume 的 rect.x 后按[原生 SDK](../../arp-native-sdk/SKILL.md)的“按窗口像素点击菜单”重新发布测试。

**修改**：在独立工作目录复制整个 tools 文件夹，修改副本 assets/menu.arpui 的按钮文字或 rect 后运行其中的程序。改动游戏状态与绑定代码看 [ui.cpp](ui.cpp) 和[契约](../references/menu.md)。重新制作字体按[字体示例](bitmap-font/README.md)，token 用 ui.menu，字号 24，保留对应 UUID、三件套与许可文件。以新项目编译时，原生 SDK 的 ui 模板已经自带同一份源码和资产；修改模板副本的 menu.arpui 后重新安装到 release。

**运行中更新**：`& ./tools/arp_ui_menu.exe --score 73 --update-score 123456` 在第二帧调用 PauseMenu::setScore，焦点保持 resume、分数变为 123456、quads=34。传 --next 时先更新再执行 reset。--update-score 与 --show 互斥。文档 score 节点必须含一个 `{score}`，可以调整前后文字；这是宿主约定，不是任意 ArpUI 字段都会自动替换。旧模板的 Score 0 要改为 Score {score}，否则报 ARP-MENU-SCORE-TEMPLATE。

制作字体时，给本包 scripts/rasterize_ui_bitmap_font.py 传 `--menu-exe ./tools/arp_ui_menu.exe` 代替手写 --characters。它运行可信菜单的 --font-characters，按当前文档与运行时数字生成字集，不要求旧字体包含新文案。先在安装包副本中替换 tools/assets/menu.arpui，再导出字符。见[字体制作](bitmap-font/README.md)。

**反例**：运行 --score 1000000 得 ARP-MENU-SCORE；--size 0 360 得 ARP-MENU-EXTENT。仅在副本把 score 节点改名得 ARP-MENU-BINDING，或把 reset 事件改成 open 得 ARP-MENU-ROLE。把任意 fontToken 改成 ui.wrong 得 GUI-BITMAP-TEXT-FONT-MISMATCH。每次还原后再试下一项，失败应非零退出。

**RenderDoc**：另需 renderdoccmd 和 qrenderdoc，在可写工作目录下指定现有的绝对路径 $Workspace。以下以第二个场景为例。也可将 $exe 换成已发布的 MyGame.exe。

```powershell
$exe = (Resolve-Path ./tools/arp_ui_menu.exe).Path
$env:ARP_MENU_SCRIPTS = (Resolve-Path ./scripts).Path
$env:ARP_MENU_CASE = 'restart'
$env:ARP_MENU_CAPTURE = "$Workspace/menu-restart_capture.rdc"
& renderdoccmd capture -w $exe --capture "$Workspace/menu-restart" --score 73 --next --size 960 600
& qrenderdoc --python "$env:ARP_MENU_SCRIPTS/analyze_menu.py"
```

分析器只针对原始文档和字集。第一、三条命令的 ARP_MENU_CASE 分别设为 resume、wide，并同步修改捕获路径和游戏参数。回放检查实际 Present 目标、索引绘制数、字形纹理绑定、四个区域的像素变化、焦点颜色和留边，输出同名 BMP 和 JSON；错误写入 .rdc.error.txt 并非零退出。expectedScore 是用例输入，不能代替核对画面中的具体数字。
