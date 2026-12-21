# 验证音效

从本 Skill 目录执行。

```powershell
& ./tools/arp_audio_preview.exe wav ./examples/pulse.wav
```

[pulse.wav](pulse.wav) 是 480 帧的原创 PCM 脉冲样例。输出应含 `sampleRate=48000`、`frames=480`、`peak=0.25`。工具在内存里按块离线混音，并等待一次播放完成。输入上限 16 MiB，PCM 上限 64 MiB，解码工作区上限 16 MiB。

替换为自己的文件时显式传 `wav` 或 `mp3`。给该 WAV 传 `mp3` 会产生 `ARP-AUDIO-PREVIEW-DECODE` 并返回非零。`ARP-AUDIO-PREVIEW-SOURCE` 表示文件无法读取或超出输入上限。
