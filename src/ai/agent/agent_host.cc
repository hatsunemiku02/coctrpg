#include "coctrpg/agent_host.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace coctrpg::ai {

AgentHost::AgentHost(Chat& chat, std::string actor, FunctionTools* tools)
    : chat_(&chat), actor_(std::move(actor)), tools_(tools) {
    if (actor_.empty()) throw std::invalid_argument("Agent 身份不能为空。");
}

Records AgentHost::records() const { return chat_->records(); }

void AgentHost::require_access(ChatOperation operation, GroupId id) const {
    chat_->require_access(actor_, operation, id);
    const auto current = chat_->group(actor_, id);
    if (chat_->participant(actor_).type != ParticipantType::ai ||
        std::find(current.members.begin(), current.members.end(), actor_) == current.members.end())
        throw std::runtime_error("只有当前群 AI 成员可以使用 Agent 权限。");
}

ChatGroup AgentHost::group(GroupId id) const {
    require_access(ChatOperation::read, id);
    return chat_->group(actor_, id);
}

std::vector<ChatGroup> AgentHost::groups() const {
    std::vector<ChatGroup> result;
    for (const auto& current : chat_->groups(actor_)) {
        try { require_access(ChatOperation::read, current.id); }
        catch (const std::exception&) { continue; }
        result.push_back(current);
    }
    return result;
}

std::vector<ChatMessage> AgentHost::messages(GroupId id) const {
    require_access(ChatOperation::read, id);
    return chat_->messages(actor_, id);
}

const Participant& AgentHost::participant(const std::string& id) const {
    return chat_->participant(id);
}

ChatMessage AgentHost::send_message(GroupId id, const std::string& text) const {
    require_access(ChatOperation::write, id);
    return chat_->send_message(actor_, id, text);
}

std::vector<ToolDefinition> AgentHost::tool_definitions() const {
    return tools_ ? tools_->definitions() : std::vector<ToolDefinition>{};
}

std::optional<std::string> AgentHost::execute_tool(
    GroupId id, std::uint64_t turn, const ToolCall& call) const {
    require_access(ChatOperation::read, id);
    require_access(ChatOperation::write, id);
    if (!tools_) throw std::runtime_error("Agent 未配置工具。");
    return tools_->execute({actor_, id, turn}, call);
}

void AgentHost::cancel_tools(GroupId id, std::uint64_t turn) const {
    // 撤销只释放绑定身份的待处理工具；移出群后也必须能够清理。
    if (tools_) tools_->cancel({actor_, id, turn});
}

std::string AgentHost::tool_context(GroupId id) const {
    require_access(ChatOperation::read, id);
    return tools_ ? tools_->context(actor_, id) : "";
}

std::string AgentHost::turn_context(GroupId id) const {
    require_access(ChatOperation::read, id);
    return tools_ ? tools_->turn_context(actor_, id) : "";
}

}  // namespace coctrpg::ai
