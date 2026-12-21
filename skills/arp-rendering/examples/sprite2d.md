# 从图集到 Vulkan 交换链

Windows MinGW 开发包，Vulkan 图形设备和桌面会话。从本 Skill 目录运行，默认隐藏窗口并呈现三帧。带 --show 可持续显示，关闭窗口结束。示例固定为 640×360，窗口尺寸变化时报 ARP-SPRITE-EXTENT，不演示重建交换链。

```powershell
./tools/arp_sprite_frame.exe
./tools/arp_sprite_frame.exe --camera-x 0.5
./tools/arp_sprite_frame.exe --clear
```

1. 查看最后一行 JSON：Scene2D、frames=3、draws=1，中心 (320,180)。相机右移 0.5，中心改为 (256,180)。传 nan 应非零退出并报 ARP-SPRITE-CAMERA。
2. --clear 用 ProjectClear 替代精灵管线，draws=0。只清空颜色附件，不分配虚假绘制。可在项目 [sprite2d.cpp](sprite2d.cpp) 修改 clearFrame 的清屏色，重新构建。回放器断言针对原始测试颜色，修改后需同步明确新预期。
3. 在独立的发布副本移走 assets/atlas.png，应报 ARP-SPRITE-ATLAS；恢复后移走 shaders/scene_2d_sprites.spv，默认模式应报 ARP-SPRITE-PIPELINE。恢复同版工件套件，不允许降级到占位纹理、运行时编译或裸 RHI。

## 场景精灵文字

在安装版 arp-rendering 中运行：

```powershell
./tools/arp_sprite_frame.exe --world-text A17A
./tools/arp_sprite_frame.exe --world-text A17A --behind
./tools/arp_sprite_frame.exe --world-text "得分 73"
```

默认字体下前两条均为 glyphs=4、draws=2。layer=1 时可见，layer=-1 时文字在不透明精灵后面，仍参与绘制。第三条故意使用默认包未收录的字形，报 ARP-SIGN-GLYPH-MISSING。更换字体按[原生 SDK](../../arp-native-sdk/SKILL.md)的场景精灵文字示例操作。

[sprite2d.cpp](sprite2d.cpp) 的 worldText 使用已制作的字体图集、SpriteFontResource 和 SpriteTextComponent。只对静态标牌抽取一次。移动或更新文字时重新提取场景并构建绘制包。文字和背景同走 Scene2DRenderPipeline，不另开 UI 覆盖层。此模式只演示静态标牌，不能附加粒子或动画参数。

## 让序列帧触发粒子

在安装版 arp-rendering 目录运行。先看三帧结果，再加 `--show` 持续预览：

```powershell
./tools/arp_sprite_frame.exe --animation loop --particles 1 --burst-event 102
./tools/arp_sprite_frame.exe --animation loop --particles 1 --burst-event 102 --trace-events
./tools/arp_sprite_frame.exe --animation loop --particles 1 --burst-event 102 --show
./tools/arp_sprite_frame.exe --animation once --particles 1 --burst-event 101
```

默认图集的第一帧事件为 101，第二帧为 102。第一条得到 spriteFrame=0、triggers=1、spawned=1、alive=1。第三条故意绑定单次播放不会重新进入的首帧，报 ARP-SPRITE-BURST-EVENT。改用 102，或改为 loop 让回环重新进入首帧。组合模式必须显式指定触发事件，否则报 ARP-SPRITE-EFFECT-MODE。

移植 [sprite2d.cpp](sprite2d.cpp) 时按这三处改：

1. **资源绑定**：[帧表](sprite_binding.h) 绑定切片与事件。loadSprite 通过 ResourceManager 解析 UUID；动画和粒子可共享同一个精灵，同一 UUID 对应不同切片时报 ARP-SPRITE-SLICE-ID。粒子寿命、颜色和排序来自 assets/spark.yaml。
2. **触发时机**：play 只设置初始画面。每次 advance 后遍历全部 Frame 事件，用事件 ID 计数。不要按当前贴图或帧索引判断，这会在停留时重复发射，跨帧时又漏发。ParticleScene::applyAnimation 更新同一个精灵组件，向发射器提交本步所有匹配的粒子数。
3. **同帧绘制**：先 fixedUpdate，再由 SceneSpriteExtractor 抽取场景。将同一份 SpriteDrawPlan 生成的包传入 Scene2DRenderPipeline::renderGraphFrame。不要在特效分支再单独提交一次绘制。换用项目图集的对照实验见[原生 SDK](../../arp-native-sdk/SKILL.md)。

## 捕获与自动核对

需要带 RenderDoc 应用接口的开发包及本机 RenderDoc。选已存在的空工作区，使用新的文件名前缀防止误读旧捕获。以下在安装版 Skill 目录执行。可将工具路径换为独立宿主 MyGame.exe。

```powershell
$rd = "C:/Program Files/RenderDoc"
$env:ARP_SPRITE_ANALYZER = (Resolve-Path ./scripts).Path
& "$rd/renderdoccmd.exe" capture -w ./tools/arp_sprite_frame.exe --capture "$Workspace/pan" --camera-x 0.5
$env:ARP_SPRITE_CAPTURE = "$Workspace/pan_capture.rdc"
$env:ARP_SPRITE_EXPECT = "256"
& "$rd/qrenderdoc.exe" --python "$env:ARP_SPRITE_ANALYZER/analyze_sprite.py"
```

回放器运行在专用 qrenderdoc 进程，结束时退出该进程。成功生成同名 BMP 和 JSON，失败查看 .rdc.error.txt。检查的是最终 Present 纹理而非命令行坐标。平移时 bounds=[192,116,319,243]，红绿各 8192 像素，单实例六顶点。去掉相机参数并设置期望为 320，左边界应为 256。用 --clear 替代相机参数、期望为 clear，应有 230400 个绿色像素且无 Draw。ARP-SPRITE-CAPTURE-BEGIN 表示没有成功开启捕获，检查注入和开发包版本。
