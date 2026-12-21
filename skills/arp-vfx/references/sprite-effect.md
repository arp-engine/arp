# 2D 精灵粒子契约

项目链接 ARP::Game。2d/sprite_resources.h 负责资源，2d/particle_emitter_component.h 负责发射与模拟，2d/scene_sprite_extractor.h 提取精灵。可在本包安装后的 examples/sprite2d.cpp 查找 ParticleScene。以下为项目 C++ 接口，不代表脚本绑定。

## arp.sprite-particle-effect/1

[完整输入](../examples/spark.yaml)。单文档 YAML，所有键必填，未知键拒绝。此格式对应 2D 图集切片的直通 Alpha 粒子，不能代替三维材质粒子 particle.effect/v1。

| 字段 | 约束 |
|---|---|
| type、contractVersion | arp.sprite-particle-effect、整数 1 |
| resourceId、spriteId | 特效 UUID 和已就绪的 SpriteResource UUID，均须与加载请求匹配 |
| lifetimeSeconds、size | 有限正数，单位为秒、精灵尺寸倍率；生命周期结束时尺寸与不透明度衰减到 0 |
| velocitySpread | 两个非负有限数，以粒子坐标空间的单位/秒表示 X、Y 速度对称范围 |
| color | 四个有限数 RGBA，A 在 [0,1]。与原图集颜色相乘 |
| seed、layer、order | 无符号 32 位随机种子、有符号 32 位排序层和层内顺序 |

## 宿主流程

1. 资源所有者线程按图集、切片、特效顺序加载。使用 `resources.load<scene2d::SpriteParticleEffectResource>({}, effectId, spriteId, path, maxBytes)`，path 为 UTF-8 路径，末项是源文件字节预算，模板为 4096。检查 success 与 diagnostics。切片依赖角色是 particle-sprite。
2. 游戏线程在对象上 addComponent<scene2d::ParticleEmitter2DComponent>(resources, capacity)。传入的管理器需比场景长寿。调用 configureEffect(effectId, space) 并检查返回值。它读取配置快照并重建模拟；替换资源后须显式重配，不能逐帧调用。先销毁消费者再卸载依赖。

ArpScript 使用 [原生 SDK](../../arp-native-sdk/SKILL.md) 的 mixed2d 脚本精灵与粒子。导入 arp_scene2d.ParticleSpace2D，调用 emitter.configureEffect(effectId, ParticleSpace2D.OwnerLocal) 或 World。这里传的是特效 UUID，不是精灵 UUID。失败时停止发射。宿主须提供组件工厂、已加载资源及场景固定步。
3. ParticleSpace2D::OwnerLocal 把 burst 坐标作为对象局部坐标，提取时组合含父级的世界变换，已有粒子随之移动。World 直接使用世界坐标，适合留下痕迹。默认脚本 configure 路径使用世界坐标。set_sorting(layer, order) 可覆盖本实例排序。项目级空间选择不作为 Editor 序列化字段。
4. 调用 burst(position, count)，坐标必须有限、数量为正，检查返回值。每个实例每次固定更新前只提交一个位置的爆发；不同位置请分开实例。成功只表示请求进入模拟。scene.fixedUpdate 后读取 telemetry() 的 spawnedThisFrame、aliveParticles、retiredThisFrame、droppedSpawns、budgetDenials。每步重置，跨步统计由项目累计。
5. 遍历预算包含场景根。用 SceneSpriteExtractor 取得精灵与粒子，通过 SpriteDrawPlan 和 SpriteDrawPacket 交给 Scene2DRenderPipeline::renderGraphFrame，沿用图提交完成凭据呈现。单个发射器提取上限 UINT16_MAX；提取容量、计划容量、包和 GPU 实例上限都要覆盖非粒子精灵与并发粒子之和。模拟容量不足显式计数，提取容量不足则拒绝整批。

## 诊断

- ARP-2D-EFFECT-BINDING：检查 UUID、文件预算和 Sprite 的 Ready 状态。
- ARP-2D-EFFECT-CONTRACT：检查格式版本及两个 UUID 的一致性。ARP-2D-EFFECT-YAML：检查字段类型、缺失或多余字段。
- ARP-2D-EFFECT-PROPERTIES：检查正寿命、正尺寸、速度和 Alpha 范围。
- ARP-2D-SNAPSHOT-INVALID：增加包括根节点在内的场景预算。ARP-2D-PARTICLE-EXTRACT-CAPACITY：按粒子峰值与已有实例重新计算提取容量。

当前实例数压力验证不等于帧时间达标，也不验证 GPU 模拟、加法混合、深度淡出或其他后端。
