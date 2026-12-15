#pragma once

#include "coctrpg/function_tools.h"

namespace coctrpg::ai {

// 程序构造的身份与权限边界。后端不获得原始 Chat 或 FunctionTools。
// 外部进程的文件/命令权限仍须由其适配器单独约束。
class AgentHost {
public:
    AgentHost(Chat& chat, std::string actor, FunctionTools* tools = nullptr);
    const std::string& actor() const { return actor_; }
    Records records() const;
    void require_access(ChatOperation operation, GroupId group) const;
    ChatGroup group(GroupId group) const;
    std::vector<ChatGroup> groups() const;
    std::vector<ChatMessage> messages(GroupId group) const;
    const Participant& participant(const std::string& id) const;
    ChatMessage send_message(GroupId group, const std::string& text) const;
    bool has_tools() const { return tools_ != nullptr; }
    std::vector<ToolDefinition> tool_definitions() const;
    std::optional<std::string> execute_tool(GroupId group, std::uint64_t turn,
                                          const ToolCall& call) const;
    void cancel_tools(GroupId group, std::uint64_t turn) const;
    std::string tool_context(GroupId group) const;
    std::string turn_context(GroupId group) const;

private:
    Chat* chat_;
    const std::string actor_;
    FunctionTools* tools_;
};

}  // namespace coctrpg::ai
