---
name: arp-audio
description: Cook WAV or MP3 assets for ARP games, build looping music and positional sound cues, mix bus volumes, and verify offline PCM separately from live device playback.
---

# ARP 声音

制作一次性提示音可用本包的 `./tools/arp_audio_preview.exe wav ./examples/pulse.wav --cook-encoded "$Workspace/Pulse.arpaudio"`。这个模式在包中保留已校验的原始音源，加载时解码，不支持循环点。带循环的音乐应使用 --cook 和 --loop。要把制作工具留在项目中，参见 [原生 SDK](../arp-native-sdk/SKILL.md) 的 audio 模板。

调节主音量、音乐、场景音效和 UI 提示时，先做[分组静音](examples/audio.md)。用同一份音效分别触发事件 1 和 2，检查是否只静音了正确的总线。静音不会自动停播或释放资源。

脚本控制声音：从[原生 SDK](../arp-native-sdk/SKILL.md)的 mixed2d 音效练习开始。用 --cue-wav 换提示音，在 logic.arp 设置总线，分别验证停止、销毁对象和切场景前卸载。这个项目走 AudioPlaybackRegistry 和离线混音器；只拿到 ResourceHandle 不能保活播放中的 PCM。

序列帧驱动音效：在[原生 SDK](../arp-native-sdk/SKILL.md)选 sprite2d 的“动画事件触发音效”。通过 --cue-wav 导入一次性音效，用 --cue-event 指定进入事件，和粒子分开绑定。当前是项目 C++ 的 AudioCuePresenter 流程，不能推断所有脚本宿主都自动派发音频。

浏览器项目参阅[原生 SDK](../arp-native-sdk/SKILL.md) 的 Sky Relay 音乐总线练习。普通游戏在用户点击或触摸后检查 Web Audio 输出，自动回放使用显式离线混音。音频设备回调运行时禁止同时手动调用 render。

项目 C++ 从[独立混音项目](examples/audio.md)开始。输入是音乐、音效包与事件 ID，输出为循环、峰值、播放完成或设备回执。安装版包内自带 Windows 工具及资源；原生 audio 模板提供相同的可编辑[宿主代码](examples/audio.cpp)。导入、线程和生命周期见[混音契约](references/mixing.md)。

先标明音乐、音效或 UI 提示的用途，再验证源文件的格式、采样时长和混音峰值。安装版的离线工具使用与运行时相同的解码器和混音器，输出 48 kHz PCM 帧数、解码后声道数和归一化峰值。[脉冲音示例](examples/preview.md)

接入场景时，先用 Editor 的组件目录查询安装版本是否公开 AudioSource 或 AudioListener。原生项目接口不代表脚本已注册。无设备时可明确使用离线混音；不得把离线结果或空设备当作扬声器输出证据。

使用 `arp_audio_preview.exe wav <源文件> --cook <新输出文件>` 生成 48 kHz 立体声 PCM `.arpaudio`。在 Window2D 发布配置的 `audio` 中登记输入路径、格式、资源 UUID、触发对象和字节上限。发布后 Player 校验 cooked 包指纹并向 ResourceManager 加载 clip。[发布入口](../arp-run-debug-publish/SKILL.md)
