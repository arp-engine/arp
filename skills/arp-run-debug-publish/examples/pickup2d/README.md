# 从空项目制作并发布点击拾取游戏

在 Windows MinGW/Vulkan 开发包上制作。计分条循环播放两帧动画。鼠标左键点中目标或按空格后，目标消失，HUD 从 SCORE 0 切换到 SCORE 1，顶部新增一个计分精灵，拾取点爆发六个粒子并触发一次音效。素材、场景和脚本都可以替换。

## 制作

把 `$ArpRoot` 设为安装包路径，把 `$Workspace` 设为现有工作区的绝对路径。按 Editor 公开工具参考配置同一会话的 `ARP_EDITOR_REMOTE_URL` 和 `ARP_EDITOR_REMOTE_TOKEN`，并带 `--source-write` 启动 Editor，`--project-root` 指向该工作区。[启动和工具查询](../../../arp-start/SKILL.md)

```powershell
$skill = "$ArpRoot/skills/arp-run-debug-publish"
$sample = "$skill/examples/pickup2d"
$project = Join-Path $Workspace "Pickup"
$release = Join-Path $Workspace "Pickup Release"
$cli = "$ArpRoot/bin/arp_editor_cli.exe"
$manifest = Get-Content "$sample/project.arp.yaml" -Raw
$empty = ($manifest -split '(?m)^scriptModules:', 2)[0] + "scriptModules: []"
& $cli project.create $project $empty empty
& $cli project.close
Copy-Item "$sample/project.arp.yaml","$sample/pickup.arp.yaml","$sample/pickup.arp","$sample/module.json","$sample/window.json" $project
Copy-Item "$skill/examples/window2d/atlas.yaml","$skill/examples/window2d/atlas.png" $project
Copy-Item "$sample/cue.wav" $project
Copy-Item "$sample/hud" "$project/hud" -Recurse
python "$skill/scripts/author_pickup.py" $ArpRoot Pickup
```

此流程先建立空项目，再放入最小场景和脚本模块声明。`author_pickup.py` 通过 `project.open.source` 打开制作目录，经 `scene.load`、`scene.script.prepare`、`scene.script.add` 与 `scene.save` 挂载脚本并得到 `saved-pickup.arp.yaml`。每个异步命令等待对应的任务 ID 进入成功态。通过 `scene.hierarchy.get` 找到 `Game`，选中后用 `scene.inspector.selection.get` 检查字段。

## 替换素材和规则

- 使用自己的 PNG 替换 `atlas.png`。在 `atlas.yaml` 更新图集的真实像素尺寸、切片矩形、pivot 和每单位像素数。播放同一个逻辑资产时保留 UUID。改动身份时同时更新 `window.json` 和脚本组件的 `sprite_id`。
- 使用自己的 WAV 替换 `cue.wav`。发布工具调用 `arp_audio_preview.exe wav <输入> --cook <输出>`，生成 `cue.arpaudio`。如使用 MP3，同时更新 `window.json` 的 `audio.source` 和 `audio.format`。
- 编辑 [pickup.arp](pickup.arp) 改命中半径与计分规则。`target_x` 和 `target_y` 是 Inspector 中的世界坐标。修改坐标后同步更新发布验收的点击序列。当前窗口 640×480，比例 64 像素每单位，世界点 `(2, 1)` 对应逻辑点击 `(448, 176)`。

## 用自己的图集制作动画与拾取粒子

从项目的 [window.json](window.json) 修改下列字段。它们是 Window2D 示范接线，不需要 Copperlight 的脚本变量，也不要求 ArpScript 注册额外模块。

