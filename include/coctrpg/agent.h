#pragma once

#include "coctrpg/chat.h"
#include "coctrpg/model.h"

#include <memory>
#include <string>

namespace coctrpg::ai {

class ModelClient;

// 固定 AI 身份；每群独立维护模型上下文与未完成轮次。状态操作在调用线程执行。
class Agent {
public:
    Agent(std::string participant_id, AgentConfig config, FunctionTools* tools = nullptr,
          Records records = {});
    ~Agent();
    // 额外提示仅用于新轮次；未完成轮次重试沿用原提示，成功后释放。
    ModelReply respond(Chat& chat, GroupId group,
                       const std::string& extra_prompt = {}) const;
    // 非阻塞推进一轮：只有 HTTP 使用后台线程，工具与聊天变更在调用线程执行。
    std::optional<ModelReply> step(Chat& chat, GroupId group,
                                   const std::string& extra_prompt = {}) const;
    // 清空历史、移出群或撤销任务时丢弃旧轮次及摘要，不发布过时结果。
    void cancel(GroupId group) const;
    // 保留已发布正文与已执行工具，停止网络和未执行工具；下一轮接收新输入。
    bool interrupt(Chat& chat, GroupId group) const;
    bool waiting_for_tool(GroupId group) const;
    bool request_limit_reached(GroupId group) const;
    // 保留当前轮次、提示与执行结果；继续时重置请求、工具与压缩计数。
    // 收束时跳过剩余工具并补齐协议，再禁用工具生成最终回复。
    void resolve_request_limit(GroupId group, RequestLimitAction action) const;
    // 修改配置不改变正在执行或暂停的回合，下个新回合生效。
    void set_reasoning_effort(const std::string& effort);
    void set_thinking_budget(std::optional<int> budget);
    nlohmann::json thinking_state(GroupId group) const;
    // 次数或压缩暂停可保存；恢复后等待管理员继续，不自动执行待处理工具。
    nlohmann::json save_state(const Chat& chat) const;
    void restore_state(const nlohmann::json& state, const Chat& chat);
    static std::unique_ptr<Agent> from_state(
        std::string participant_id, const nlohmann::json& state,
        FunctionTools* tools, Records records,
        const std::vector<const Agent*>& configured = {});

private:
    struct Turn;
    struct Session;
    std::string participant_id_;
    AgentConfig config_;
    std::shared_ptr<ModelClient> client_;
    Records records_;
    FunctionTools* tools_;
    mutable std::map<GroupId, std::unique_ptr<Session>> sessions_;
};

}  // namespace coctrpg::ai
