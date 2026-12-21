# 项目菜单：公开契约

链接 ARP::Game，使用[菜单项目](../examples/ui.cpp)。以下为 Windows Vulkan 项目 C++，不是脚本反射，也不是自动求值的绑定语言。

1. 资源线程中按 ResourceManager 的所有者约束顺序加载。用 ui/ui_document_resource.h 的 UiDocumentResourceLoadDesc 明确 UUID、文件、别名、状态、documentContract=ui.document/v1 和读取上限。调用 loadUiDocumentResource，再按 UUID 查找并检查 ready、data。模板限制 64 KiB、16 个控件。用 ui/ui_document.h 的 instantiateUiDocument 创建独立的可变实例；同一资源可实例化多次。不要修改共享 document 或依赖初始化时的 drawPlan 反映新分数。
2. [文档](../examples/menu.arpui)中 canvas 的 width、height 是设计分辨率，dpi 为元数据。节点 id 是 sourceId；layer 不是事件名。按 widgetIdForSourceNodeId 解析实例内 WidgetId，校验 findControl 的类型和资源 bindings 的 eventRole。实例重建必须重绑，不能持久化 WidgetId。resume、restart 两个 Button 的角色是 continue、reset，score 是 Label。找不到控件或事件不匹配时，先查 ARP-MENU-BINDING、ARP-MENU-ROLE。
3. 在 UI 所有者线程提交游戏状态。ui/ui.h 的 UiControlRuntime::setValue 接收 UiControlValue，Label 用 fromText，Slider 用 fromNumber，Checkbox 用 fromBool。模型到视图用 Silent，显式通知才用 Notify；核对返回值。反向用 dispatch 返回的 clicked、focusedWidget 和控件 value() 写回游戏状态。示例在重启事件后把分数归零并刷新 Label。不要把类型错误或循环通知当成功。UiGameScreenDocument 的绑定元数据不会自动读取项目字段。
4. 菜单打开时 requestFocus；KeyboardNext、KeyboardPrevious、KeyboardActivate 和 WindowFocusLost 走 dispatch。失焦后先恢复导航再激活。鼠标左键用带绝对位置的按下与释放事件；移动用 PointerMoved，不把 MouseMoved 的增量当作绝对位置。先将客户区逻辑位置换成窗口像素，再反算画布坐标。不要把留边坐标钳到控件上，也不要在画布外丢弃释放事件。菜单消费的事件不再转发给玩法。手柄和触控需另外接入。
5. 数据、焦点或布局变化后，buildUiDrawPlan 重新提取控件。ui/draw_plan_lowerer.h 的 DrawPlanLowerer 需要明确的样式色、文字 fontToken。先通过 ResourceManager 加载 SpriteAtlasResource，再加载引用该 UUID 的 UiBitmapFontResource。renderer/gui/bitmap_text_resolver.h 的 BitmapTextResolver::resolve 使用字形度量，不手写字形切片。示例支持 Box、Text，预留 128 个绘制命令。字体元数据 128 KiB、图集解码 16 MiB、95 个 ASCII 字形，缺字会失败。更换字集要同步调整预算和授权。
6. renderer/sprites/sprite_view.h 的 Viewport2DMapping::configure 取等比适配的 scale 与 origin。先在设计像素中解析字形，再对 rect 和 clipRect 同时做缩放和平移，不修改纹理 UV。示例支持启动时指定物理窗口尺寸，区间 320×180 到 3840×2160；运行中表面变化报 ARP-MENU-EXTENT。本次不覆盖运行时重建交换链、安全区或复杂文字排版。
7. renderer/ui/gui_renderer.h 的 GuiRenderer::create 持有已准备的字体图集和不可变索引。每帧导入取得的交换链图像，清屏后创建叠加 Pass。用同一 FrameGraph 和 PassBuilder 调 declareGraphInputs，登记片元采样和索引读取，再声明附件 Load/Store，回调中 recordPass。未就绪报 GUI-GRAPH-NOT-READY。自定义外部纹理也必须逐项声明。graph.execute 后仅用该次 submissionCompletion 呈现。控件实例、资源与命令要活到消费结束，退出前 drainGpuForShutdown。

**诊断顺序**：ARP-MENU-DOCUMENT 核对 UUID、Schema、文件与节点；ARP-MENU-ATLAS/FONT 核对三件套、UUID 和预算；ARP-MENU-STYLE 核对样式表；ARP-MENU-TEXT 后的 GUI-BITMAP-TEXT-FONT-MISMATCH 或 GUI-BITMAP-TEXT-GLYPH-MISSING 核对 token 与字集。ARP-MENU-PIPELINE 核对同版本 gui_overlay 工件。ARP-MENU-GRAPH、ARP-MENU-RECORD 和 ARP-MENU-PRESENT 要分别检查图依赖、录制预算和提交完成对象。
