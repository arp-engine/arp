---
name: arp-3d
description: Author a static PBR scene, a terrain tile or an animated GLB character, import with ResourceManager, diagnose bindings and render through RenderGraph in a Vulkan project.
---

# 3D 场景与动画角色

Windows 的独立 PBR 项目在发布前用 `& "$game/release/MyGame.exe" --check-model --clip Wave` 检查已绑定的动作，静态模型省略 --clip。使用自己的实际动作名。成功返回 ARP-MODEL-READY skinned 或 static。要验证重新打包后的模型和资源身份，见[原生 SDK](../arp-native-sdk/SKILL.md)的“重发模型与骨骼动画”。

要在同一局游戏里组合角色、静态环境和物理，用 [原生 SDK 的 dock3d 工程](../arp-native-sdk/SKILL.md)。本包可单独验证静态、地形和骨骼资产。

外部角色接地要区分模型空间、物理球心和球底。传入导入后模型空间的脚底锚点与世界单位比例，不用模型包围盒最低点代替接触约定。使用 `--character --offset-rig` 生成对齐练习时，制作回执的 placement 只适用于这份资产。

不确定骨骼 GLB 的片段名时，先在本包执行 `./tools/arp_skinned_sample.exe --input "$Workspace/Wave.glb" --inspect 0`。按导入后的 clips[].name 选择唯一的动作，再传给 --clip。只接受实际资产支持的场景索引；目录查询无法证明材质和 GPU 蒙皮已通过。

从同一回执的 jointNames 选骨骼。默认角色执行 `./tools/arp_pbr_frame.exe --model "$Workspace/Wave.glb" --clip Wave --time 0.5 --joint-point Arm -1 0 0`，modelPoint 的 Y 应约为 2.28904。换成不存在的名字报 ARP-PBR-JOINT-MISSING。独立项目见[原生 SDK](../arp-native-sdk/SKILL.md)“查询骨骼挂点”。

## 带骨骼动画的角色

在安装版的本包目录执行。工作目录需可写，输出 GLB 必须是新文件。

```powershell
python scripts/author_rig.py "$Workspace/Wave.glb" --character
./tools/arp_pbr_frame.exe --model "$Workspace/Wave.glb" --clip Wave
./tools/arp_pbr_frame.exe --model "$Workspace/Wave.glb" --clip Wave --show
```

制作工具先用 Resource 验证 GLB（vertices=1200、joints=5、clips=1）。第二步末行 JSON 为 pass=ScenePbr.Skinned、frames=4、sections=5、textures=5、intensity=0.75。第三步循环播放；追加 --time 0.5 定格举手，改为 0 放下。改用 --clip Absent 应报 ARP-PBR-CLIP，--clip Wave --time 3 应报 ARP-PBR-TIME。

自有模型按[角色绑定与双帧验证](references/glb.md)选择蒙皮、贴图和动作。独立发布选 [arp-native-sdk](../arp-native-sdk/SKILL.md) 的 pbr3d 项目，运行时显式传片段名。这里没有自动选片段、控制器切换、物理或地形。