1. 在 `atlas.yaml` 确认两张切片的实际位置、相同的参考点与像素比例。`spriteId` 和 `slice` 登记主 Sprite；`extraSprites` 每项给出唯一的 `resourceId` 和同图集的 `slice`。不要把图集 UUID 当作 Sprite UUID。示例将左、右两片分别登记为末尾 717 和 718 的资源。
2. `animation.object` 填 `on_start` 完成后已经存在且带 SpriteRenderer 的唯一对象名。示例对 `Score bar` 播放末尾 719 的动画。每个 `frames` 条目给出已登记的 `spriteId`、正数秒 `seconds` 和 `eventId`（本例 0，不消费事件）。两帧各 0.15 秒，`loop` 控制循环。宿主通过 ResourceManager 加载 SpriteAnimationResource，再用 SpriteAnimationComponent 播放。
3. `burst.onDeactivated` 是初始活动的拾取对象，不能是 `keyboardTarget`。脚本停用而非销毁对象。宿主在下一次固定更新前，在其世界坐标触发一次 ParticleEmitter2DComponent，发射器挂在持续活动的输入对象上。`spriteId` 决定外观，`count` 是单次粒子数，`lifetimeSeconds`、`size` 分别为正数秒和世界尺寸，`spreadX/Y` 是各轴非负速度散布，`seed` 固定随机序列。
4. `maxSprites` 至少覆盖峰值可见精灵加粒子数，且不小于登记的 Sprite 数和序列帧数。该示例只支持一张图集、一个动画绑定和一次爆发。移除 `animation`、`burst` 和不再引用的 `extraSprites` 可回到单精灵流程。每次更改后重新发布到新目录。

## 字体 HUD 和键盘拾取

包内 `hud` 已包含 Cook 后的字体，不需要手做 atlas。宿主通过 ResourceManager 加载字体图集和 UiBitmapFontResource。BitmapTextResolver 在启动时按实际度量排版，运行帧经 RenderGraph 在场景精灵之后绘制。HUD 字形不占用场景的 maxSprites。

- `window.json` 的 `hud.object` 必须是持久对象，示例用 Pickup。活动时显示 `activeText`，停用时显示 `inactiveText`。这两个字符串不是脚本字段插值。使用左上角为原点的逻辑像素坐标 `x`、`y`，各自最多 95 个可打印 ASCII 字符，文字必须完全在窗口内。
- 更换字体时使用[UI Skill](../../../arp-ui/SKILL.md)的 TTF/OTF 制作配方，将输出目录设为项目内的 `hud.directory`，同步 `fontId`、`atlasId` 和 `fontToken`。发行时三份运行时文件都要通过指纹验证。将随字体发行的许可文本放在该目录下，`notices` 数组填写实际 .txt 文件名。不要将其它字体沿用为 Droid Sans 的许可。
- `collectKey` 选 `Space` 或 `Enter`，移除该字段关闭键盘拾取。InputActionMap 的 collect 按下边沿向 keyboardTarget 发出 `player.collect`。脚本与鼠标点中共用一次性计分逻辑。要单测键盘，将 `smoke` 整段替换成 `{"key":"Enter","frames":12,"expectSceneName":"Pickup score 1"}`，同步把 collectKey 改为 Enter。key 与 clicks 互斥。键盘 smoke 注入的是输入系统按键事件，不是物理键盘自动化。

## 打包和独立运行

```powershell
& $cli project.close
& $cli project.open $project
& $cli scene.load saved-pickup.arp.yaml
# 使用 scene.task.get <taskId> 等待状态 succeeded。
python "$skill/scripts/export_scene.py" $ArpRoot output-scene --script-module "$project/module.json" --window-config "$project/window.json" --release-dir $release
& "$release/arp_player.exe" --run-window "$release/boot.arp.yaml"
```

`output-scene` 和发布目录均应为新路径。发布目录放在项目目录之外。发布器使用 Editor 导出的场景闭包，打包 Player、脚本、图集、cooked 音频和发行版 Sprite Shader 工件。运行时通过 ResourceManager 加载图集、Sprite 和音频，通过 RenderGraph 呈现画面。将完整发布目录移到新位置，使用该处的绝对启动文件路径运行。

