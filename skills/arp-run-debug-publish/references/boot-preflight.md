# Player 启动预检

从本 Skill 目录运行 `./tools/arp_player.exe --check-boot <绝对 boot.arp.yaml 路径>`。该命令验证配套示例宿主的启动文件。启动文件位于导出根目录，格式如下。

```yaml
type: arp.player-boot
contractVersion: 1
applicationId: <项目的应用 UUID>
engineContract: arp.scene-asset/2
entryScene: <导出回执的 resourceId>
presentation: HeadlessValidation
execution: Interpreter
scriptModules: []
scenePackage:
  path: <导出包的相对目录>
  manifestSha256: <manifest.arpkg.yaml 文件字节的 SHA-256 小写十六进制摘要>
  maxMetadataBytes: 65536
world:
  fixedStepSeconds: 0.016666666666666666
  maxObjects: 512
  maxComponents: 4096
  maxPackageFiles: 16
  maxPackageFileBytes: 4194304
  maxPackageBytes: 8388608
  maxDecodedBytes: 4194304
```

用同版本的场景导出回执填充入口和相对目录。返回 0 且打印 `PLAYER-BOOT-PREFLIGHT-PASSED` 表示入口类型、身份与指纹检查通过。替换为不同的 SHA-256 摘要后，应得到 `PLAYER-BOOT-PACKAGE-FINGERPRINT`。使用 `--run-headless` 从包内创建 Runtime Scene 并验证一次固定步。场景包的外部依赖须在打包前闭合。

单模块脚本配置使用 `id`、`resourceId`、`schemaVersion`、`source`、`maxSourceBytes`、`maxInstances` 和 `execution`。其中 `execution` 包括 `instructionLimit`、`recursionLimit`、`maxFrameValues`、`maxContainerValues`、`maxCallArguments`、`maxContinuationFrames` 和 `maxMemoryBytes`。使用 `export_scene.py --script-module` 时，JSON 描述符提供这些字段，生成器为实际源文件补写 `sha256`。源路径相对于启动文件。

窗口化项目使用 `presentation: Window2D` 并增加 `window` 段。运行 `--run-window` 后，Player 向 `keyboardTarget` 对应对象投递 `player.key` 事件，负载为 `left`、`right`、`up` 或 `down`。

| 字段 | 含义 |
|---|---|
| `width`、`height`、`pixelsPerUnit` | 逻辑视口的初始尺寸及世界单位对应像素数 |
| `maxSprites`、`stagingMetadataBytes` | 精灵实例上限及 GPU 上传元数据预算 |
| `shader` | 发布目录内的 `scene_2d_sprites.slang` 路径。配套工件随示例发布。 |
| `atlasId`、`atlasMetadata`、`atlasImage`、`atlasBytes` | 显式图集 UUID、图集元数据、PNG 文件与读取预算 |
| `spriteId`、`slice` | 可由脚本使用的精灵 UUID 和图集切片名称 |

[窗口化 2D 示例](../examples/window2d/README.md)会生成完整配置。
