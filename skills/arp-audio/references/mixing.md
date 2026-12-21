# 项目音频契约

链接 ARP::Game。可运行的[项目与故障案例](../examples/audio.md)对应 [audio.cpp](../examples/audio.cpp)。

1. 在制作阶段通过 audio/audio_importer.h 与 resource/audio_package.h 导入、写包。运行时在资源所有者线程用 ResourceManager::load<AudioClipResource> 传上下文、稳定 UUID 和包路径，再 find 并检查 ready。项目示例每个包的解码预算 64 MiB。包已校验格式、长度和载荷哈希，损坏时按 ARP-SOUND-MUSIC 或 ARP-SOUND-CUE 后的明细重新制作。不要在回调中解码或读文件。
2. resource/audio_clip_resource.h 返回借用 PCM 的 AudioClipView。48 kHz，单声道复制到左右，立体声按 LR 交错。带循环点的包播放前奏后循环 [loopStartFrame, loopEndFrame)，即使 request.loop=false 也会循环。没有循环点时，request.loop=true 才会循环整段。不要把循环包用于需要自然结束的事件。
3. audio/audio_system.h 的 AudioSystem 在一个生产者线程接收命令，回调消费。设备关闭的实例才由宿主调用 render，输出缓冲至少容纳 frames × 2 个 float。设备启动后不得同时手动调用 render。先检查状态，再确认 submittedCommands、droppedCommands、activeVoices 与 renderedFrames；有效 VoiceId 只表示命令已提交，不保证已混出声音。
4. Master 对所有声部生效一次。Music、Sfx、Ui 的增益继续乘以声部音量与分组音量。示例主音量 0.5，Sfx 0.5、Ui 0.25，脉冲峰值 0.25。空间音效使用 minDistance=1、maxDistance=3、spatialBlend=1；从最小距离到最大距离线性衰减，按相对 X 方向等功率分配左右声道。用 setListener 更新听者，setPosition 更新已有 VoiceId。不是 HRTF、遮挡或混响。
5. audio/audio_cue_presenter.h 用非零事件 ID 注册 AudioPlayRequest。玩法事件到来时 present(id)，检查返回的 VoiceId；本例 1 为位置音效，2 为非空间 UI 提示。同一 ID 再次注册会替换请求。映射持有借用视图，不跟随资源重载；释放资源前必须停止调用并销毁映射，确认声部已结束或设备已关闭。
6. resource/audio_playback_registry.h 的 AudioPlaybackRegistry 为经它播放的持续音登记卸载保护。管理器和混音器都要比登记表长寿。卸载被拒绝时继续消费队列，稍后重试；队列满时不可假定停止已入队。completionObserved 是有限历史，及时消费，不能将它作为永久凭据。登记表不保护直接通过 presenter 或 mixer 提交的请求。模板在两种模式都等到停止确认后才退出播放作用域和卸载资源。
