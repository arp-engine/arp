---
name: arp-vfx
description: Author and trigger ARP 2D sprite particle effects, validate burst lifetime and capacity, and inspect effect rendering in RenderDoc.
---

# ARP 特效

发行前可对自己的 Windows sprite2d、mixed2d 或 skyrelay 工程运行 `& "$game/release/MyGame.exe" --check-sprites`。预期 ARP-SPRITE-PACKAGE-READY。此命令只验证资源和绑定；检查发射位置、遮挡和颜色仍需真实运行和截帧。发布命令、错误对照及旧工程迁移见[原生 SDK](../arp-native-sdk/SKILL.md)中的“独立检查粒子和动画”。

先确认粒子类型。这里的 2D 精灵粒子通过 Resource 加载图集和效果，使用明确的 Sprite UUID。更换贴图时先重导入图集，核对切片与绑定，再检查发射和排序。不要在项目中自行上传纹理或把缺失切片替换为白图。底层 ParticleRenderer 的白纹理只服务于明确无贴图的绘制，不能证明 2D 精灵资源已加载，也不是本 Skill 的 3D 特效制作入口。

想把 Copperlight 的命中特效接入自己的 ArpScript 项目，先用[原生 SDK](../arp-native-sdk/SKILL.md) 的 `--profile mixed2d --lesson sprites`。对照 local 与 world 决定粒子是否跟随发射者。missing 故意传入错误资源类型，修复时把特效 UUID 传给 configureEffect，精灵 UUID 留给渲染组件。Copperlight中直接传发射参数的 configure 是另一种用法。

脚本特效已发射却看不见时，选[原生 SDK](../arp-native-sdk/SKILL.md)的“序列帧结束后发射粒子”。mixed2d 的 finish_visual 在 configureEffect 成功后用 set_sorting(层, 次序) 覆盖资源排序。同层、关闭 Y 排序时，次序小的先画。对照 front 和 behind 的 RenderDoc 实例顺序与像素，区分遮挡和没有发射。

项目 C++ 开发从[精灵粒子与容量测试](examples/particles.md)开始。输入是图集、Sprite UUID 和 [spark.yaml](examples/spark.yaml)，输出为运行统计与可选 RenderDoc 捕获。安装包内可独立运行，也能在 sprite2d 项目中修改。导入、空间、生命周期和失败处理见[精灵粒子契约](references/sprite-effect.md)。

先定触发条件、最大并发数、粒子寿命和视觉类型。使用包内工具通过引擎 ParticleSystem 验证单发爆发的产生、退役及容量。[粒子爆发示例](examples/burst.md)

2D 命中、拾取等瞬时效果可用 `ParticleEmitter2DComponent`，按 Sprite UUID 绑定粒子外观，并从玩法事件调用 `burst`。配方包含发射参数、容量、排序层和画面验收。[2D 粒子特效](examples/sprite-burst.md)

GPU 粒子、拖尾、深度淡出和 Flipbook 按目标平台和公开契约逐项验证。
