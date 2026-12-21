# 独立运行脚本场景

从本 Skill 根目录运行以下命令，将安装根目录替换为实际位置。

```powershell
python scripts/run_scripted_example.py "<ARP 安装根目录>"
```

示例构建一个仅含一项 ArpScript 组件的封闭场景包，然后只用独立 Player 加载和步进。成功时输出 `scene: Script tick validated`。示例同时校验源码指纹不一致时的退出结果。

用 `--output "<新目录>"` 保存可移走的独立示例。将该目录复制到其它位置后，从任意工作目录启动其中的 `arp_player.exe --run-headless <绝对 boot.arp.yaml 路径>`。
