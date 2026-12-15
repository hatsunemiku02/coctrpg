# AI CoC 大模型学习方案

日期：2026-12-11

状态：AI 骰子/角色卡工具调用、规则原文检索、独立跑团进度与 JSON 保存恢复已完成；已接入官方快速规则与中文授权角色卡参考，尚未调用真实模型。

目标：用 C++ 实现控制台文字跑团，学习模型接入、工具调用、资料检索和上下文管理。先在 macOS 运行，核心放在可复用 C++ 库中，当前直接使用控制台作为对话入口，手机适配按后续需要决定。

具体模块职责、权限和源码接口以 [AI-CoC架构设计.md](AI-CoC架构设计.md) 为准。本文保留学习路线、当前运行方式和后续范围。

可替换规则检索后端的实现见 [AI-CoC规则检索接入设计.md](AI-CoC规则检索接入设计.md)：统一接口只提供替换索引与文本查询，已接入关键词和 SQLite FTS5，后续可替换其他 RAG 检索组件。

## 1. 总体思路

采用 **AI 查规则并裁定 + 通用工具执行 + 本地存档**。

AI 负责理解规则、判断适用条件、选择检定技能与难度、依据工具结果叙述、扮演角色和推进剧情。程序负责真实随机数、角色状态读写、数值加减、基础技能/属性检定的成功等级与难度判定、工具执行与结果保存。

例如“是否需要侦查检定、要求什么难度”由 AI 结合原文判断；`check` 一次完成读取真实技能值、掷 D100、判定成功等级与是否达到指定难度。“SAN 减去指定数值后是多少、保存后的角色状态是什么”也由程序完成。只实现基础检定的数值判定，不扩展成完整 CoC 规则引擎；技能选择、特殊规则与叙述仍允许人工纠正。工具约定见 [AI-CoC工具ID约定.md](AI-CoC工具ID约定.md)。

聊天、角色卡、骰点和战斗是独立模块。底层聊天不理解 KP/PL，任意参与者可以组成群，私聊就是两人群。游戏部分按角色卡权限、骰点权限、聊天权限和 PL/KP 管理拆分，`Game` 负责装配、初始化、默认授权、参与者增删和管理员交接。具体聊天与工具直接调用各自模块。聊天参与者包含真人、AI 和程序机器人；机器人将群内命令连接到工具，模块内部通过通用权限接口检查发起者授权。

当前验证方式是一个 AI KP 与真人玩家，同时提供无模型的本地多人模式。代码可以绑定多个 AI 参与者，但不自动调度所有 AI；AI PL 的玩法设计留到后续。

## 2. 当前已经实现

| 模块 | 当前能力 |
|---|---|
| 聊天 | 参与者注册/停用、建群、成员增删、发送/读取/清空消息，独立的非成员访问授权，内存保存 |
| 跑团工具 | 角色卡、骰点和战斗分别由独立类提供，内部统一检查授权 |
| 游戏 | 初始化 KP/真人 PL/主群/机器人，默认授权、AI 绑定，管理员增删参与者和交接；具体聊天与工具不转发 |
| 工具机器人 | `robot` 参与者接收 `/roll`、`/card`，按发起者权限执行并将回执发回原群；同一消息只执行一次 |
| AI 接入 | 固定 AI 身份、按指定群回应、OpenAI 兼容 HTTP 请求、错误处理与耗时/token 用量 |
| 模型工具 | 11 个结构化工具：骰子、角色卡、规则检索与进度；同轮去重、失败续接、调用上限 |
| 规则资料 | 批量加载 Markdown/txt，可替换关键词/FTS5 后端，返回原文、标题路径和行号；资料保留真实 PDF 页码 |
| 跑团进度 | 地点、线索、NPC、事件和待处理行动，公开/当前群/KP 秘密隔离，每次模型请求重新注入，可独立保存恢复 |
| 控制台 | `Console` 提供 Game 配置，把指令转换为游戏管理或具体模块调用并显示结果；`main` 只负责启动 |

