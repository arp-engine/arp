# 2D 场景制作往返

Windows 诊断：若 CLI 首次请求即断连，先看 Editor 日志。已复现同一工程根目录中文件名为 `Changed project 测试.arp` 时触发 `EDITOR-ATLAS: UI text layout shaping supports declared Latin text only.`，同内容的 `Changed project test.arp` 正常。可在独立目录用下方命令验证；暂用 ASCII 脚本文件名，不要直接改名已被项目引用的文件。此限制与游戏内 Resource 中文字体、脚本工具编译中文路径是不同问题。

```powershell
python scripts/project_roundtrip.py "<ARP 安装根目录>"
python scripts/project_roundtrip.py "<ARP 安装根目录>" --template 3d
```

在命令末尾加 `--catalog editor-api.json` 导出当前安装版 Editor 的实时契约。文件必须不存在，重复指定会报 ARP-EDITOR-CATALOG-EXISTS。用 `tools["project.create"].inputSchema.required` 查询必填参数；从 components 按 typeName 查组件。目录来自该模板的 MCP tools/list 与 scene.component.catalog.get，不推断游戏宿主已导入脚本模块。

脚本相对于 Skill 根目录。脚本在临时目录启动隐藏 Editor，使用安装包中的 Interpreter CLI 创建项目，查询组件目录和对应的相机，改名后保存、关闭和重开项目，再加载制作态场景并检查对象名称。3D 模板额外检查天空对象。两种模板都验证非法场景路径失败。退出码 0 且输出 `status: ok` 为通过。

加上 `--output "<新目录>"` 可保留已验证的小项目。用安装版 Editor 打开该目录，加载 `roundtrip.arp.yaml` 查看修改后的相机。项目入口和保存的制作态场景由项目清单和各自的公开契约描述。

练习：用 `--output "Camera A"` 创建第一版，原样再执行一次应在启动 Editor 前报 `ARP-EDITOR-PROJECT-EXISTS`，已有项目不变。将输出改成 `--output "Camera B" --template 3d` 再运行，对照两份场景的相机和天空对象。若还要导出组件目录，两次请分别指定不同的新文件名。
