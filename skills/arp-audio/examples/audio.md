# 循环音乐与事件音效

**分组静音。** 在安装版 arp-audio 中运行以下命令。示例的事件 1 是受位置影响的 Sfx，事件 2 是非空间化的 Ui；使用相同的 cue.arpaudio。

```powershell
./tools/arp_audio_mix.exe --event 1 --sfx-volume 0
./tools/arp_audio_mix.exe --event 2 --sfx-volume 0
./tools/arp_audio_mix.exe --event 2 --ui-volume 0
./tools/arp_audio_mix.exe --event 2 --master-volume 0
```

第一、三条音效左右峰值为 0，第二条两声道均为 0.03125，前三条的 musicPeak 均不变。第四条三个峰值都为 0。四个参数 --master-volume、--music-volume、--sfx-volume、--ui-volume 均接受 0 到 1 的有限数；--ui-volume 1.01 应报 ARP-SOUND-VOLUME。修改音效或音乐后要按实际 PCM 重新计算峰值。

在 audio.cpp 中先看 setBusVolume，再看 registerCue 与 present 的路由。离线验证先测音乐再把音乐总线调到 0 来隔离音效，最终通过 stop 和 completionObserved 验证停止，active 为 0。设备回调模式不使用这套离线峰值读数。

在 Windows 安装版 arp-audio 目录运行。默认只做离线验证。程序从自身的 assets 子目录加载两个 .arpaudio，不依赖当前工作目录、Editor、Player 或引擎仓库。

```powershell
$game = (Resolve-Path ./tools/arp_audio_mix.exe).Path
& $game
& $game --music-volume 0
& $game --x -2
& $game --x 3
& $game --event 2
& $game --event 99
```

每次运行读取最后一行 JSON。音乐按两个循环边界逐帧校验双声道，之后只静音 Music 组，测量事件的声道峰值。默认 loopStart=24000、loopEnd=120000、device=false，结束时 active=0。

| 输入 | musicPeak | left | right |
|---|---:|---:|---:|
| 默认事件 1，X=2 | 0.0625 | 0 | 0.03125 |
| --music-volume 0 | 0 | 0 | 0.03125 |
| --x -2 | 0.0625 | 0.03125 | 0 |
| --x 3 | 0.0625 | 0 | 0 |
| --event 2 | 0.0625 | 0.03125 | 0.03125 |

99 未注册，必须非零退出并报 ARP-SOUND-EVENT。恢复为 1 或 2。--x nan 报 ARP-SOUND-POSITION；--music-volume 2 报 ARP-SOUND-VOLUME，模板允许 [0,1]。

## 制作与替换

令 $Workspace 指向新建的空目录。原始短曲有两个八分音符的前奏，之后循环一个小节。脚本输出的是源 WAV 与 48 kHz 坐标，音频包只用 ARP 导入工具创建。

```powershell
python scripts/author_music.py "$Workspace/Music.wav"
./tools/arp_audio_preview.exe wav "$Workspace/Music.wav" --cook "$Workspace/music.arpaudio" --loop 24000 120000
./tools/arp_audio_preview.exe wav ./examples/pulse.wav --cook "$Workspace/cue.arpaudio"
./tools/arp_audio_preview.exe wav "$Workspace/Music.wav" --cook "$Workspace/bad.arpaudio" --loop 120000 24000
```

最后一条应报 ARP-AUDIO-COOK-LOOP 且不生成输出。循环点以解码后的采样帧计，起点包含、终点排除。换成自己的 WAV 或 MP3 时显式指定格式，按素材真实标记填写循环范围，不能照搬本例数字。已有输出会拒绝覆盖。

用原生 SDK 的 audio 模板创建项目，替换项目目录中两个同名包后重新安装。在 release 运行 MyGame.exe，命令参数与本页一致。把一次性提示音当音乐会报 ARP-SOUND-MUSIC-LOOP；反过来报 ARP-SOUND-CUE-LOOP。调整 [audio.cpp](audio.cpp) 的触发器、增益和距离时，同步更新预期峰值。

## 设备单独验收

在有实际音频端点的机器上运行 `& $game --device`，会播放声音。需返回 device=true、renderedFrames 大于 loopEnd、dropped=0、active=0。模板按音乐首次循环结束与提示音结束两者中的较长时间向上取整，再留 8 秒给设备启动。ARP-SOUND-DEVICE 表示设备启动失败，不能以离线模式代替。ARP-SOUND-DEVICE-TIMEOUT、ARP-SOUND-STOP-TIMEOUT 分别检查设备回调与停止确认。

自建工程可转到[原生 SDK](../../arp-native-sdk/SKILL.md)的“用自己的 WAV”，通过 --music-wav、--music-loop 和 --cue-wav 将同一素材接入独立混音项目及 Sky Relay。
