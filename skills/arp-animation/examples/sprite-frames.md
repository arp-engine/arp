# 2D 精灵序列帧

## 独立项目与事件

从安装版 arp-animation 目录运行，或将 $game 改为自己编译的 sprite2d 项目 release/MyGame.exe。工具包含两枚 8×8 切片，左侧为红绿，右侧为半透明蓝。安装包内 examples/sprite2d.cpp 可查看完整实现。

```powershell
$game = (Resolve-Path ./tools/arp_sprite_frame.exe).Path
& $game --animation loop
& $game --animation once
& $game --animation loop --frame-seconds 0.25
& $game --animation loop --event-budget 1
& $game --animation once --frame-seconds 0
```

无窗口模式固定采样 0、0.125、0.25 秒，前三次命令均呈现三帧。最后一行 JSON 应为：

| 模式 | spriteFrame | frameEvents | lastEventId | loops | completionEvents | completed |
|---|---:|---:|---:|---:|---:|---|
| loop | 0 | 2 | 101 | 1 | 0 | false |
| once | 1 | 1 | 102 | 0 | 1 | true |
| loop，帧时长 0.25 | 1 | 1 | 102 | 0 | 0 | false |

后两条分别以 ARP-2D-ANIMATION-EVENT-CAPACITY、ARP-2D-ANIMATION-FRAME-INVALID 非零退出。恢复 --event-budget 2（模板范围 1 到 32）和 --frame-seconds 0.125。加 --show 改用实际经过时间，不能套用三帧断言。

给第二帧加一次粒子：`& $game --animation loop --particles 1 --burst-event 102` 应得 triggers=1、spawned=1。加 `--frame-seconds 0.03125`，每步跨过四帧，三次采样共触发四次。把 loop 换成 once 并绑定 101 应报 ARP-SPRITE-BURST-EVENT，因为 play 不产生首帧事件；换回 102。参考 sprite2d.cpp 的 Frame 分支和 ParticleScene::applyAnimation。组合预览 --show 通过 GameClock 同步动画与粒子步进。

给同一事件加音效：`& $game --animation loop --particles 1 --burst-event 102 --cue-event 102`。查看 cues=1、firstCueFrame=6000、cuePeak=0.25。把 --cue-event 改成 101，声音推迟到回环，firstCueFrame=12000；改成 0 报 ARP-SPRITE-CUE-EVENT。设备播放需显式加 --device。使用自有 WAV 见[原生 SDK](../../arp-native-sdk/SKILL.md)。

制作自己的动作：用[原生 SDK](../../arp-native-sdk/SKILL.md)的外部图集流程创建项目，编辑项目副本的 sprite_binding.h 指定顺序与事件。图集有自己的 UUID，切片用名字定位，SpriteResource 的 UUID 与图集不同。按[帧和事件契约](../references/sequence.md)在 sprite2d.cpp 的 sequence 中调整秒数。需要声音或特效时，在 Frame 分支按 eventId 派发，保持事件消费和渲染分离。重建项目并重新安装。不要把下面示例宿主的专用 YAML 当作模板输入。

## RenderDoc 验证

令 $Workspace 指向新的绝对路径空目录。在原始图集与默认相机下，固定捕获第二帧。两次采样时刻均为 0.125 秒，改变片段帧时长使其落在不同切片。

```powershell
$rd = "C:/Program Files/RenderDoc"
$env:ARP_SPRITE_ANALYZER = (Resolve-Path ./scripts).Path
foreach ($slice in "left","right") {
    $seconds = if ($slice -eq "left") { "0.25" } else { "0.125" }
    $prefix = "$Workspace/sprite-$slice"
    & "$rd/renderdoccmd.exe" capture -w $game --animation loop --frame-seconds $seconds --capture $prefix
    $env:ARP_SPRITE_CAPTURE = "${prefix}_capture.rdc"
    $env:ARP_SPRITE_EXPECT = "sequence-$slice"
    & "$rd/qrenderdoc.exe" --python "$env:ARP_SPRITE_ANALYZER/analyze_sprite.py"
    if ($LASTEXITCODE) { throw (Get-Content "$env:ARP_SPRITE_CAPTURE.error.txt") }
    Get-Content "${prefix}_capture.json"
}
```

两次包围盒都应为 [256,116,383,243]。左帧红绿各 8192 像素，右帧 16384 个蓝色像素，按直通 Alpha 混合校验。

## Window2D 配方

**从空项目开始**：用[发布 Skill](../../arp-run-debug-publish/SKILL.md)的点击拾取配方，在项目 `window.json` 的 `extraSprites` 登记新切片，`animation.object` 指向已有精灵对象，`animation.frames` 指定顺序和秒数。用 `smoke.frames` 分别检查第 1、12 帧的 Sprite UUID。Window2D 不直接读取下方 Copperlight 清单。

## Copperlight 的脚本控制

用 `SpriteAnimationResource` 组合 Ready 的 `SpriteResource`。图集、帧和动画各自有稳定 UUID。Copperlight 的 `assets/dungeon.atlas.yaml` 声明图集切片，`assets/content.yaml` 登记 Sprite UUID 和动画。以下是该示例中主角两帧的实际声明。[创建和发布 Copperlight](../../arp-run-debug-publish/SKILL.md)

```yaml
animations:
  - name: hero
    resourceId: 20000000-0000-4000-8000-000000002000
    loop: true
    frames:
      - spriteId: 20000000-0000-4000-8000-000000000086
        seconds: 0.16
        eventId: 1
      - spriteId: 20000000-0000-4000-8000-000000000134
        seconds: 0.16
        eventId: 1
```

1. 为每张帧图声明图集像素矩形、pivot 和每单位像素数。角色帧共用脚底等参考点，避免切帧时跳动。把切片登记为独立 Sprite 资源，经 `resource` 加载后再建立帧引用。
2. 用 `frames` 的顺序定义播放顺序，`seconds` 填正数秒数。循环动作设 `loop: true`，死亡等一次性动作用 `loop: false`。需要帧事件时显式填写 `eventId` 并为组件配置足够的 `eventBudget`。
3. 对同一对象先添 `SpriteRendererComponent`，再添 `SpriteAnimationComponent`。在支持该资源绑定的 Editor 项目中设置 `animationResourceId`、`speed`、`paused` 和 `eventBudget`。Copperlight 的 `assets/scripts/combat.arp` 在初始化时执行 `require(self.animation.play_resource(animations["hero"]))`。用 `set_speed` 或 `set_paused` 控制播放，用 `completed()` 查询一次性动作是否结束。

修改 `hero` 的某帧为已有的另一枚 Sprite UUID，再发布到新目录。以固定种子运行，分别捕获两个动画时刻，在 RenderDoc 对照主角绑定的图集和实例 UV。测试失败路径时，把帧 UUID 改为不存在的资源，启动加载应报 `ARP-2D-ANIMATION-FRAME-INVALID`。修复后恢复正确 UUID 并重新发布。[捕获命令和分析工具](../../arp-run-debug-publish/SKILL.md)

这里的 YAML 采用 Copperlight 的资源清单格式。其他游戏可把同样的帧绑定交给自身宿主的资源加载入口。
