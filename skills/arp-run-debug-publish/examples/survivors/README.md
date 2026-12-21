# Copperlight Survivors 2D Demo

这是一个 Windows x64 / Vulkan 的完整 2D 示例，使用随开发包交付的原生宿主和 ArpScript Interpreter。游戏开始后自动攻击，玩家走位、收集经验、选择升级并迎战 Boss。图集、地图、角色动画、HUD 字形、音效和玩法脚本随示例提供。

## 第一课：让每秒基础刷怪数从 3 变成 5

学会把一项需求沿着 **项目资源 → 脚本组件 → 运行结果** 追到底。这里不需要改宿主，不改安装目录，也不直接编辑发布包。

### 创建项目并留一份基线

从安装版 `arp-run-debug-publish` 目录运行，`$ArpRoot` 为安装根，`$Workspace` 是已存在且允许写入的工作区。使用带 `--source-write` 的独立 Editor 会话。已有该工作区的认证会话时跳过启动部分。以下 PowerShell 示例使用空闲的本地端口；等 CLI 的 `state` 成功再继续。

```powershell
$env:ARP_EDITOR_REMOTE_TOKEN = [guid]::NewGuid().ToString('N')
$env:ARP_EDITOR_REMOTE_URL = 'http://127.0.0.1:8765'
$editor = Start-Process "$ArpRoot/bin/arp_editor.exe" -WindowStyle Hidden -PassThru -ArgumentList (
  '--hidden-remote --source-write --installed-data "{0}/share/arp" --project-root "{1}" --remote-port 8765' -f $ArpRoot,$Workspace)
& "$ArpRoot/bin/arp_editor_cli.exe" state
```

项目和两个发布目录都使用新路径。保留同一会话，`publish` 会检查当前项目。若中途关闭项目，重新打开并加载已保存的 `copperlight.arp.yaml`。

```powershell
$project = Join-Path $Workspace 'Copperlight Project'
$base = Join-Path $Workspace 'Wave Three'
$release = Join-Path $Workspace 'Wave Five'
python scripts/survivors_demo.py create-project "$project" --arp-root "$ArpRoot"
python scripts/survivors_demo.py publish "$project" --arp-root "$ArpRoot" --output "$base"
python scripts/survivors_demo.py smoke "$base" --expect-wave 3
```

### 找到规则，修改项目，再发布

1. 在制作项目的 `assets/game.yaml` 将 `spawnPerSecond: 3` 改为 `spawnPerSecond: 5`，保留 `spawnRampSeconds: 45`。
2. 打开 `assets/scripts/waves_hud.arp`。引擎在固定步调用 `WaveDirector.on_fixed_update`。组件用 `last_second` 跳过同一整秒内的重复调用。初值为 -1，所以第 0 秒就会生成第一批。
3. 看 `count`：基础数加上经过的整秒数除以爬坡间隔的整数商。第 0 秒生成 5 个普通敌人，第 45 秒生成 6 个。若需求只改开局，应保留原配置，在循环前仅对 `second == 0` 改写 `count`。
4. 追踪 `self.flow.enemy(...)` 到 `flow.arp` 的 `RunFlow` 和 `combat.arp` 的 `Enemy`。波次和敌人创建属于这个项目；迁移到自己的宿主时，先核对所注册的脚本模块和组件，再接入自己的规则。

```powershell
python scripts/survivors_demo.py publish "$project" --arp-root "$ArpRoot" --output "$release"
python scripts/survivors_demo.py smoke "$release" --expect-wave 5
# 故意验证旧包，预期退出 1
python scripts/survivors_demo.py smoke "$base" --expect-wave 5
& "$release/Play.cmd"
```

成功返回 `arp.copperlight-wave/1`。核对两份回执：`frames=20`，`enemies` 从 3 变成 5，`gameplayConfigSha256` 改变，`gameplayScriptSha256` 不变。此处读的是第一秒内的存活数，不是累计生成量。测试使用临时存档、种子 42、固定步和静音，要求 Interpreter、RenderGraph、三个 SealedBundle 来源、零击杀且无生成拒绝。

旧包应报 `ARP-SURVIVORS-WAVE-MISMATCH expected=5 actual=3`。先核对输出目录、配置和是否重新发布。若报 `ARP-SURVIVORS-WAVE-REPORT`，按提示字段检查不加 `--expect-wave` 的原始 smoke 输出，不要把缺失报告解释为零个敌人。

Enter 开始，方向键或 WASD 移动，Esc 暂停，1/2/3 选择武器升级，R 重开，减号和加号调音量。`run --mute` 可显式关闭音频设备，`smoke` 固定 seed 42，自动开始并在 20 个 Vulkan 帧后退出。普通 `run` 和 `smoke` 使用目录内的 `user-data`。

## 第二课：换掉开局提示音

沿用第一课的五敌人项目和 Editor 会话。先在 `assets/scripts/entrypoints.arp` 找到 `sounds = audio`，再到 `flow.arp` 的 `RunFlow.on_update`：从菜单进入游戏时，组件执行 `self.ui_audio.play_resource(sounds[2], 0.5, 2, false)`。这里传入的是资源 ID，不是 WAV 文件名。

