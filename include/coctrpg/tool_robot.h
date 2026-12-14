#pragma once

#include "coctrpg/character_manager.h"
#include "coctrpg/chat.h"
#include "coctrpg/dice_roller.h"
#include "coctrpg/function_tools.h"
#include "coctrpg/materials.h"
#include "coctrpg/progress.h"
#include "coctrpg/scenario_library.h"

#include <map>
#include <optional>
#include <tuple>

namespace coctrpg {

struct RobotReply {
    ChatMessage message;
    bool success = true;
    // 角色卡导出内容供界面保存；机器人不访问本机文件。
    std::optional<std::string> character_json;
};

// 将聊天命令连接到工具模块；不调用模型、不持有另一份游戏状态。
class ToolRobot : public FunctionTools {
public:
    ToolRobot(std::string participant_id, Chat& chat,
              CharacterManager& characters, DiceRoller& dice,
              Materials* materials = nullptr, Progress* progress = nullptr,
              ScenarioLibrary* scenario = nullptr, FunctionApprovals* approvals = nullptr);

    const std::string& participant_id() const { return participant_id_; }

    // 只处理聊天中已保存的消息；普通文字和机器人消息返回 nullopt。
    // 同一消息 ID 只执行一次；发送回复失败后可重试，不重复改变状态。
    std::optional<RobotReply> handle(GroupId group_id, std::uint64_t message_id);
    std::vector<ToolDefinition> definitions() const override;
    std::optional<std::string> execute(const ToolContext& context, const ToolCall& call) override;
    void cancel(const ToolContext& context) override;
    std::string context(const std::string& actor, GroupId group) const override;
    std::string turn_context(const std::string& actor, GroupId group) const override;
    nlohmann::json save_state() const;
    void restore_state(const nlohmann::json& state);

private:
    struct Execution {
        std::string text;
        bool success = true;
        std::optional<std::string> character_json;
        std::optional<ChatMessage> reply;
    };

    Execution execute(const ChatMessage& message);
    std::optional<std::string> execute_function(const ToolContext& context, const ToolCall& call);

    struct FunctionExecution {
        std::string name;
        std::string arguments;
        std::string result;
        std::optional<ChatMessage> reply;
        std::string prepared;
    };

    std::string participant_id_;
    Chat& chat_;
    CharacterManager& characters_;
    DiceRoller& dice_;
    Materials* materials_;
    Progress* progress_;
    ScenarioLibrary* scenario_;
    FunctionApprovals* approvals_;
    std::map<std::uint64_t, Execution> executions_;
    std::map<std::tuple<std::string, GroupId, std::uint64_t, std::string>,
             FunctionExecution> function_executions_;
};

}  // namespace coctrpg