车卡目前支持 JSON 导入和通用资料创建，提供 `resources/characters/investigator.json` 示例；不生成完整 CoC 属性或分配职业点数。示例含属性、HP/SAN/MP、幸运、几个技能与物品，可以编辑后导入以继续开发 AI KP。可选 `background` 保存职业、经历和人物关系，供 AI 安排故事导入，旧卡片缺省为空。已有战斗模块只记录行动顺序，不作为下一步开发前提。

AI 可以主动通过 Function Calling 执行骰子和角色卡操作，查原文、保存进度后继续主持。真人聊天命令仍可使用。角色卡与进度可分别保存 JSON；聊天、群、机器人执行记录和战斗仅在内存中，尚不支持整团恢复。

## 3. 源码与调用链

CMake 构建一个可执行程序 `coctrpg_cli` 和一个静态库 `coctrpg_runtime`，运行时只有一个应用进程。

```text
apps/console/
├── main.cc                 # 启动参数、配置选择和入口
├── console.h
├── console.cc              # 终端指令转换、模块调用和结果显示
├── config.h
└── config.cc               # 模型配置、环境变量与启动资料读取

include/coctrpg/
├── chat.h                  # 独立通用聊天
├── character_manager.h     # 角色卡
├── dice_roller.h           # 骰点
├── combat_tracker.h        # 战斗顺序
├── agent.h                 # 固定 AI 身份的回应接口
├── response_scheduler.h    # 触发条件与公平调度
├── tool_robot.h            # 聊天命令与工具接入
├── function_tools.h        # 模型工具协议
├── materials.h            # 公开原文检索
├── progress.h             # 当前事实与 JSON
├── game.h                  # 装配、初始化、默认授权与参与者管理
├── model.h                 # 模型配置和回复数据
└── game/
    ├── character_permissions.h
    ├── dice_permissions.h
    ├── chat_permissions.h
    ├── material_permissions.h
    ├── progress_permissions.h
    └── participant_manager.h

src/
├── chat/chat.cc
├── tools/
│   ├── character_manager.cc
│   ├── dice_roller.cc
│   ├── progress.cc
│   └── combat_tracker.cc
├── robots/
│   ├── tool_robot.cc        # 聊天命令
│   └── function_tools.cc    # 模型工具
├── game/
│   ├── game.cc              # 模块装配、初始化和管理入口
│   ├── character_permissions.cc
│   ├── dice_permissions.cc
│   ├── chat_permissions.cc
│   ├── progress_permissions.cc
│   └── participant_manager.cc
├── ai/
│   ├── agent.cc             # 通过 Chat 读取历史并发送回复
│   ├── response_scheduler.cc # 按 AI/群积累消息和安排任务
│   ├── model_client.h
│   └── model_client.cc      # HTTP 请求与响应解析
└── materials/
    ├── materials.cc         # 原文、出处与统一校验
    ├── keyword_retriever.cc # 关键词后端
    ├── fts5_retriever.cc    # SQLite FTS5 后端
    └── fts5_unavailable.cc  # 禁用构建时的明确错误

resources/
├── prompts/kp.txt
├── scenarios/intro.md       # 原创短场景：雨夜档案室
├── scenarios/wei-shui-zou-xiang/ # 中文单人模组，完整原文与玩家/KP说明，留本地
├── scenario_originals/     # 第三方剧本 PDF 原件，留本地
├── rules/                  # 本地公开规则原文，17 个检索文件
├── rulebooks/              # 官方 PDF 原件，仅本地
└── characters/lin-zhou.json # 本次单人测试角色卡

config/example.json         # 模型配置模板
```

真人聊天：**控制台绑定当前真人 → Chat 查询 ChatPermissions，检查成员身份 → 保存消息。**

控制台入口由 `main → Console::run()` 驱动。`Console` 构造函数只提供 `GameConfig`，KP/PL、主群、机器人、默认权限和 AI 绑定由 `Game` 初始化。添加/移除参与者和管理员交接调用 `Game` 的管理入口，聊天和工具直接调用所装配模块。控制台提供单 KP、单 PL 跑团的开发与测试包装，游戏状态、权限和工具实现归现有模块；未来界面和存档功能继续依赖同一个 `Game` 结构。

