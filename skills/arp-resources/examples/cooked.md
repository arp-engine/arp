# 从 PNG 到独立发行

在安装版本 Skill 目录运行。使用已存在的工作区，给每个逻辑资源固定 UUID，选择独立的输出目录。示例以 BaseColor 贴图导入 PNG；不需要精灵切片或手工图集。

```powershell
$id = [guid]::NewGuid().ToString()
./tools/arp_texture_cook.exe ./examples/atlas.png "$Workspace/Loose Texture" $id srgb alpha
./tools/arp_resource_cook.exe --pack "$Workspace/Loose Texture" "$Workspace/Packed Texture"
./tools/arp_cooked_texture.exe --input "$Workspace/Packed Texture" $id
```

1. [制作入口](texture_cook.cpp) 创建 TextureResource，通过 ResourceCookService 和 PNG 编解码器导入。按素材语义选择 srgb 或 linear、alpha 或 opaque，后者是材质使用方式，不是文件是否有透明通道。不可根据后缀或文件名猜测语义。相同输入重复 Cook 应有相同文件和内容；只对同一个任务的专属 Loose 输出做增量更新。
2. --pack 的目标必须不存在。封包后只部署 catalog.arpbin 和 payload.arpbin。修改源图后重新 Cook，发布到新目录。对同一 UUID 改用 linear、opaque 并发到另一个目录，读回 srgb=false、alpha=false，version 应改变。
3. 示例输出 JSON：width=16、height=8、rgbaBytes=512、srgb=true、alpha=true、released=true 和内容版本。改用不存在的 UUID 应报 ARP-TEXTURE-NOT-FOUND；没有合法 UUID 报 ARP-TEXTURE-UUID；错误颜色空间报 ARP-TEXTURE-METADATA。损坏 payload 副本后应报 ARP-TEXTURE-LOAD 并非零退出。恢复时重新部署整套同版本文件。

## 查询发行目录

新资源首次制作生成 UUID 后，保存在自己的项目清单中。重新 Cook 同一逻辑资源要读回已有 UUID。已收到其他人制作的包时，用以下命令检查，不重新生成身份。

```powershell
$Delivery = "$Workspace/Packed Texture"
$catalog = ./tools/arp_cooked_texture.exe --input "$Delivery" --catalog | ConvertFrom-Json
if ($LASTEXITCODE -ne 0 -or $catalog.type -cne "arp.cooked-catalog/1") { throw "Check catalog.arpbin" }
$catalog.entries | Format-Table resourceId,resourceType,contentVersion,schema,payloadBytes
```

每条 entries 记录对应一个资源，dependencies 逐项给出 resourceId、expectedType 和 usage。工具通过 CookedResourceLoader::plan 和预制资源编解码器读取目录，无法解析时会报 ARP-TEXTURE-CATALOG。该查询不执行 acquireAsync，不验证全部载荷可读。目录可能包含 MaterialResource，不能直接把它交给贴图入口。

对本页单贴图包应找到且只找到一条 TextureResource。用查询到的 resourceId 代替首段加载命令的 $id，比较返回的 version 和 contentVersion，并检查 released=true。多贴图包必须根据项目清单明确选择 UUID，不能把目录排序当作地图顺序。将已验包交给[原生 SDK](../../arp-native-sdk/SKILL.md)的异步贴图项目，独立发布后用 --catalog 再核对一次。

## 材质与底色贴图

本练习演示同一张 PNG 的两种显式导入方式，以及材质如何选定其中一个资源。这里只验证 Resource 的 CPU 依赖，不建立 Shader 或绘制 PBR 画面。在本 Skill 目录执行：

```powershell
$paint = [guid]::NewGuid().ToString()
$linear = [guid]::NewGuid().ToString()
$color = [guid]::NewGuid().ToString()
$loose = Join-Path $Workspace "Palette loose"
$pack = Join-Path $Workspace "Palette"
$png = "./examples/atlas.png"
./tools/arp_texture_cook.exe $png "$loose" $linear linear opaque $png $color srgb alpha --material $paint $color
if ($LASTEXITCODE) { throw "Cook failed" }
./tools/arp_resource_cook.exe --pack "$loose" "$pack"
if ($LASTEXITCODE) { throw "Pack failed" }
./tools/arp_cooked_texture.exe --input "$pack" --catalog
./tools/arp_cooked_texture.exe --input "$pack" --material $paint
```