模型、场景布局或窗口尺寸和样例不同时，用[项目级截帧](references/glb.md#项目级截帧)的 project 模式。它返回各段的真实贴图、绘制事件、投影范围和顶点输出摘要，不要求模型匹配示例的网格段数。

## 带材质的静态场景

在安装版的本包目录执行：

```powershell
python scripts/author_material.py "$Workspace/Swatch.glb" --metallic 0.25 --roughness 0.75
./tools/arp_mesh_inspect.exe --scene "$Workspace/Swatch.glb"
./tools/arp_mesh_inspect.exe --textures "$Workspace/Swatch.glb"
```

第一步从包内 plant.glb 与 atlas.png 制作两个节点的金属粗糙度材质样本，先由 ResourceManager 读回再发布到新文件。第二步可直接换成自己的静态模型。样本两次 JSON 应一致：6 顶点、6 索引、2 区段；materials[0] 的 metallic=0.25、roughness=0.75、baseColorTexture=0，textures[0].sourceImage=0，images=1。改成 0.5 并使用新输出名，确认粗糙度随之改变。数值必须在 [0,1] 内，否则 ARP-PBR-FACTOR；不覆盖同名输出。去掉 --scene 检查该文件应报 ARP-MESH-REJECTED。

第三步才解码图片。工具在 ResourceManager 中按材质引用发布 TextureResource。样本 textures[0] 应保留相同的 resourceId，width=16、height=8、rgbaBytes=512、srgb=true。将原模型的 normalTexture 和 baseColorTexture 同时指定到纹理索引 0 并重新导出，必须拒绝并报 ARP-EDITOR-VIEWPORT-TEXTURE-COLORSPACE-CONFLICT。为法线单独分配线性纹理，再重新检查。

见[输入契约](references/glb.md)和[调用示例](examples/inspect.cpp)。项目内交给 [arp-native-sdk](../arp-native-sdk/SKILL.md) 的 scene3d 模板。这条流程只验证 CPU 端，不表示上传纹理或 GPU 绘制成功。

## 五贴图 PBR 材质预检

骨骼模型用下面的流程，静态模型用下一组命令。使用可写工作目录和新输出名，不需要编译客户端或连接 Editor。

```powershell
python scripts/author_rig.py "$Workspace/Hero.glb" --character
./tools/arp_mesh_inspect.exe --pbr-rig 0 "$Workspace/Hero.glb"
python scripts/author_rig.py "$Workspace/Unpainted.glb" --height 2
./tools/arp_mesh_inspect.exe --pbr-rig 0 "$Workspace/Unpainted.glb"
```

Hero 预期 materialContract=scene_pbr_skinned、sections=5，五个材质均有 slots。Unpainted 是有效的骨骼采样输入，但不含该渲染路径要求的贴图；最后一条应退出 1，报 SCENE-PBR-TEXTURE-COUNT material=0 missing=baseColor,normal,metallicRoughness,occlusion,emissive。0 是指定场景；用自有素材替换路径和索引。按[材质预检回执](references/glb.md#材质预检回执)定位缺项。

```powershell
python scripts/author_material.py "$Workspace/Five.glb" --metallic 0.25 --roughness 0.75 --scene-pbr
./tools/arp_mesh_inspect.exe --pbr "$Workspace/Five.glb"
./tools/arp_mesh_inspect.exe --pbr "$Workspace/Swatch.glb"
```

前两条命令应返回相同的 JSON：materialContract=scene_pbr，images=5，五个纹理的 srgb 依次为 true、false、false、false、true。用新的输出路径和粗糙度 0.5 检查材质参数。最后一条针对上节只有底色贴图的模型，应报 SCENE-PBR-TEXTURE-COUNT。按[五个槽位](references/glb.md)提供缺失的真实资源，或选择符合模型语义的其他管线。预检不执行绘制。

## Vulkan 静态场景

在 Windows 开发包中对上一步的 Five.glb 运行：

```powershell
./tools/arp_pbr_frame.exe --model "$Workspace/Five.glb"
./tools/arp_pbr_frame.exe --model "$Workspace/Five.glb" --show --intensity 3
```

第一条自动退出，末行 JSON 应包含 pass=ScenePbr.Static、frames=4、sections=2、textures=5。第二条持续显示到关闭窗口。用 Swatch.glb 替换 Five.glb 应在打开窗口前报 SCENE-PBR-TEXTURE-COUNT；用 --intensity nan 应报 ARP-PBR-INTENSITY。调整材质时重新制作不同名的 GLB，不直接改解码结果。

项目按[宿主代码](examples/pbr3d.cpp)及[装载代码](examples/scene_materials.h)组织。用 [arp-native-sdk](../arp-native-sdk/SKILL.md) 的 pbr3d 模板生成独立项目，输入为用户已有模型或已发布的 Five.glb。见[窗口帧图与 RenderDoc 验证](references/glb.md)。静态模式不传 --clip。

## 单地块高度场

在本包目录执行，使用「五贴图 PBR 材质预检」生成的 Five.glb 作为单材质来源。此模式不绘制 GLB 中的网格。

```powershell
python scripts/author_terrain.py "$Workspace/Ridge"
$id = "38d2a4fd-41f7-475f-9e23-7f63a96eff3e"
./tools/arp_pbr_frame.exe --model "$Workspace/Five.glb" --terrain "$Workspace/Ridge/terrain.arpkg" --terrain-id $id
```

制作命令输出 samplesPerEdge=33、height 约为 1.35027；末行绘制 JSON 应为 pass=ScenePbr.Terrain、frames=4、vertices=1089、indices=6144、textures=5。追加 --show 持续显示；把 ID 改为 missing 应报 ARP-PBR-TERRAIN-ID。用 --scale 0 和不同输出目录制作平地对照。见[地形制作、导入与回放](references/glb.md)。发布用 [arp-native-sdk](../arp-native-sdk/SKILL.md) 的 pbr3d 加 --terrain，运行时保留 --terrain-id。

## 纯几何与源身份

从本包目录运行 `./tools/arp_mesh_inspect.exe ./examples/plant.glb`。最后一行 JSON 是资源实际读回结果。使用 [GLB 输入契约](references/glb.md) 选择合适的输入；[原生接入示例](examples/inspect.cpp) 展示只使用预加载字节的 ResourceManager 调用。

以 SKILL.md 本身代替模型，必须非零退出并报告 ARP-MESH-REJECTED。不存在的文件报 ARP-MESH-SOURCE。替换为自己的静态 GLB 时传入文件路径，并按导出清单比较顶点和索引数。仅验证 CPU 导入，不代表 PBR、骨骼动画、GPU 绘制或完整 3D 游戏发布。