这个示例宿主把开局音固定绑定到 `menu.wav` → `menu.arpaudio` → `20000000-0000-4000-8000-000000004002`。发布工具根据 `release-inputs.json` 的 audio 列表做 Cook，宿主通过 Resource 加载 AudioClipResource。这里只换同一逻辑资产的声音，保留 ID 和脚本；给自己的游戏增加新音效时要另行登记 ID 和事件绑定，不能照搬数组下标。

先用示例自带的升级音替换开局音。下面只在本课新建的制作项目中操作，先备份原音，再独立 Cook 一份对照文件。不要向发布目录复制 WAV。

```powershell
$soundRelease = Join-Path $Workspace 'New Menu Cue'
$expected = Join-Path $Workspace 'expected menu.arpaudio'
$backup = Join-Path $Workspace 'original menu.wav'
if ((Test-Path $backup) -or (Test-Path $expected)) { throw '请使用新的练习目录' }
Copy-Item "$project/assets/menu.wav" $backup -ErrorAction Stop
Copy-Item "$project/assets/upgrade.wav" "$project/assets/menu.wav" -ErrorAction Stop
& ./tools/arp_audio_preview.exe wav "$project/assets/menu.wav" --cook "$expected"
if ($LASTEXITCODE) { throw '音频 Cook 失败' }
python scripts/survivors_demo.py publish "$project" --arp-root "$ArpRoot" --output "$soundRelease"
if ($LASTEXITCODE) { throw '发布失败' }
python scripts/survivors_demo.py smoke "$soundRelease" --expect-wave 5
if ($LASTEXITCODE) { throw '开局验证失败' }
$relative = 'assets/menu.arpaudio'
$hash = (Get-FileHash $expected -Algorithm SHA256).Hash
$index = Get-Content "$soundRelease/bundle/asset-sources.json" -Raw | ConvertFrom-Json
$entries = @($index.files | Where-Object path -EQ $relative)
if ($entries.Count -ne 1 -or $entries[0].sha256 -ne $hash) { throw '清单与 Cook 不符' }
if ((Get-FileHash "$soundRelease/bundle/$relative").Hash -ne $hash) { throw '新包音频不符' }
if ((Get-FileHash "$release/bundle/$relative").Hash -eq $hash) { throw '未替换音频' }
```

成功时新包与对照文件一致，旧包不同，回执仍为 `enemies=5`，玩法脚本和配置摘要均与第一课五敌人版一致。静音回放证明包能加载并进入战斗，不证明设备播放。运行 `& "$soundRelease/Play.cmd"` 后按 Enter 触发开局音。

失败练习：运行 `& ./tools/arp_audio_preview.exe wav "$project/assets/game.yaml"`，预期非零退出并报告 `ARP-AUDIO-PREVIEW-DECODE`。换回可解码的 WAV，不要改扩展名冒充音频。要恢复原音，把备份复制回制作项目的 `assets/menu.wav`，再发布到新目录。

若本课启动了专用 Editor，在保存修改并完成发布后，用 `& "$ArpRoot/bin/arp_editor_cli.exe" editor.exit discard` 退出该专用会话。不要丢弃其他会话的草稿。

## 从游戏里找到物理查询

先看第一课创建的项目，不需要调试引擎或修改宿主。以下命令只列出项目脚本中的接入点：

```powershell
Select-String -Path "$project/assets/scripts/entrypoints.arp" -SimpleMatch 'world = physics_world', 'scene = main_scene'
Select-String -Path "$project/assets/scripts/foundation.arp" -SimpleMatch 'def area(', 'world.overlap_hits('
Select-String -Path "$project/assets/scripts/combat.arp" -SimpleMatch 'world.shape_cast_into(', 'hits.count()', 'hits.hit(', 'scene.find_object('
```

1. 入口：initialize 把宿主提供的 physics_world 和 main_scene 存为 world 和 scene。它们必须属于同一局。
2. 查当前位置：foundation.arp 的 area 用 overlap_hits 返回区域内的命中。这个包装函数和它的类别掩码属于 Copperlight。
3. 查移动过程：combat.arp 中的 Projectile.setup 创建查询形状、过滤条件和 PhysicsQueryBuffer。on_fixed_update 用速度乘以本步时长得到位移，传给 shape_cast_into。每次只遍历当前 count() 条结果。
4. 回到场景：命中记录提供 objectId，scene.find_object 可能返回 nil。是否忽略本局已处理的对象由游戏规则决定。迁移时保留原始对象编号，不要照搬示例中为历史列表做的 int 转换。

要验证这些 API 如何用于自己的游戏，转到[原生 SDK](../../../arp-native-sdk/SKILL.md) 的 mixed2d 脚本物理查询和射线与形状扫掠。在独立项目改查询半径，观察 sweep 从 Near,Far 变为 Far；用 stale 验证删除后同名新对象不会收到旧命中。这里验证的是通用查询行为，第一课的波次回执不能证明命中顺序。

## 继续修改项目

