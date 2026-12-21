# PNG 图集导入

## 从单帧图片制作图集

输入为独立的直通 Alpha、8 位 RGBA PNG 和 [frames.json](frames.json)。在本 Skill 目录运行，使用 Python 3、Pillow 和 PyYAML；$Workspace 是已有的可写工作区，输出目录须不存在。随包四张原图来自 Sky Relay，本课重新排版，不需要其他示例工程。

```powershell
$atlas = Join-Path $Workspace "Flight Frames"
python scripts/author_atlas.py examples/sprite-atlas/frames.json "$atlas"
if ($LASTEXITCODE) { throw 'Frame import failed' }
```

应返回 resourceId=59d0abde-766e-442c-bfdd-54b78e6933b9、slices=4、decodedBytes=21120。输出为 atlas.yaml 和 88×60 的 atlas.png。工具将两份文件交给本包的 arp_atlas_import，只有 Resource 接受它们才会发布。游戏不读取制作清单或单帧文件。

**换成自己的图片。** 复制制作清单与原图到独立目录。使用 UTF-8 JSON，不加额外字段。type=arp.sprite-frames、contractVersion=1，resourceId 是图集稳定的小写 UUID，新资产换新 UUID，原图集重新排版保留 UUID。srgb 是显式的布尔值。columns 为每行图片数，从 1 到帧数。

| frames 字段 | 制作约定 |
|---|---|
| file | 清单目录内的相对路径，图片原尺寸入图集，不缩放、不旋转、不裁透明边 |
| name | 非空、唯一，后续按名字绑定。相同画面要播两次，在动作序列重复引用它，不必重复切片 |
| pivot | 两个 0 至 1 的归一化轴心坐标，例如 [0.5,0.5]。脚底或挂点按素材实际位置声明 |
| pixelsPerUnit | 正数，表示每世界单位的素材像素数；和相机每单位的显示像素数分别设置 |

工具按清单顺序从左到右排列，每行以最高图片决定行高，透明补空。filter=nearest。改为三列并换一个空输出路径，结果应为 132×53，beacon 移至 (0,30)。这不改变播放顺序，后者由项目决定。单个输入、输出图集源文件和 RGBA 解码图各自上限为 16 MiB。

**复现和修复。** 把第二帧改成和第一帧同名，必须报 ARP-FRAMES-NAME，恢复名字再试。轴心越界报 ARP-FRAMES-GEOMETRY。RGB、调色板或动画文件应先在制作端显式导出为单帧 RGBA8。遇到 ARP-FRAMES-METADATA 时，核对色彩空间及方向，制作端完成变换再导出，不要靠移除元数据猜测颜色。重复发布报 ARP-ATLAS-OUTPUT，原包保持不变。

**转到项目。** 进入[原生 SDK](../../../arp-native-sdk/SKILL.md)的“从外部图集创建项目”一节，将 --atlas 后两个输入换为 `"$atlas/atlas.yaml" "$atlas/atlas.png"`。保留 ship0、ship1、ship2、ship1 和 beacon 的绑定。两列样本的第二次采样，默认时长对应 [44,0,44,30]，时长减半对应 [0,30,44,30]；粒子应取 [44,30,19,23]，不要沿用原版图集矩形。

## 导入现有图集

从安装包本 Skill 目录执行。输出路径必须不存在，父目录必须已创建。

```powershell
./tools/arp_atlas_import.exe ./examples/sprite-atlas/atlas.yaml ./examples/sprite-atlas/atlas.png "$Workspace/Game Atlas"
if ($LASTEXITCODE) { throw 'Atlas import failed' }
```

安装时随包提供 16×8 PNG 与同名元数据。预期 JSON 中 slices 为 2、decodedBytes 为 512。重复发布到同一位置报 ARP-ATLAS-OUTPUT。用 SKILL.md 代替图像报 ARP-ATLAS-REJECTED，不应产生新目录。

在制作副本中替换 PNG；以 arp.sprite-atlas/1 声明项目唯一 resourceId、实际宽高、filter、alpha、srgb 及各切片的 name、x、y、width、height、pivotX、pivotY、pixelsPerUnit。只需要单精灵时保留一个覆盖整图的切片。不要通过文件名猜测尺寸或轴心。源文件和解码数据各自的上限为 16 MiB。

工具用 SpriteAtlasResource 导入并检查切片，成功后仅发布已经读回的同一份元数据和图像。把发布目录的两个文件作为输入，换新输出目录重跑，JSON 应一致。这是供项目登记使用的图集源对，不是独立 .arpkg 或 GPU 渲染证明。

导入前已有动作清单时，在输出目录之后追加必须存在的切片名，例如 `left right`。大小写必须匹配，传入 `missing` 应报 ARP-ATLAS-SLICE-MISSING，且不发布目录。使用输出的 atlas.yaml 和 atlas.png 生成可运行游戏时，转到[原生 SDK](../../../arp-native-sdk/SKILL.md)的外部图集流程。制作工具和项目都按同一份元数据导入。
