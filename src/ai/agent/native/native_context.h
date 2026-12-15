#pragma once

#include "coctrpg/agent.h"
#include "coctrpg/model_client.h"

#include <future>

namespace coctrpg::ai::native {

struct Session;

struct Compaction {
    std::future<CompactionReply> pending;
    std::size_t count = 0;
    int attempts = 0;
    bool done = false;
    std::string error;
    // 仅失败时补一次，并优先扩大旧完整历史范围。
    std::size_t min_count = 0;
    bool waiting() const;
    void reset();
};

struct RequestContext {
    std::vector<Message> base;
    std::vector<Message> current_context;
    std::vector<Message> messages;
    std::string fixed_context;
    std::size_t budget = 0;
    std::size_t trigger = 0;
    std::size_t target_input = 0;
    std::size_t estimated_input = 0;
};

RequestContext prepare_context(const AgentHost&, const AgentConfig&, const ChatGroup&,
                               Session&, const std::vector<ToolDefinition>&);
// 返回 true 表示摘要请求已发出；通过校验后才替换原历史。
bool advance_compaction(const AgentHost&, const AgentConfig&, std::shared_ptr<ModelClient>,
                        GroupId, Session&, std::vector<ToolDefinition>&, RequestContext&);

}  // namespace coctrpg::ai::native
