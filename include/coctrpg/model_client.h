#pragma once

#include "coctrpg/model.h"

#include <memory>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <functional>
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
    nlohmann::json response_items = nlohmann::json::array();
    // 程序上下文的类别，仅用于去重和存档，不发送到模型协议。
    std::string context_key{};
};

void to_json(nlohmann::json& value, const Message& message);
void from_json(const nlohmann::json& value, Message& message);
// 完成的历史必须保留成对工具协议；不接受悬空调用或结果。
void validate_messages(const std::vector<Message>& messages);

struct CompactionReply {
    std::vector<Message> messages;
    ModelReply usage;
};

// 网络线程只投递正文；主线程发布并确认后才继续读取。取消可唤醒投递等待。
class RequestControl {
public:
    void cancel();
    bool cancelled() const { return cancelled_.load(); }
    void deliver(const std::string& text);
    std::string take();
private:
    std::atomic<bool> cancelled_{false};
    std::mutex mutex_;
    std::condition_variable changed_;
    std::string text_;
};

// 上层只使用此接口；具体服务的请求格式与回复解析由子类实现。
class ModelClient {
public:
    virtual ~ModelClient() = default;
    static std::shared_ptr<ModelClient> create(ModelConfig config = {}, Records records = {});
    ModelReply complete(const std::vector<Message>& messages,
                        const std::vector<ToolDefinition>& tools = {},
                        int max_output_tokens = 0,
                        nlohmann::json context = nlohmann::json::object(),
                        std::shared_ptr<RequestControl> control = {},
                        bool allow_tools = true) const;
    // fixed_context 只提供背景，不属于待压缩历史或返回的 messages。
    // max_output_tokens 是压缩输出预算；原生托管压缩由后端按目标处理。
    virtual CompactionReply compact(
        const std::vector<Message>& messages,
        const std::string& fixed_context = {},
        const std::string& instructions = {},
        const std::vector<ToolDefinition>& tools = {},
        int max_output_tokens = 0,
        nlohmann::json context = nlohmann::json::object(),
        std::shared_ptr<RequestControl> control = {}) const;
    nlohmann::json identity() const;

protected:
    explicit ModelClient(ModelConfig config, Records records);
    virtual std::string request_url() const = 0;
    virtual nlohmann::json make_request(const std::vector<Message>& messages,
                                      const std::vector<ToolDefinition>& tools,
                                      int max_output_tokens) const = 0;
    virtual ModelReply parse_response(const nlohmann::json& response) const = 0;
    void perform(const nlohmann::json& document, const std::string& url,
                 nlohmann::json context,
                 const std::function<void(const nlohmann::json&,
                                          std::chrono::milliseconds)>& consume,
                 std::shared_ptr<RequestControl> control = {}) const;
    ModelConfig config_;

private:
    Records records_;
};

}  // namespace coctrpg::ai