真人 KP 默认拥有管理员身份；AI KP 模式由初始真人 PL 管理游戏。管理员具有完整工具权限和跨群聊天权限，能增删参与者、交接管理权。AI KP 具有主持所需的角色卡与战斗权限，聊天只限自己加入且获授权的群；AI 不借用真人管理员身份。普通 PL 能建群、投骰、创建/导入并管理自己的角色卡，不能管理整个游戏或默认读取他人的卡片。

AI 回应：**Chat 保存文字 → ResponseScheduler 判断等待条件并排队 → Agent 构造本群上下文 → ModelClient 后台 HTTP → 主线程执行工具并同 ID 回传 → AI 结束本轮并指定下次等待条件。**

聊天工具操作：**控制台绑定当前真人 → Chat 保存命令 → ToolRobot 读取该群原始消息 → CharacterManager / DiceRoller 查询发起者权限并执行 → Chat 保存机器人回复 → 控制台显示。**

机器人不维护另一份角色数据，也没有高权限工具账号。调用者只提交群 ID 与已保存的消息 ID，机器人在内部取得原始发起者与命令。同一消息 ID 重复处理返回已有结果；回复发送失败时只补发，不重复掷骰或扣数值。重新发送相同文字属于新命令；退出后的去重需后续持久化。

调用者直接使用 `game.chat`、`game.characters`、`game.dice`、`game.combat`、`game.materials` 和 `game.progress`。权限在模块内部检查，Game 不增加业务转发。检索与进度的模型工具结果只返回模型，避免把 KP 秘密回显到群。

聊天历史存在 Chat 中，Agent 按群保留摘要与未完成轮次。每次请求包含通用提示、当前群身份、最新可见工具资料与进度、剧本资料、历史摘要及最近原文；case 仅新轮次按需加入。历史在本轮启动时截断，新发言归下一轮。预算含工具定义与输出预留，较早历史分批总结，原聊天不删除。管理员可跨群访问，AI 不继承这种权限。

真人消息发送后立即保存，模型失败不会撤销消息，也不自动重试。`/reply` 续接未完成轮次，不重复已经执行的骰点或扣值。`/reset` 只清空当前群并丢弃旧轮次协议，卡片和进度不变。

HTTP 使用 libcurl，JSON 使用 nlohmann/json。CMake 优先使用已安装的 JSON 库，否则下载固定的 3.11.3 版本并校验 SHA-256。FTS5 默认编译 `third_party/sqlite/` 中的官方 SQLite 3.55.0 源码，链接为静态库；交付代码置于公有领域，可免费修改、分发与商用，不依赖系统 SQLite 或独立服务。

## 4. 构建与运行

在项目目录执行：

```bash
cmake -S . -B build
cmake --build build
./build/coctrpg_cli --local
```

默认构建启用 FTS5。AI 模式的 `config/example.json` 使用 `"retrieval": {"backend": "fts5"}`，可改成 `"keyword"`；不配置该项时默认采用关键词后端。只需要关键词时可用 `cmake -S . -B build -DCOCTRPG_ENABLE_FTS5=OFF`，此时显式选择 FTS5 会报错。

本地模式不读取模型密钥或启动资料，默认 `player` 与 `kp` 都是真人，KP 是管理员和初始操作者，主群加入机器人 `tools`。在项目目录的一个终端中：

```text
/add bob 玩家二
/as player
/card load resources/characters/investigator.json
/roll 1 100
/card change investigator SAN -3
/card show investigator
/card save investigator data-card.json
/as kp
/roll 1 100
/as player
/group 玩家私聊 bob
我找到了一个线索。
/invite tools
/roll 1 100
/as bob
/history
/quit
```

`/people` 查看活动参与者并标记管理员，`/groups` 查看当前真人可读的群，`/use 群ID` 切换。新群创建者自动加入并获得成员管理权限；邀请成员授予读写权限，移除成员撤销授权。本地身份切换用于模拟真人，不是网络认证，不能切换成 AI、机器人或已移除身份。主群外需要显式 `/invite tools`；机器人没有私聊特权。

管理员使用 `/add ID 名称 [pl|npc]` 添加真人参与者，PL 默认加入主群，NPC 等待邀请；`/kick ID` 移出游戏，`/remove ID` 只移出当前群。`/admin ID` 将管理员交接给活动的真人 KP/PL，交接立即对所有模块生效。当前管理员需先交接再退出，当前 KP 不能移出游戏。

