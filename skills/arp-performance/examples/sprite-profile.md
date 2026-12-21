# 静态网格压力对照

## 原生热点

在此 Skill 目录内，设 `$Workspace` 为可写工作目录。匹配的 MinGW nm.exe 不在 PATH 时，在 --output 前指定 `--nm "$toolchain/bin/nm.exe"`。

```powershell
python scripts/profile_native_windows.py --output "$Workspace/hotspots" -- tools/arp_sprite_frame.exe --instances 1024 --profile 120
$report = Get-Content -Raw "$Workspace/hotspots/profile.json" | ConvertFrom-Json
$report.hotspots | Select-Object -First 10
```

应退出 0，type=arp.native-hotspots/1、total_samples 大于零、exit_code=0，stdout.txt 最后一行中的 samples=120。重复同一命令会报 ARP-PERF-OUTPUT，保留原报告。换成空闲的新路径重试。分析自己的游戏时，将 -- 后的命令替换为可自动退出的项目宿主和实际参数。需要更长时间时在 -- 前增加 --timeout 秒数；超时会结束此工具启动的子进程。正式帧预算须在没有采样器的条件下另测。

## 静态精灵

在安装包的 arp-performance 目录内执行。默认工具和 sprite2d 项目共用同一份 examples/sprite2d.cpp，Resource 加载图集切片，RenderGraph 绘制 640×360。--instances 为 1 到 1024。固定 32 列、间距 18×10 像素，每个切片占 8×8 像素，有独立对象 ID。

```powershell
./tools/arp_sprite_frame.exe --instances 1024 --profile 120 --rebuild
./tools/arp_sprite_frame.exe --instances 1024 --profile 120
python scripts/profile_sprites.py --instances 1024 --frames 120 --max-draws 1
python scripts/profile_sprites.py --instances 1024 --frames 30 --max-gpu-bytes 1
```

前两条的 mode 应依次为 rebuild、reuse。第三条应返回 exceeded=[]，第四条失败并在 exceeded 中列出 gpuPeakBytes。--instances 1025 直接调用宿主应报 ARP-PERF-INSTANCES。换自己的负载时同步调整项目中的数据来源、对象布局、预算及报告契约。不得因批次合并而改变透明对象顺序。

## Draw Call 核对

捕获时不使用 --profile。要求 renderdoccmd 和 qrenderdoc 在 PATH；可将工具替换为已发布的 sprite2d 项目程序。

```powershell
$env:ARP_SPRITE_ANALYZER = (Resolve-Path ./scripts).Path
$env:ARP_SPRITE_EXPECT = "grid"
renderdoccmd capture -w ./tools/arp_sprite_frame.exe --instances 1024 --rebuild --capture "$Workspace/before"
renderdoccmd capture -w ./tools/arp_sprite_frame.exe --instances 1024 --capture "$Workspace/after"
foreach ($name in "before","after") {
    $env:ARP_SPRITE_CAPTURE = (Resolve-Path "$Workspace/${name}_capture.rdc").Path
    qrenderdoc --python ./scripts/analyze_sprite.py
    Get-FileHash "$Workspace/${name}_capture.bmp"
}
```

两份 JSON 均应为 draws=1、instances=1024、pixels=65536。检查 Present 纹理、栅格中各个切片位置、上下半区颜色总数和两张 BMP 的哈希一致性。错误写入 .rdc.error.txt；缺失切片或错误遮挡时不能仅根据帧耗时采纳优化。
