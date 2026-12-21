# 采样位移片段

从本 Skill 目录执行。

```powershell
& ./tools/arp_animation_preview.exe ./examples/translation.yaml
```

[translation.yaml](translation.yaml) 使用 `arp.clip-preview/1`，声明时长、采样秒数和严格递增的位移关键帧。工具调用引擎 `PreparedClipSampler`，以 glTF 线性插值规则求关节 `0` 的 X 位移。样例在 `0.25` 秒输出 `translationX=1`。

将第二个关键帧的 `seconds` 改为 `0.0`，重复键时应收到 `ARP-ANIMATION-PREVIEW` 和非零退出。该输入文件用于采样，正式动画资源由版本匹配的资产制作流程生成。