`/card save 角色ID 文件` 保存 JSON，`/card load 文件` 读取文件并把完整 JSON 作为 `/card import JSON` 发到群；重复 ID 不覆盖既有卡片。`/card create ID 名称 字段=整数 ...` 也可创建最小卡片。`/card show` 会把卡片内容公开到当前群；卡片创建者自动获得权限，KP 与管理员的默认权限覆盖所有卡片，其他参与者需显式授权。机器人不接触本机路径。

`/roll`、`/card` 及机器人成功或失败回执都保存在群历史中，工具命令不会自动请求 AI。执行后可用 `/reply` 或继续普通聊天，让 AI 读取这些结果。完整命令见 `/help`。

规则检索和进度可以直接在本地模式验证：

```text
/rules load resources/rules/coc7-reference-cht-p002.md
/rules search "检定"
/rules load resources/rules/coc7-quickstart-en-p013.md
/rules search "Sanity"
/progress set location location group "调查员正在档案室"
/progress set pending pending group "等待玩家选择是否打开抽屉"
/progress set truth npc keeper "馆员知道失踪事件的真相"
/progress show
/progress save /tmp/coctrpg-progress.json
/reset
/progress load /tmp/coctrpg-progress.json
```

进度写入限 KP/管理员；保存恢复限真人管理员。`public` 是全团已知，`group` 是当前群已知，`keeper` 是 KP/管理员可读。进度存档不含角色卡、群、聊天或执行记录；恢复到新进程时，群须有相同 ID，角色卡单独导入。

使用 AI KP 时，先复制配置模板：

```bash
cp config/example.json config/local.json
```

填写 `model.name`，在启动终端设置 `ARK_API_KEY`，再执行：

```bash
./build/coctrpg_cli --config config/local.json
```

`base_url` 为接口根地址，程序追加 `/chat/completions`；密钥来自 `api_key_env` 指定的环境变量。`timeout_seconds` 默认为 60，可配置为 1 至 600 的整数。

相对资源路径以配置文件所在目录为基准，模板使用 `../resources`；提示词和可选场景路径以资源目录为基准。`paths.data` 为后续存档预留，当前未使用持久存档数据库；FTS5 的检索索引是运行时内存数据库。

通用提示词为 `resources/prompts/kp.txt`，只定义 KP 的通用职责。`kp.scenario_file` 作为独立资料上下文，不拼入通用提示词。特殊任务存放在 `resources/prompts/cases/*.txt`，配置 `kp.case_prompts` 名称到文件的映射，调用时才读取。例如：

```json
"case_prompts": {
  "start": "prompts/cases/start.txt"
}
```

`/start` 自动加载开场 case；管理员 `/reply kp case名称` 加载其他已配置 case。额外提示只作用于新建的当前轮次，工具调用和失败重试保留原提示，成功后普通聊天不再携带；重试时新指定的 case 不能替换未完成轮次。Agent 只处理额外文字，不理解具体 case。旧配置未映射 `start` 时使用默认开场文件，其他未知名称、缺失或空白文件在调用时报错。

模板已设置 `paths.rules_directory:"rules"`，AI 模式自动加载资源目录下的规则 Markdown/txt。现有 `config/local.json` 如果没有这一项，需要补上或通过 `/rules load` 加载。`agent.max_requests/max_tool_calls` 默认 8/16，最高 32/64；超限暂停，每次 HTTP 失败同样计入请求次数。

进入 AI 模式后可先 `/card load resources/characters/investigator.json`，再输入 `/start`，由 KP 根据资料自主安排导入；开场 case 只有一句任务，不枚举流程。实际是否需要检定由 AI 判断；只有工具成功才算掷骰或改值。`/progress show` 可核对是否已记录，模型遗漏或裁定错误仍需真人纠正。

不传 `--config` 时，优先读取工作目录下的 `config/local.json`，不存在时读取 `config/example.json`。本地配置已被 `.gitignore` 排除。

