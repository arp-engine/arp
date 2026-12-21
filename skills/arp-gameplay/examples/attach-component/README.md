# 在场景中挂载脚本组件

将本目录复制为临时工作区下的 `workspace/`。使用临时工作区作为 Editor 的 `--project-root`，以 `--source-write` 启动并配置 CLI 会话环境。目录内的项目清单为 Counter 模块预先声明了真实身份和执行预算。

在 Skill 根目录运行 `python scripts/attach_example.py "<ARP 安装根目录>"`。它打开 source workspace、加载场景并将场景准备为 v4。它会先提交一个无效字段值并验证拒绝，再挂载 Counter，保存并重载场景，检查 Counter 仍在对象 Inspector 中。请在这个可丢弃工作区运行。
