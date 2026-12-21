# 2D 字体的加载与绑定

| 用途 | 资源 | 文字入口 |
|---|---|---|
| 固定内容的 HUD、计分与菜单 | `UiBitmapFontResource` 和它依赖的 `SpriteAtlasResource` | ArpUI 控件 `fontToken`，或原生 `UiDrawCommand::fontToken` |
| 需要运行时字号、字体回退或变化字集的 UI | `UiFontSetResource` 管理已登记的字体源，`UnifiedUiAtlasRuntime` 准备字形缓存 | 控件 `fontToken` 和显式字号，按所选字体、字集和平台核对覆盖范围 |
| 世界空间 Sprite 文字 | `SpriteFontResource` 引用已就绪的 `SpriteResource` | `SpriteTextComponent` 的 `fontResourceId` 和 `text` |

## 固定 UI 字体

`scripts/rasterize_ui_bitmap_font.py` 默认制作 U+0020 至 U+007E。可用 `--characters` 指定完整的静态字集，按首次出现顺序去重，不会隐含补入 ASCII。输入为单一具备 Unicode cmap 的 TTF/OTF。工具核对字符映射，按每个码点生成独立字形和度量，不做字体回退、组合字符归一化、复杂文本塑形或双向排版。重音练习用预组合的 U+00DA。不要由这个例子推断 SpriteTextComponent 已支持非 ASCII。

本课宿主和检查器最多 95 个字形、128 KiB 单份元数据和 16 MiB 图集。字集为空或去重后超过 95 报 `UI-BITMAP-FONT-GLYPH-BUDGET`；控制字符报 `UI-BITMAP-FONT-CODEPOINT`；源字体缺字报 `UI-BITMAP-FONT-SOURCE-MISSING`；超出图集字节预算报 `UI-BITMAP-FONT-ATLAS-BUDGET`。大字集要选择能承载相应预算的宿主或受支持的动态字体路径。更换字体时重新制作整套资源，核对 sourceFontSha256 和 rgba8Sha256；混用新旧图集会触发 `UI-BITMAP-FONT-PIXEL-IDENTITY`。

用 `ResourceManager::load<SpriteAtlasResource>` 加载 `font.atlas.yaml` 与 `font.png`。随后用 `ResourceManager::load<UiBitmapFontResource>` 加载 `font.yaml` 并提供图集 UUID 和预算。`font.yaml` 保存 `fontToken`、`sizePx`、字形切片和从源文件提取的 advance/bearing。发布后用包内检查工具验证解码像素哈希、身份和文本覆盖。[制作与验证](../examples/bitmap-font/README.md)

使用原生 GUI ordered 路径时，先用 `GuiOrderedRenderer::registerBitmapFont` 注册已加载字体。把 UI 文本命令交给 `BitmapTextResolver::resolve`，随后用 `GuiOrderedRenderer::addPass` 交给 RenderGraph。生产工具应保持字体加载、布局与 GPU 提交的入口一致。文字命令的 `fontToken` 必须和字体资源匹配。

## 世界空间文字

只需要文字跟随场景对象、字号固定时，优先选择[正交相机名牌](../examples/menu.md)：World2DAnchorComponent + WorldAnchorProjector 将对象投影到 UI，再和 HUD 共享 UiBitmapFontResource。它不是深度测试的场景精灵。需要随物体缩放和参与精灵排序时才用下方 SpriteTextComponent，注意其字集限制。

先登记并加载 atlas 和 glyph 对应的 Sprite 资源，再加载 `SpriteFontResource`。其 `SpriteFontResourceDesc` 包含 `maxTextBytes` 和 `glyphs`。复用已制作的 UiBitmapFontResource 时，按 glyph(codepoint) 的 sliceName 加载精灵，调用 appendSpriteGlyph(codepoint, sprite, desc)。接口要求同一图集、切片和 pixelsPerUnit=sizePx，按 advanceX、bearingX、bearingY、切片尺寸与轴心计算世界单位的 advance 和 pivotOffset。不要重复叠加偏移。手工声明的像素字形默认 pivotOffset 为零，即精灵轴心直接对齐排版笔位置。

SpriteTextLayout 使用现有 Han 标签排版服务，支持已收录的基础汉字、拉丁字母和数字，按 UTF-8 字节计算容量，maxTextBytes 上限 512。组合附标、双向排版和自动补字不在范围内。若要和 HUD 使用同一个字体工件，制作时应包含两边所需字集。见[原生项目](../../arp-native-sdk/SKILL.md)的场景精灵文字。

在 Editor 的 `SpriteTextComponent` 中填入 Ready 的 `fontResourceId`、`text`、`tint` 和 `layer`，再保存并重开核对 UUID。原生宿主可使用带 `ResourceManager` provider 的构造入口，按同一组 `SpriteTextEditorProperties` 绑定字体。运行时用 `set_text` 更新文本并处理返回的失败。`SceneSpriteExtractor` 将组件文字交给现有 2D sprite 渲染路径。选用此路径时，项目宿主需要接入字体及组件的加载和工件发布。

未知字符或字体类型不匹配时，检查字体身份、资源 Ready 状态和发布后的字集。截图验收时用 RenderDoc 检查实际字形纹理、位置和裁剪。[渲染与捕获](../../arp-rendering/SKILL.md)