AI KP 模式初始真人 `player` 是管理员，准备好角色后输入 `/start`。普通文字先积累，AI 在 `finish_response` 中决定下一次等哪些真人；收齐并安静后触发，有新消息达到最长等待也触发。无新消息不请求模型。`@kp`、`/start`、`/reply` 强制触发；失败后手动续接，重复请求合并，case 不替换未完成轮次。默认并发 1，可有限并行，每群上下文独立。网络等待时可继续输入，`/wait` 等待处理完成；`/quit` 或输入结束立即退出并丢弃未完成回复。发起者需能读群，AI 需在群内并有读写权限，指定 case 仅管理员可用。回复统计包含总结请求，不代表账单。

配置 `response_schedule.quiet_ms/max_wait_ms/max_concurrent` 默认 2000/15000/1。`agent.context_window_tokens/max_output_tokens/summary_tokens/recent_messages` 默认 65536/2048/1024/16；按实际模型上限调整。预算使用保守字节估计，可能提前总结；固定资料或单条消息超限时明确报错。详细方案见 [AI-CoC会话管理设计.md](AI-CoC会话管理设计.md)。

2026-12-11 当前改动开启 `-Wall -Wextra -Wpedantic`、启用 FTS5 编译通过，无警告；66 项 case 检查、51 项开场检查与 22 项既有工具回归检查通过，共 139 项。覆盖 case 按需读取、工具多轮与失败保留、成功释放、跨群隔离、路径与管理员限制，以及多人角色背景、重复开始、旧卡片和进度。实现与方案一致：Agent 只接收本轮额外文字，控制台决定加载哪个 case，资料与通用职责独立提供。模型使用本地 HTTP 模拟服务，尚未调用真实模型，未评估 AI 导入安排的质量。日志位于 `/tmp/coctrpg-retrieval-work` 与 `/tmp/coctrpg-solo-prep`；本轮 `/start`、背景和提示词改动未提交，文档、本地配置、规则书与第三方剧本继续留在本地。

## 5. 后续学习顺序

| 阶段 | 目标 | 主要学习内容 |
|---|---|---|
| 1. 基础对话与工具 | 已完成真人聊天、骰点、角色卡与控制台 | 通用模块、权限、消息与结果 |
| 2. AI KP Agent | 工具协议已打通，下一步验证真实模型主持 | Function Calling、schema、调用 ID、去重和上限 |
| 3. 查规则 | 关键词/FTS5 可替换后端与实际快速规则已接入，下一步验证真实模型引用 | 原文检索、出处与上下文选择 |
| 4. 保存与恢复 | 卡片与当前进度可独立保存，整团及持久执行记录后续补齐 | 持久状态、信息范围、恢复与幂等 |
| 5. AI PL | 给不同参与者配置模型、权限和已知信息 | 角色行为、信息隔离与显式调度 |

现有控制台满足当前验证需求。可替换检索后端、中文单人剧本《为谁奏响》和林舟角色卡已准备好，下一步按 [单人测试说明](AI-CoC单人测试说明.md) 配置火山方舟账号/API Key 与可用模型，跑一段短团，核对工具、规则引用和进度。暂不开发图形界面或扩展战斗。

阶段 2 必须使用 API 的结构化工具调用协议：模型返回工具名、参数与调用 ID，程序直接调用已绑定授权的聊天或工具模块执行，用同一 ID 回传结果，再请求模型继续回复，并把实际结果同步到群。不解析模型自由文字中的特殊标记，也不把模型回复里出现的 `/roll` 当作已执行操作。

调用 ID 去重和上限已经实现，同一轮失败续接复用结果。跨进程去重以及整团恢复尚未实现，不把进度 JSON 当作完整存档。

当前进度已经保存地点、线索、NPC 变化、已发生事件和待处理行动。AI 决定记录什么，程序负责权限、参数与保存；每次模型请求都注入最新可见事实，不实现线索触发引擎。

## 6. 资料与裁定

“AI 看规则书”是由程序把相关原文送入当前请求。模型不能直接读取本机文件，也不能靠提示词永久记住整本书。

