#include "ai/model/protocol/chat_completions.h"

#include <set>
#include <stdexcept>
#include <utility>

namespace coctrpg::ai::chat_completions {
namespace {

using Json = nlohmann::json;

std::optional<std::uint64_t> token_count(const Json& usage, const char* field) {
    if (!usage.is_object() || !usage.contains(field)) {
        return std::nullopt;
    }
    const auto& value = usage[field];
    if (value.is_number_unsigned()) {
        return value.get<std::uint64_t>();
    }
    if (value.is_number_integer() && value.get<std::int64_t>() >= 0) {
        return static_cast<std::uint64_t>(value.get<std::int64_t>());
    }
    return std::nullopt;
}

}  // namespace

Json request(const ModelConfig& config, const std::vector<Message>& messages,
             const std::vector<ToolDefinition>& tools, int max_output_tokens,
             const char* reasoning_field) {
    Json request_messages = Json::array();
    for (const auto& message : messages) {
        Json entry{{"role", message.role}, {"content", message.content}};
        if (!message.reasoning.empty()) {
            entry[reasoning_field] = message.reasoning;
        }
        if (!message.tool_calls.empty()) {
            entry["tool_calls"] = Json::array();
            if (message.content.empty()) {
                entry["content"] = nullptr;
            }
            for (const auto& call : message.tool_calls) {
                entry["tool_calls"].push_back(
                    {{"id", call.id}, {"type", "function"},
                     {"function", {{"name", call.name}, {"arguments", call.arguments}}}});
            }
        }
        if (!message.tool_call_id.empty()) {
            entry["tool_call_id"] = message.tool_call_id;
        }
        request_messages.push_back(std::move(entry));
    }
    Json document{{"model", config.name}, {"messages", std::move(request_messages)},
                  {"stream", false}};
    if (max_output_tokens > 0) {
        document["max_tokens"] = max_output_tokens;
    }
    if (!tools.empty()) {
        document["tools"] = Json::array();
        for (const auto& tool : tools) {
            document["tools"].push_back(
                {{"type", "function"},
                 {"function", {{"name", tool.name}, {"description", tool.description},
                               {"parameters", Json::parse(tool.parameters)}}}});
        }
        document["tool_choice"] = "auto";
    } else {
        document["tool_choice"] = "none";
    }
    const bool native = config.backend == ModelBackend::ollama;
    const bool off = config.reasoning_effort == "off" || config.reasoning_effort == "none";
    const bool exhausted = config.thinking_budget && *config.thinking_budget == 0;
    document["reasoning_effort"] = off || (!native && exhausted)
        ? (native ? "off" : "none") : config.reasoning_effort;
    document["enable_thinking"] = !off && (native || !exhausted);
    if (native) {
        // 显式覆盖服务端默认预算，用户选择 unlimited 时也不受其环境变量限制。
        document["thinking_budget"] = config.thinking_budget.value_or(-1);
    } else if (config.thinking_budget && *config.thinking_budget > 0) {
        document["thinking_budget"] = *config.thinking_budget;
    }
    return document;
}

ModelReply reply(const Json& response, const char* reasoning_field) {
    if (response.is_discarded()) {
        throw std::runtime_error("模型响应不是有效 JSON。");
    }
    if (!response.is_object() || !response.contains("choices") ||
        !response["choices"].is_array() || response["choices"].empty()) {
        throw std::runtime_error("模型响应缺少有效的 choices。");
    }
    const auto& choice = response["choices"][0];
    if (!choice.is_object() || !choice.contains("message") ||
        !choice["message"].is_object()) {
        throw std::runtime_error("模型响应缺少有效的 message。");
    }
    const auto& message = choice["message"];
    ModelReply result;
    if (response.contains("usage")) {
        result.prompt_tokens = token_count(response["usage"], "prompt_tokens");
        result.completion_tokens = token_count(response["usage"], "completion_tokens");
        const auto details = response["usage"].find("completion_tokens_details");
        if (details != response["usage"].end())
            result.reasoning_tokens = token_count(*details, "reasoning_tokens");
    }
    if (choice.contains("finish_reason") && choice["finish_reason"].is_string()) {
        const auto reason = choice["finish_reason"].get<std::string>();
        if (reason == "length") {
            // 截断的工具参数可能不是合法 JSON；整批不解析、不执行、不公开。
            result.truncated = true;
            return result;
        }
        if (reason == "content_filter") {
            throw std::runtime_error("模型服务未提供本轮回复（content_filter）。");
        }
    }
    if (message.contains(reasoning_field) && !message[reasoning_field].is_null()) {
        if (!message[reasoning_field].is_string()) {
            throw std::runtime_error("模型思考内容必须是字符串。");
        }
        result.reasoning = message[reasoning_field].get<std::string>();
    }
    if (message.contains("tool_calls") && !message["tool_calls"].is_null()) {
        if (!message["tool_calls"].is_array()) {
            throw std::runtime_error("模型 tool_calls 必须是数组。");
        }
        std::set<std::string> ids;
        for (const auto& call : message["tool_calls"]) {
            if (!call.is_object() || !call.contains("id") || !call["id"].is_string() ||
                call["id"].get_ref<const std::string&>().empty() ||
                call.value("type", Json{}) != "function" ||
                !call.contains("function") || !call["function"].is_object()) {
                throw std::runtime_error("模型工具请求缺少有效的 id/type/function。");
            }
            const auto& function = call["function"];
            if (!function.contains("name") || !function["name"].is_string() ||
                function["name"].get_ref<const std::string&>().empty() ||
                !function.contains("arguments") || !function["arguments"].is_string()) {
                throw std::runtime_error("模型工具请求缺少有效的 name/arguments。");
            }
            const auto id = call["id"].get<std::string>();
            if (!ids.insert(id).second) {
                throw std::runtime_error("同批模型工具请求的 id 重复。");
            }
            result.tool_calls.push_back({id, function["name"].get<std::string>(),
                                        function["arguments"].get<std::string>()});
        }
    }
    if (message.contains("content") && message["content"].is_string()) {
        result.text = message["content"].get<std::string>();
    } else if (result.tool_calls.empty() ||
               (message.contains("content") && !message["content"].is_null())) {
        throw std::runtime_error("模型响应缺少文字回复。");
    }
    if (result.tool_calls.empty() &&
        result.text.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::runtime_error("模型返回了空回复。");
    }
    return result;
}

}  // namespace coctrpg::ai::chat_completions
