# 2D 粒子爆发

**从空项目开始**：用[发布 Skill](../../arp-run-debug-publish/SKILL.md)的点击拾取配方，在项目 `window.json` 的 `burst` 指定 `spriteId`、`onDeactivated` 和发射参数。原配方在第 12 帧应有 6 个粒子，第 40 帧归零。此入口只触发一次。下方多次脚本触发示例要求 Copperlight 的组件工厂与脚本模块。

## Copperlight 的脚本控制

在图集中为粒子定义一张 Sprite，并通过 `resource` 登记 UUID 和图集依赖关系。Copperlight 的 `assets/content.yaml` 把 `spark` 切片登记为 Sprite。示例的 `assets/scripts/flow.arp` 配置发射器，`assets/scripts/combat.arp` 在命中时发射。[创建和发布 Copperlight](../../arp-run-debug-publish/SKILL.md)

```python
self.particles = obj.add_component("ParticleEmitter2DComponent")
require(self.particles.configure(
    sprites["spark"], 0.4, 0.15, v2(1.0, 1.0), color(1.0, 0.8, 0.3, 1.0), 1
))
self.particles.set_sorting(6, 0)
```

上面是 ArpScript。`configure` 按顺序接收 Sprite UUID、寿命秒数、世界尺寸、二维速度散布、RGBA 和随机种子。配置在初始化时完成。实际命中时调用 `require(self.flow.particles.burst(v2(self.x, self.y), 4))`，坐标是命中点的世界坐标。

宿主需要为发射组件分配容量。按一个寿命窗口内可能发生的最大爆发次数乘每次粒子数校验容量。`burst` 的成功返回确认发射器绑定有效，画面和粒子计数用于核对实际产量。先用包内 CPU 示例验证爆发、寿命和超容量条件。[粒子预算验证](burst.md)

把命中粒子从 4 改为 8，按同一随机种子和战斗时段重新发布并捕获。在 RenderDoc 查看命中前后 `spark` 切片的实例数、图集绑定和混合结果。粒子预期经 RenderGraph 的精灵 pass 呈现。测试坏绑定时，把 `sprites["spark"]` 换成不存在的 Sprite UUID，初始化时 `configure` 应返回失败。[捕获命令和分析工具](../../arp-run-debug-publish/SKILL.md)