已从 [Chaosium 官方免费入口](https://www.chaosium.com/cthulhu-quickstart/) 下载第七版 Quick-Start 英文 PDF，并提取其中全部通用规则：PDF 第 6～16 页的介绍与规则、30 页的全部临时疯狂表、31 页的现实认知检定补充、32 页的 Flesh Ward 与护甲原句、43～44 页空白角色卡的技能基础值及速查。双栏正文、跨栏成功等级与六行伤害表已核对阅读顺序；图片速查经 OCR 后对照原图转写。剧本人物、地图、真相、线索和专用数值保持独立。

另从 [摩埃授权中文发行页](https://www.wix.moaideas.net/call-of-cthulu-trpg-cht) 下载中文角色卡，转写第 2 页快速参考并附官方勘误。原件位于 `resources/rulebooks/`；`resources/rules/` 共 17 个检索文件（16 个英文原文、1 个中文速查），均保留本地、不随代码提交。

完整提取只针对已取得的 Quick-Start；它本身不是完整商业版 Keeper Rulebook，不包含从零车卡的完整规则，速查中的 `100/96+` 也没有阈值适用条件。中文参考只是摘要，当前没有取得可确认的免费完整中文守秘人规则书。模型可以查询英文规则并用中文解释。出处保留标题、真实 PDF 页码及本地文本行号，找不到依据时说明缺失。检索组件按独立设计接入，保持原文与出处接口统一。

当前让 AI KP 读资料的两条链路：

- **规则按需查**：`paths.rules_directory` 指定公开规则目录，启动时由程序批量读入 `Materials` 并建索引。每次模型请求只提供来源名称和 `search_rules` 工具；模型返回文本查询后，程序通过所选后端检索 1～5 段原文，附出处，以同一调用 ID 回传，模型继续主持。是否查规则由模型决定，当前没有每轮强制检索。
- **剧本独立查**：当前本地配置用 `kp.scenario_file` 给 KP 一份简短主持说明，`kp.scenario_directory` 将《为谁奏响》的完整 16 页原文装入独立 `Materials`。`retrieval.scenario_backend:"fts5_trigram"` 用 SQLite 查询中文短语，`search_scenario` 按 KP 的真实身份返回原文。真人 PL、AI PL、机器人都不能检索，结果不向玩家聊天公开。没有指定剧本目录时，短场景仍可全文提供。剧本不进入规则目录，也不自动交给 AI PL。

剧本提供背景与真相，`Progress` 提供当前已经发生的事实。AI 每次请求都读取最新可见进度，因此需要把确认的变化通过工具保存，不能只依赖初始剧本或旧聊天。上述链路已通过本地模拟服务捕获请求核对，尚未验证真实模型的查询与主持效果。

重要裁定附原文依据，固定规则版本，明确房规优先级。完整 PDF 解析复用现成库，扫描版先做 OCR。短模组可以直接作为 KP 资料，不建设场景编辑器。

KP 可读取模组真相，AI PL 只能读取自己的角色资料与已知信息。权限限制同时用于聊天上下文和后续资料查询；玩家可见的输出不能直接暴露秘密资料。

## 7. 执行边界

- 骰点由程序产生；模型生成的数字不是实际骰点。
- 数值与状态变化通过工具执行，以已保存的数据为准。
- CoC 规则解释、成功等级、SAN 损失和战斗裁定由真人或 AI 查资料处理。
- 同轮工具结果在内存中保存并复用；跨进程执行记录尚未持久化。
- 当前聊天与工具在主线程串行操作，模型 HTTP 由本地调度器有限并行；没有网络聊天服务。
- 真人决定关键行动，AI 提出需要选择的问题后等待输入。
- 模型错误可以暂停并人工纠正，不自动重试。
- 模型调用消耗 token；已有每轮次数上限，免费试用不能作为长期免费保证，按金额控制预算仍待补齐。

## 8. 参考资料

- [火山方舟快速入门](https://www.volcengine.com/docs/82379/1399008?lang=zh)
- [火山方舟模型列表](https://www.volcengine.com/docs/82379/1330310?lang=zh)
- [免费推理额度与安心体验模式](https://www.volcengine.com/docs/82379/1399514?lang=zh)
- [Chaosium：CoC 快速入门规则入口](https://www.chaosium.com/call-of-cthulhu-quick-start-rules-pod/)