1. 打开项目的 `assets/game.yaml`，将 `playerSpeed` 从 `3.6` 改为 `4.2`。发布到新的目录后运行 smoke，确认 `gameplayConfigSha256` 改变，`frames: 20` 和 `ready: true` 保持成功。
2. 在 `assets/scripts` 中修改武器、波次或升级规则。`assets/script-package.yaml` 声明脚本加载顺序。增删文件时同步更新 `release-inputs.json`。重新发布后对照 `gameplayScriptSha256`。
3. 修改已有图集、地图、动画或音频时，保留 `assets/content.yaml` 中的类型和资源身份。换入不同的逻辑资产时按契约分配新身份并更新引用。运行日志中的 `contentReads` 和 `contentSourceIdentity` 可用于验收。
4. 将整个发布目录搬到新位置，运行 `Play.cmd`。该目录包含游戏和资产，目标系统提供 Vulkan 驱动。在副本移走 `bundle/shaders/scene_2d_sprites.reflection.yaml`，应报 `ARP-ASSET-SOURCES-READ`。修改 `bundle/assets/dungeon.png` 任一字节应报 `ARP-ASSET-SOURCES-FINGERPRINT`。

## 渲染与发布范围

游戏内容、玩法文本和 Sprite Shader 由有预算的资源任务准备。Shader 交付为同一发布版本的 Slang 源、SPIR-V、MSL、WGSL 和反射。Shader 或反射损坏时，游戏在创建图形设备前报错。打开项目时用现有资源清单验证资产依赖，用固定种子捕获绘制结果。

Vulkan 运行输出 `renderPath: RenderGraph`。Sprite pass 声明图集采样、实例缓冲读取和交换链图像输出。重定位验收也覆盖缺失反射时的启动拒绝。

`publish` 通过 `scene.duplicate` 将当前草稿复制为独立发布场景，导出原生 `.arpkg` 闭包，将 WAV 转为 `.arpaudio`，并生成 `bundle/asset-sources.json`。回到制作时请重新加载已保存的 `copperlight.arp.yaml`。清单逐文件登记相对路径、长度和 SHA-256。启动后，游戏宿主把场景恢复到实际的运行根场景，再创建玩法对象。地图、动画、HUD 和粒子的接线来自游戏的内容清单和 ArpScript。运行日志中的 `authoredScene`、`authoredSceneObjects` 和三个 `SealedBundle` 来源可用于复核。

保留 `create` 命令用于旧版可编辑宿主的资源排查。该模式从可编辑目录加载原始素材。正式交付使用 `create-project` 和 `publish`。

## 定位各系统的制作入口

| 修改目标 | 输入或接口 | 验证 |
|---|---|---|
| 资产与地图 | `dungeon.atlas.yaml` 声明 PNG 切片，`dungeon.tileset.yaml` 和 `dungeon.tilemap.yaml` 以资源 ID 绑定图块。 | 更新切片后重新发布，用 RenderDoc 核对图集与实际 UV。 |
| HUD 与菜单 | `assets/scripts/waves_hud.arp` 中的 `Hud`。文字通过 `set_text` 更新。 | 捕获战斗和升级界面，确认对应状态和字形已出现在颜色目标。 |
| 动作 | `content.yaml` 的 `animations` 列出各帧 UUID、持续秒数、事件 ID 和循环设置。`combat.arp` 用 `play_resource` 绑定。 | 分别捕获两个时刻，查看实例缓冲中的帧 UV 是否切换。 |
| 特效 | `flow.arp` 配置 `ParticleEmitter2DComponent` 使用 `spark`，`combat.arp` 在命中时调用 `burst`。 | 捕获命中前后，对照 `spark` 切片的实例数量。 |
| 声音 | `flow.arp` 通过 `AudioResourceSourceComponent.play_resource` 触发已加载声音。 | 去掉 `--mute`，查看 `audioOutput`、`audioRenderedFrames` 和 `audioSubmittedCommands`。 |

Copperlight 的 `glyph_*` 切片属于这个示例的像素美术。为新游戏制作文字 HUD 时，从 TTF/OTF 用 ARP 字体工具生成字形工件，并绑定 `fontToken`。[字体制作与绑定](../../../arp-ui/SKILL.md)

安装包内的 `tools/analyze_survivors_renderdoc.py` 在 qrenderdoc 中回放捕获，检查实例缓冲、图集、混合状态与错误诊断，并在 `.rdc` 同目录输出 `.bmp` 和 `.yaml`。从 Skill 目录执行以下命令，先将 RenderDoc 加到 PATH。

```powershell
$capture = Join-Path $release 'combat'
renderdoccmd capture -w --opt-api-validation "$release/arp_survivors.exe" --asset-bundle "$release/bundle" --autoplay --fixed-step --mute --hidden --frames 160 --capture-frame 140 --capture-path $capture
$env:ARP_RENDERDOC_ANALYZE_CAPTURE = "$capture`_capture.rdc"
$env:ARP_RENDERDOC_TOOLS = Join-Path $PWD 'tools'
qrenderdoc --python "$(Join-Path $PWD 'tools/analyze_survivors_renderdoc.py')"
```

需要测量帧时间或脚本成本时再查[性能专项](../../references/copperlight-performance.md)。
