# 骨骼 GLB 制作与定时采样

从安装包内本 Skill 目录执行，工作目录必须已存在。需要 Python 3.11+，输出文件须不存在。

```powershell
python scripts/author_rig.py "$Workspace/Rise.glb" --height 4
./tools/arp_skinned_sample.exe --input "$Workspace/Rise.glb" 0 Rise 0
./tools/arp_skinned_sample.exe --input "$Workspace/Rise.glb" 0 Rise 0.5
./tools/arp_skinned_sample.exe --input "$Workspace/Rise.glb" 0 Rise 1
```

脚本构造一个带法线、UV、切线、关节索引、权重和逆绑定矩阵的网格，绑定一个源关节，并用两帧 LINEAR 位移制作 Rise 片段。发布前用 ResourceManager 和播放器验证中点。将高度改为 6 并使用新文件名，半秒时应得到 3。以场景索引、片段名称和秒数作为明确输入；不会自动选第一段动作。

JSON 应有 vertices=3、clips=1，sampleY 依次为 0、2、4。joints 指运行时骨架数量，不等于源文件关节数。sampleY 是第一个顶点首个关节槽的蒙皮矩阵作用于原点后的 Y 分量，不是最终蒙皮顶点坐标。实际角色应用自身关节与动作的基准值。

自有 GLB 使用 animated-glb-source/1，嵌入 BIN 并显式提供骨架、关节与权重、采样时间、目标通道和名称。预算及颜色、切线和误差策略见 [characterLimits](skinned.cpp)。样本上限为源文件 16 MiB、导入 128 MiB、解码 64 MiB；GPU 资源不在此预算内。超限时核对导出内容和项目预算，不自动切到静态模型导入。

将片段名换成 Missing 应非零退出并报 ARP-RIG-SAMPLE；把场景索引换成 1 应报 ARP-RIG-IMPORT，后接导入器诊断；时间 nan 报 ARP-RIG-ARGS。高度非正或非有限报 ARP-RIG-HEIGHT，同名目标报 ARP-RIG-OUTPUT-EXISTS。

## 试换动作

```powershell
python scripts/author_rig.py "$Workspace/Rise6.glb" --height 6
./tools/arp_skinned_sample.exe --input "$Workspace/Rise.glb" --reload "$Workspace/Rise6.glb" 0 Rise 0.5
```

同一 UUID 上切换候选资源，预期 reload=committed、initialY=2、sampleY=3、generation 比 previousGeneration 大 1。将候选改成原件，应为 unchanged。将候选换为缺失文件或缺少 Rise 的模型，预期退出 1、ARP-RIG-RELOAD、rejected，代际不变且 sampleY=2。修复候选后重试。此命令仅在本进程中更新资源，不写回原件。

发布使用 [原生项目模板](../../arp-native-sdk/SKILL.md) 的 skinned 配置，以导出的 GLB 为项目输入。无需复制任何制作脚本。

## 状态切换与一维混合

从安装版 arp-animation 目录运行，$Workspace 指向可写目录。首次命令生成同一骨骼上的 Rise（1 秒，Y 从 0 到 4）和 Lift（2 秒，Y 从 0 到 8）。输出已存在会拒绝覆盖。

```powershell
python scripts/author_rig.py "$Workspace/Motion.glb" --height 4 --lift 8
$tool = "./tools/arp_skinned_sample.exe"
& $tool --input "$Workspace/Motion.glb" --blend Lift 0.5 0 Rise 0.5
& $tool --input "$Workspace/Motion.glb" --blend Lift 0.25 0 Rise 0.5
& $tool --input "$Workspace/Motion.glb" --blend Lift 0.5 0 Rise 1.25
& $tool --input "$Workspace/Motion.glb" --blend Unknown 0.5 0 Rise 0.5
```

制作回执应有 clips=2、blendY=3。后三个数值参数依次是混合驱动值、场景索引和末尾的经过秒数。前两次采样均处于 Motion 的 0.5 相位：Rise 在 0.5 秒为 2，Lift 在 1 秒为 4。权重 0.5 返回 sampleY=3，改为 0.25 返回 2.5。第三次已经回环，phase=0.25、sampleY=1.5。最后一次必须非零退出并报 ARP-RIG-BLEND-CLIP，恢复为 Lift。驱动值 nan 报 ARP-RIG-BLEND-AMOUNT。

把同一 GLB 交给 skinned 项目的 --rig；在独立 release 下运行 `./MyGame.exe --blend Lift 0.5 0 Rise 0.5`。编辑 [skinned.cpp](skinned.cpp) 中的 blendMotion，把 Amount 换成玩法速度、增加中间动作及阈值。控制器与播放器在游戏中应跨帧保留，详见[接口与诊断](../references/blend.md)。
