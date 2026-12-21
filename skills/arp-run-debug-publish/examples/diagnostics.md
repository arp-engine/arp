# 原生发布自检

在安装版本包目录执行。Windows x64，要求同版本 MinGW 的 g++、objdump、GDB，以及 Python 和 CMake 3.24+ 在 PATH 上。$Workspace 为可写路径。用新的测试目录，不修改游戏发布物。

```powershell
$case = New-Item -ItemType Directory -Path "$Workspace/Diagnostic Case"
$exe = Join-Path $case.FullName "Test.exe"
g++ -std=c++20 -g -O0 -static-libgcc -static-libstdc++ examples/diagnostic.cpp -o $exe
cmake "-DEXE=$exe" -P scripts/check_release.cmake
$bin = Split-Path (Get-Command g++.exe).Source
Copy-Item -LiteralPath (Join-Path $bin "libwinpthread-1.dll") -Destination $case.FullName
cmake "-DEXE=$exe" -P scripts/check_release.cmake
python scripts/trace_release.py --output "$Workspace/normal.log" $exe
python scripts/trace_release.py --output "$Workspace/trap.log" $exe --diagnostic-trap
```

第一轮应报 ARP-RELEASE-MISSING: libwinpthread-1.dll，补齐后应有 ARP-RELEASE-LOCAL 和 ARP-RELEASE-IMPORTS-OK。示例要求 POSIX 线程版 MinGW；实际项目应由 ARP::Game 的安装规则部署所需运行库。普通调试执行返回 0、ARP-TRACE-CLEAN。最后一条只用于[检查程序](diagnostic.cpp)并仅在调试器中运行，故意停止，返回 1、ARP-TRACE-SIGNAL、SIGILL。trap.log 中 #0 应为 diagnosticStop，#1 为 main，含 diagnostic.cpp 的源行。去掉 --diagnostic-trap 并换新日志名即可恢复正常。

换成实际项目时，先检查独立目录的 MyGame.exe，再原样传入复现所需的游戏参数。保留匹配二进制的调试符号和项目源码；不要将检查程序或故障分支打进游戏。符号化项目代码无需引擎 checkout。设备、资产、脚本和 RenderGraph 故障需各自的诊断证据。
