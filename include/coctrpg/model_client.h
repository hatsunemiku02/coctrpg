#pragma once

#include "coctrpg/model.h"

#include <memory>
#include <string>
#include <vector>

namespace coctrpg::ai {

// 包括已取消但尚未结束的后台请求，供调度器约束实际并行数量。
int pending_requests();

struct Message {
    std::string role;
    std::string content;
    std::vector<ToolCall> tool_calls{};
    std::string tool_call_id{};
    std::string reasoning{};
};

// 上层只使用此接口；具体服务的请求格式与回复解析由子类实现。
class ModelClient {
public:
    virtual ~ModelClient() = default;
    static std::shared_ptr<ModelClient> create(ModelConfig config = {}, Records records = {});
    ModelReply complete(const std::vector<Message>& messages,
                        const std::vector<ToolDefinition>& tools = {},
                        int max_output_tokens = 0,
                        nlohmann::json context = nlohmann::json::object()) const;
    nlohmann::json identity() const;

protected:
    explicit ModelClient(ModelConfig config, Records records);
    virtual std::string request_url() const = 0;
    virtual nlohmann::json make_request(const std::vector<Message>& messages,
                                      const std::vector<ToolDefinition>& tools,
                                      int max_output_tokens) const = 0;
    virtual ModelReply parse_response(const nlohmann::json& response) const = 0;
    ModelConfig config_;

private:
    Records records_;
};

}  // namespace coctrpg::ai
