# 验证纯 ArpScript 模块

```powershell
python scripts/validate_example.py "<ARP 安装根目录>"
```

在 Skill 根目录运行。先验证含单个 `score` 函数的包，在临时副本中引入语法错误并验证拒绝。AOT 校验用于验证编译输入，项目制作仍可使用 Interpreter。
