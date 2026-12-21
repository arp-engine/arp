---
name: arp-ui
description: Build ARP game UI, menus and HUDs. Bind gameplay data and keyboard focus to ArpUI controls, scale the canvas, cook font resources and verify RenderGraph output.
---

# ARP 界面与控件

在[独立菜单工程](examples/ui.cpp)中查找 `gui.declareGraphInputs(graph, pass, bindings)`。先创建 GuiRenderer，再在声明 GUI Pass 时登记图集和四边形索引缓冲，检查返回值，最后录制。GUI-GRAPH-NOT-READY 表示准备资源尚不可用，不能继续提交。若项目自行提供外部图像，声明和录制须使用同一组绑定，sampledTexture 必须是创建采样视图的父纹理；缺少资源 ID、描述符集或父纹理时报 GUI-GRAPH-EXTERNAL-BINDING。普通菜单不需要外部绑定，编辑器视口不是项目资产。

给菜单添加独立图集切片，见[菜单外部图标](examples/menu.md#菜单外部图标)。用 GuiExternalImage 创建绑定。GUI-GRAPH-EXTERNAL-PARENT、GUI-GRAPH-EXTERNAL-VIEW 分别指向父纹理和描述符写入的视图不匹配；GUI-GRAPH-EXTERNAL-UNDECLARED 表示当前 Pass 中没有声明这张纹理的片元读取。

菜单和游戏共用一份静态字体时，用[复用已有绑定](examples/bitmap-font/README.md)的 --binding 读取项目身份，重复传 --text-exe 合并文案。Windows 独立项目的修改与发布见[原生 SDK](../arp-native-sdk/SKILL.md)的 Sky Relay 中文计分。

跟随物体的动态文字使用[原生 SDK](../arp-native-sdk/SKILL.md)的 mixed2d 计分牌。用 SpriteTextComponent 复用 UI 字体资源；从项目脚本导出字集，修改中文文案后重做字体。屏幕菜单继续使用本包的控件和布局。

区分更新文字与补充字形。分数变化且数字已收录时，只更新文本绑定。出现 GUI-BITMAP-TEXT-GLYPH-MISSING 时，先合并菜单与运行时文案的字集，再重做字体资源并通过 Resource 加载。引擎的 GUI 图集区域更新只上传已有像素，由 RenderGraph 管理写入和采样状态，不会从缺字推断字体、生成字形或修改已发布的字体包。

原生项目从[暂停菜单与计分 HUD](examples/menu.md)开始。输入为 ArpUI 文档、项目数据、目标分辨率和已 Cook 的字体，输出为控件状态、操作结果和 RenderGraph 画面。先用包内工具复现，修改 [menu.arpui](examples/menu.arpui) 与 [ui.cpp](examples/ui.cpp)，再按[宿主接线与诊断](references/menu.md)接入自己的游戏。新项目可选[原生 SDK](../arp-native-sdk/SKILL.md)的 ui 模板。此流程不需要 Player。

制作小型 2D 游戏的计分 HUD 时，从[发布 Skill](../arp-run-debug-publish/SKILL.md)选择点击拾取配方。Window2D 的 `hud` 支持由一个场景对象的活动状态切换两段固定文字，已有字体工件、发行许可和 RenderDoc 回放。此入口不是任意 ArpUI 文档或动态字集的加载器。

从[控件事件示例](examples/control-events.md)获取已验证的布局和事件输入。编辑 ArpUI 文档时保留控件身份，按绑定要求配置 `sourceId`。先验证加载和事件，再用适用项目的真实运行帧验证可视效果。

为计分、HUD 或菜单文字选择项目字体资源。用包内 Cook 工具生成固定字集的字体工件，通过 Resource 加载并按 `fontToken` 绑定。先做[字体替换与缺字练习](examples/bitmap-font/README.md)：用 `--characters` 传入菜单文本、空格和动态数字，区分源字体无该字符与已发布工件漏收字符。场景中的文字用 `SpriteTextComponent` 引用 `SpriteFontResource`，不要手写字体图集。[字体绑定参考](references/fonts.md)