1. 预期三个资源。材质的 dependencies 应有 usage=texture/baseColor、expectedType=TextureResource、resourceId 等于 $color。最后一条命令应返回该 baseColorTextureId、srgb=true、rgbaBytes=512、retained=true、released=true。
2. 保持同一组 UUID 和输入顺序，重跑 Cook 时仅把最后一个参数从 $color 改为 $linear。发布到新的 Palette B 目录，再用同一 $paint 查询。应改为 srgb=false，材质 contentVersion 变化，两张贴图的版本均不变。把正确版本的封包交给[原生 SDK](../../arp-native-sdk/SKILL.md)的 cooked 项目。
3. 在新 Loose 目录中，将最后一个参数改为不存在的 UUID，应拒绝 Cook 并报 COOKED-MISSING-DEPENDENCY；改成 $paint 本身则报 ARP-MATERIAL-IDENTITY。检查输入中是否真正包含了底色贴图，不能按文件名补一个占位资源。查询时把 $paint 改成 $color，应报 ARP-MATERIAL-NOT-FOUND。

## 已有原生包

```powershell
./tools/arp_resource_cook.exe --package ./examples/minimal-package "$Workspace/Material Cook"
./tools/arp_resource_cook.exe --pack "$Workspace/Material Cook" "$Workspace/Material Delivery"
```

成功时返回 cooked resources published。可将 --package 换成多个包的清单模式：`./tools/arp_resource_cook.exe manifest.yaml source-root output-directory`，清单为 type: ArpResourceCook、contractVersion: resource.cook/v1、packages 为相对于 source-root 的包目录序列。只接收已注册编解码器的类型与完整依赖，不允许静默跳过缺失资源。上面的纹理检查器只接受 TextureResource，不能用它验收材质或任意其他类型。

## 三块贴图的 CPU Streaming

本例复用同一 PNG 制作三个独立的逻辑资源。换成实际分块素材时按从左到右的顺序分别指定路径、稳定 UUID 和导入语义。不要用目录顺序推断位置。

```powershell
$a = "b142bd69-8598-4cc5-921d-29745064eb4e"
$b = "b142bd69-8598-4cc5-921d-29745064eb4f"
$c = "3c1346f6-4836-45b6-b9a1-823295449887"
$png = "./examples/atlas.png"
./tools/arp_texture_cook.exe $png "$Workspace/Grid Loose" $a srgb alpha $png $b srgb alpha $png $c srgb alpha
./tools/arp_resource_cook.exe --pack "$Workspace/Grid Loose" "$Workspace/Grid Pack"
./tools/arp_cooked_texture.exe --input "$Workspace/Grid Pack" --stream 2 $a $b $c
```

视口从 AB 到 BC，再回到 AB 并离开。预期 loads=4、keeps=2、unloads=4、peak=2、released=true。把 2 改成 1，预期 ARP-STREAM-PLAN；该视口同时需要两块。预算为 0 报 ARP-STREAM-BUDGET，重复绑定同一 UUID 报 ARP-STREAM-DUPLICATE。共享纹理的地图应按 UUID 汇总引用，不能照搬一块一租约的约束。

## 运行时

[C++ 示例](cooked.cpp) 先规划目录和元数据，registerPlan 后资源仅为 Declared，不得把注册成功当作可读。按 catalog.find 的完整身份调用 acquireAsync，在资源域所属线程 dispatch。收到回调后同时验证 result、lease.ready() 和具体类型。示例的限时 dispatchFor 循环只适用于命令行冷启动；实际游戏在帧内按预算 dispatch，异步完成前不访问数据，完成回调捕获的对象必须保活。

最后一份 lease 释放后在所属线程 collect，无其他引用时回到 Declared。close 完成应判断 status == Closed；Busy 表示还有任务需排空，不能销毁任务依赖或把状态误当成功。GPU 上传、可见性、退役必须按 RenderGraph/RHI 的独立契约处理。
