# 项目 C++ 序列帧与事件契约

链接 ARP::Game，包含 2d/sprite_resources.h、2d/sprite_animator.h、2d/sprite_draw_plan.h。安装版 examples/sprite2d.cpp 与 SDK 的 sprite2d 模板使用相同源文件。项目无需示例宿主或 Editor。

1. 在资源和游戏状态所有者线程用 ResourceManager 载入图集，再用独立 UUID、图集 UUID、切片名加载 SpriteResource。每帧的 spriteId 引用切片 UUID，不能填图集 UUID、文件名或像素坐标。保证图集、切片和片段在播放期间均为 Ready。
2. 按顺序向 core::pmr::Vector<scene2d::SpriteAnimationFrame> 追加 {spriteId, seconds, eventId}。用 resources.load<scene2d::SpriteAnimationResource>({}, clipId, std::move(sequence), loop) 构建依赖，检查 success 和 diagnostics。空列表报 ARP-2D-ANIMATION-EMPTY，非正或非有限秒数、引用未准备的帧报 ARP-2D-ANIMATION-FRAME-INVALID。
3. 构造 SpriteAnimator(eventBudget)，play 传入 resources.find<scene2d::SpriteAnimationResource>(clipId)。从第 0 帧开始，不产生起始事件。先取 sprite() 构建首帧；每次 advance(gameSeconds) 成功后消费 events()，再取当前 sprite() 更新绘制计划。packet 通过 Scene2DRenderPipeline 的 RenderGraph 路径绘制。不要在绘制回调里加载资源。
4. Frame 表示进入新帧，携带零基 frame 和项目自定 eventId。循环边界按 Loop、Frame(0) 的顺序产生两条。非循环最后一帧到期产生一次 Completed，completed() 为真且末帧保留。一次推进可能跨多帧，务必按顺序处理，不能只看最后一个 spriteId。事件列表只在当前操作后有效。
5. setSpeed 只接受有限非负倍率；setPaused(true) 后推进不会积累欠时。重新 play 不重置速度或暂停。无效时间报 ARP-2D-ANIMATION-DELTA，已失效片段报 ARP-2D-ANIMATION-STALE。资源重载后重新解析依赖并 play 新句柄。
6. 预算按一次推进中最坏跨帧数和循环次数之和确定，单次播放另计结束事件。超出报 ARP-2D-ANIMATION-EVENT-CAPACITY，整步回滚且不留部分事件。应在初始化时按最大步长、倍率及最短帧长配置，或分步推进并逐步消费；循环边界单步至少需要两条。禁止忽略错误继续计时。