| 验收 | 预期结果 |
|---|---|
| `arp_player.exe --smoke-window <boot 的绝对路径>` | 序列依次点击空白、目标和原目标位置。两个计分精灵出现在帧中，报告 `scene=Pickup score 1 audio=played`。音频走离线混音验收。 |
| 验收点击序列改为只点中心 | `PLAYER-WINDOW2D-SMOKE-EXPECTATION`，退出码 1。中心在目标命中范围外。 |
| 修改发布后的图集字节 | `PLAYER-WINDOW2D-MEDIA-FINGERPRINT`。从制作目录重新发布，更新运行文件与清单。 |
| 将第二帧 spriteId 换成动画自身 UUID | `ARP-2D-ANIMATION-FRAME-INVALID`，恢复右侧切片的 UUID。 |
| 动画对象不存在或没有 SpriteRenderer | `PLAYER-WINDOW2D-ANIMATION-BINDING`，检查对象名称和创建时机。 |
| 粒子引用非 Sprite 或 count 大于 maxSprites | 分别为 `PLAYER-WINDOW2D-BURST-BINDING`、`PLAYER-WINDOW2D-BURST-BUDGET`。 |
| 修改 hud.fontToken 或在文本中加入未 Cook 字符 | 分别为 `GUI-BITMAP-TEXT-FONT-MISMATCH`、`GUI-BITMAP-TEXT-GLYPH-MISSING`。 |
| 发布后的字体文件损坏或 HUD 超出窗口 | 分别为 `PLAYER-WINDOW2D-FONT-FINGERPRINT`、`PLAYER-WINDOW2D-HUD-BOUNDS`。 |
| collectKey 非法或 smoke.key 未命中绑定 | 分别为 `PLAYER-WINDOW2D-COLLECT-KEY`、`PLAYER-WINDOW2D-SMOKE-EXPECTATION`。 |
| 制作任务失败 | 使用 `state` 查询 `projectIoTask` 的终态。核对模块 ID、`resourceId`、schema 版本和 Inspector 字段类型。 |

## 固定帧复验

`smoke.frames` 为 1 至 120 的整数，省略时为 1。点击只在首帧注入，按 60 Hz 模拟。原配方预期第 1、12、40 帧的 `sprites/particles` 分别是 8/6、8/6、2/0，动画 Sprite UUID 依次以 717、718、717 结尾。以下命令只生成验收副本，使用 PowerShell 7 和 PATH 中的 RenderDoc；回放工具针对示例的两等分图集与默认参数。

```powershell
$env:ARP_RENDERDOC_TOOLS = "$skill/tools"
foreach ($n in 1,12,40) {
    $boot = Get-Content "$release/boot.arp.yaml" -Raw | ConvertFrom-Json
    $boot.window.smoke.frames = $n
    $boot | ConvertTo-Json -Depth 20 | Set-Content "$release/frame-$n.arp.yaml" -Encoding utf8NoBOM
    $env:ARP_RENDERDOC_CAPTURE_PATH = "$release/frame-$n"
    renderdoccmd capture -w --opt-api-validation "$release/arp_player.exe" --smoke-window "$release/frame-$n.arp.yaml"
    $env:ARP_RENDERDOC_ANALYZE_CAPTURE = "$release/frame-${n}_capture.rdc"
    $env:ARP_PICKUP_FRAME = "$n"
    qrenderdoc --python "$skill/tools/analyze_pickup_renderdoc.py" | Out-Null
    if ($LASTEXITCODE) { throw "RenderDoc replay failed: $n" }
    Get-Content "$env:ARP_RENDERDOC_ANALYZE_CAPTURE.json"
}
Remove-Item Env:ARP_RENDERDOC_CAPTURE_PATH
```

回放报告的左右切片实例数应依次为 2/6、1/7、2/0，第二笔绘制的 7 个字形应解码为 `SCORE 1`，`errors` 为空。截图在对应的 `.rdc.png`，回放失败查看 `.rdc.error.txt`。分析工具针对原始配方的图集布局、计分文字和粒子参数。

## 本流程使用的接口

`player.click.x` 与 `player.click.y` 依次发送给 `window.keyboardTarget` 对应的场景对象。两个事件携带世界坐标 `float`，脚本读取 X 后在 Y 事件完成命中判断。窗口将 Win32 逻辑客户区坐标换算为 framebuffer 像素，再经视口映射剔除黑边。资源绑定使用 `SpriteRendererComponent.set_sprite_resource(id)`。音频配置的 `onDeactivated` 指向一个启动后存在的场景对象，Player 在对象变为 inactive 后播放一次。模块契约参见 [ArpScript 字段](../../../arp-gameplay/SKILL.md)。
