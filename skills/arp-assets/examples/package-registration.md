# 检查模板资源包

通过 Editor CLI 创建 `2d` 项目并查看生成的 `project.arp.yaml`。项目清单应登记 `assets/main`。关闭项目并用同一路径重新打开，确认 `state` 报告 `hasProject: true` 且入口相机可查询。

将项目复制到测试目录，在副本中把该包路径改成不存在的目录，再尝试打开副本。验证错误结果以及已打开项目没有被替换。

也可以在设置好 Editor 会话环境变量后，从本 Skill 根目录执行检查脚本。

```powershell
python scripts/check_registration.py "<ARP 安装根目录>" "<有效项目>"
python scripts/check_registration.py "<ARP 安装根目录>" "<缺失包的项目副本>" --expect-rejected
```
