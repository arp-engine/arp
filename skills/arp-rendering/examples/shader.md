# 编译和部署项目 Slang

需要 Windows、Python 3.10+ 与 PyYAML、带 Bin/slangc.exe 和 Bin/spirv-reflect.exe 的 Vulkan SDK（验证版 1.4.350.0）。在已安装的 arp-rendering 下执行，令 $Workspace 指向已有的空工作目录，$env:VULKAN_SDK 指向 SDK 根目录。

```powershell
$src = "$Workspace/scene_2d_sprites.slang"
Copy-Item ./tools/shaders/scene_2d_sprites.slang $src
python scripts/shader.py compile $src "$Workspace/Original" --profile graphics --sdk "$env:VULKAN_SDK"
python scripts/shader.py verify "$Workspace/Original/scene_2d_sprites.artifact-set.yaml"
```

成功时退出 0，标准输出 JSON 中 module 为 Scene2DSprites，entries 包含 vertexMain 和 fragmentMain，targets 包含 spirv、metal、wgsl。编译日志走标准错误。编译独立计算模块时，改用 --profile compute，传入含 computeMain 的 Slang 文件，另选新目录。入口和布局见[管线契约](../references/pipeline.md)。

## 修改与复验

仅在工作副本的 fragmentMain 将 sampled.rgb*sampled.a 改为 sampled.bgr*sampled.a，保留 alpha。然后执行：

```powershell
python scripts/shader.py compile $src "$Workspace/Tinted Shader" --profile graphics --sdk "$env:VULKAN_SDK"
python scripts/shader.py verify "$Workspace/Tinted Shader/scene_2d_sprites.artifact-set.yaml"
```

核对 sourceSha256 已变化，bindings 仍为 SpriteAtlas 和 SpriteSampler。把整个新目录作为[原生项目](../../arp-native-sdk/SKILL.md)的 sprite2d 输入 --shaders。不编译宿主时，可复制本包 tools 到独立工作目录，以新目录整体替换副本中的 shaders，运行副本中的 arp_sprite_frame.exe。按[捕获流程](sprite2d.md)捕获副本或独立宿主，省略 --camera-x，设置 ARP_SPRITE_EXPECT 为 bgr。回放 JSON 应为 draws=1、red=0、green=8192、blue=8192。

## 失败案例

再次向 Original 编译应报 ARP-SHADER-OUTPUT-EXISTS，选择新目录。给工作副本的 .slang 写入不完整的入口并编译到新位置应报 ARP-SHADER-COMPILE，不应产生发布目录。对已生成的 Original 做以下破坏性测试，只操作测试副本：

```powershell
Add-Content "$Workspace/Original/scene_2d_sprites.wgsl" "// changed"
python scripts/shader.py verify "$Workspace/Original/scene_2d_sprites.artifact-set.yaml"
```

必须非零退出并报 ARP-SHADER-HASH wgsl。从正确的源重新生成整套工件，不手工更新哈希。
