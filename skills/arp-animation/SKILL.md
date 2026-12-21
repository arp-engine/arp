---
name: arp-animation
description: Author ARP sprite sequences, frame events and skinned GLB clips, import through ResourceManager, drive a 1D blend tree with an Animator Controller, and verify playback and skeletal poses.
---

# ARP 动作与动画

替换蒙皮角色时，arp_skinned_sample 的 --inspect 输出按 jointNames 顺序列出 bindings。parent 是导入后父节点索引（根为 -1），localTRS 是局部平移 XYZ、四元数 XYZW、缩放 XYZ，inverseBind 是导入后逆绑定矩阵的 16 个值。用于同一版本的绑定对照，不是 Shader 上传布局。见[原生 SDK](../arp-native-sdk/SKILL.md)的角色重导入与挂点检查。

换图集或动作节奏后，使用[原生 SDK](../arp-native-sdk/SKILL.md)的“逐帧时长与音画联动”。在 sprite2d 的隐藏窗口回放追加 --trace-events，逐步核对 Frame ID、音效、爆发和实际粒子。用 --capture-step 选择同一步截帧，避免拿前一帧判断特效是否出现。

挂点取样使用 SkinnedMeshPlayer::modelPose。到[原生 SDK](../arp-native-sdk/SKILL.md)的“查询骨骼挂点”练习，按导入后的关节名和局部偏移采样；不要把 GPU 蒙皮矩阵用于挂点。

在独立项目里等待片段播完，选[原生 SDK](../arp-native-sdk/SKILL.md)的“序列帧结束后发射粒子”。mixed2d 的 finish_visual 在固定更新后查询 SpriteAnimationComponent.completed()。进入末帧不等于播完；循环不会自然完成。宿主只处理一次完成状态，脚本重新播放并暂停在首帧。需要中途触发时使用帧事件。

让脚本挂载 SpriteRendererComponent 和 SpriteAnimationComponent 时，做[原生 SDK](../arp-native-sdk/SKILL.md) 的 `--profile mixed2d --lesson sprites`。先对照 local 和 paused：动作通过 play_resource 绑定，Scene::fixedUpdate 推进；set_paused 只暂停该动画。再对照 front 和 loop，判断何时能用 completed() 触发一次特效。

有些帧要长时间停留、有些帧需快速过渡时，做[原生 SDK](../arp-native-sdk/SKILL.md) 的“逐帧时长与音画联动”。每个 --timed-frame 声明切片、进入事件和停留秒数。要延后进入第二帧的提示音，延长第一帧。

地面或装饰格循环播放时，使用[原生 SDK](../arp-native-sdk/SKILL.md)的“从 Copperlight 提取动画地图”。瓦片 visualId 引用循环 SpriteAnimationResource，TileMapRuntime::extract 按绝对秒数选帧。不为每个格子创建角色组件，不从地图采样推断帧事件。

项目 C++ 的 2D 动作先跑[独立序列帧与事件](examples/sprite-frames.md)。用图集和切片 UUID 制作片段，检查循环、完成事件和实际绘制。单包自带 Windows Vulkan 工具、图集和回放脚本。接口与诊断见[序列帧契约](references/sequence.md)。

将动作拆为驱动状态、片段、时间和关键帧。使用安装工具按指定时间采样单关节 X 轴位移，确认关键帧和插值是否符合预期。[动作采样示例](examples/clip.md)

2D 逐帧动画由 `SpriteAnimationResource` 引用各帧 Sprite UUID。把 `SpriteAnimationComponent` 与 `SpriteRendererComponent` 挂在同一对象，并通过 `play_resource` 播放。配方包含图集切片、帧时长、事件、循环和重新发布后的验收。[2D 序列帧](examples/sprite-frames.md)

3D 角色或带骨骼的道具使用 [GLB 蒙皮与动作制作](examples/rig.md)。导入和定时采样的 [C++ 示例](examples/skinned.cpp) 复用 AnimatedMeshSourceResource 与 SkinnedMeshPlayer。播放指定单片段不需要 Controller。

需要五贴图角色时，在本包执行 `python scripts/author_rig.py "$Workspace/Wave.glb" --character`，检查 vertices=1200、joints=5、clips=1。片段名 Wave，时长 2 秒。GPU 蒙皮和双帧验证见 [arp-3d](../arp-3d/SKILL.md)，发布用 [arp-native-sdk](../arp-native-sdk/SKILL.md) 的 pbr3d 项目。

已有带骨骼的 GLB 但不知道动画名时，先查 Resource 导入结果。以下 0 是明确选择的场景索引，不能猜测其他场景或用首个片段兜底。

```powershell
python scripts/author_rig.py "$Workspace/Reach.glb" --character --motion Reach
./tools/arp_skinned_sample.exe --input "$Workspace/Reach.glb" --inspect 0
./tools/arp_skinned_sample.exe --input "$Workspace/Reach.glb" 0 Reach 0.5
```

目录 `arp.rig/1` 返回 vertices、joints、sections、materials 和 clips 数组。此例唯一片段 Reach，seconds=2、channels=1。采样时改用 Wave 应报 ARP-RIG-SAMPLE。采样输出 clips 是数量，不是目录；sampleY 测首顶点关联关节，不能证明手臂在动。目录查询若报 ARP-RIG-ARGS，检查非负场景索引；ARP-RIG-IMPORT 则按后续诊断检查导入契约。名称要精确、唯一，时长需满足目标播放器要求。

同一骨骼上的两种动作按速度等参数混合时，按[状态切换与一维混合](examples/rig.md#状态切换与一维混合)制作双片段，检查 Controller 状态、循环相位及蒙皮矩阵。见[状态与绑定契约](references/blend.md)。此流程只验 CPU 姿势，不含跨状态渐变、重定向、GPU 绘制或跨场景所有权。
