# 项目启动说明

## 前置条件

需要 CMake 3.16 以上、支持 C++17 的编译器、libcurl。macOS 的终端行编辑使用系统自带的 BSD 许可 libedit；Linux 需安装 libedit 开发包。nlohmann/json 如系统未安装，首次 CMake 配置会下载。SQLite 源码已随工程提供，默认构建 FTS5，无需系统 SQLite 或独立服务。

## Action: solo-local

命令以 [run.json](run.json) 为准，使用 [启动脚本](../../scripts/play-solo.sh)，构建产物放在已忽略的 `build`。

已在 macOS 通过该脚本的公开调用验证：出现真人模式提示符，自动导入林舟角色卡与 17 份规则，角色查询、Sanity 规则检索和真实掷骰成功，正常退出。

这个动作验证离线工具能力，没有 AI 主持；该模式采用默认关键词检索。AI 模式需方舟 API Key 与账号可用的模型 ID，步骤和独立 SQLite 模拟验证状态见 [单人测试说明](../../AI-CoC单人测试说明.md)。没有把密钥或未验证的真实 API 启动保存为 Run 动作。

输入 `/quit` 退出当前控制台。

## Action: solo-qwen4-local

复用现有启动脚本与 `config/qwen4-local.json`，要求本地 Ollama 在 `127.0.0.1:11434` 运行并已安装 `qwen4:35b-a3b`。不需要 API Key。脚本自动编译并导入林舟角色卡，输入 `/start` 进入《为谁奏响》。原离线动作保持可用。

已于 2026-12-15 验证该命令到达 AI KP 模式的可用提示符，加载 17 份规则并成功导入林舟角色卡。聊天通过标准输入也可操作；`/wait` 等待本轮回复，`/save` 保存完整游戏、对话与 AI 上下文。日志和存档位置以实际控制台输出为准。
