#include "ai/model/openai/openai_responses_model_client.h"

#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace coctrpg::ai {
namespace {

using Json = nlohmann::json;

std::string string_field(const Json& item, const char* name) {
    if (!item.contains(name) || !item[name].is_string() ||
        item[name].get_ref<const std::string&>().empty())
        throw std::runtime_error(std::string("Responses 缺少有效的 ") + name + "。");
    return item[name].get<std::string>();
}

void usage(const Json& response, ModelReply& result) {
    if (!response.contains("usage") || !response["usage"].is_object()) return;
    const auto& value = response["usage"];
    auto count = [&](const char* name) -> std::optional<std::uint64_t> {
        if (value.contains(name) && value[name].is_number_integer() && value[name] >= 0)
            return value[name].get<std::uint64_t>();
        return std::nullopt;
    };
    result.prompt_tokens = count("input_tokens");
    result.completion_tokens = count("output_tokens");
    if (value.contains("output_tokens_details") && value["output_tokens_details"].is_object()) {
        const auto& details = value["output_tokens_details"];
        if (details.contains("reasoning_tokens") && details["reasoning_tokens"].is_number_integer() &&
            details["reasoning_tokens"] >= 0)
            result.reasoning_tokens = details["reasoning_tokens"].get<std::uint64_t>();
    }
}

// 加密项与 phase 属于模型协议，不能改写成普通文字。
Json input_items(const std::vector<Message>& messages) {
    validate_messages(messages);
    Json input = Json::array();
    std::map<std::string, std::string> calls;
    for (const auto& message : messages) {
        if (!message.response_items.empty()) {
            for (const auto& item : message.response_items) {
                if (item.value("type", std::string{}) == "function_call") {
                    const auto id = string_field(item, "call_id");
                    calls[id] = id;
                }
                input.push_back(item);
            }
        } else if (message.role == "tool") {
            input.push_back({{"type", "function_call_output"},
                             {"call_id", calls.at(message.tool_call_id)},
                             {"output", message.content}});
        } else {
            if (!message.content.empty())
                input.push_back({{"role", message.role == "system" ? "developer" : message.role},
                                 {"content", message.content}});
            for (const auto& call : message.tool_calls) {
                const auto id = "call_context_" + std::to_string(input.size());
                calls[call.id] = id;
                input.push_back({{"type", "function_call"}, {"call_id", id},
                                 {"name", call.name}, {"arguments", call.arguments}});
            }
        }
    }
    return input;
}

}  // namespace

OpenAIResponsesModelClient::OpenAIResponsesModelClient(ModelConfig config, Records records)
    : ModelClient(std::move(config), std::move(records)) {
    if (config_.api_key.find_first_not_of(" \t\r\n") == std::string::npos)
        throw std::invalid_argument("OpenAI API 密钥不能为空。");
    if (config_.thinking_budget && *config_.thinking_budget >= 0)
        throw std::invalid_argument("Responses 后端不支持独立思考长度上限，请设置 thinking_budget=-1 或使用思考档位。");
}

std::string OpenAIResponsesModelClient::request_url() const {
    return config_.base_url + "/responses";
}

Json OpenAIResponsesModelClient::make_request(
    const std::vector<Message>& messages, const std::vector<ToolDefinition>& tools,
    int max_output_tokens) const {
    Json document{{"model", config_.name}, {"input", input_items(messages)},
                  {"stream", true},
                  {"store", false}, {"truncation", "disabled"},
                  {"include", Json::array({"reasoning.encrypted_content"})}};
    if (max_output_tokens > 0) document["max_output_tokens"] = max_output_tokens;
    if (!config_.reasoning_effort.empty())
        document["reasoning"] = {{"effort", config_.reasoning_effort == "off"
            ? "none" : config_.reasoning_effort}};
    if (!tools.empty()) {
        document["tools"] = Json::array();
        for (const auto& tool : tools)
            document["tools"].push_back({{"type", "function"}, {"name", tool.name},
                {"description", tool.description}, {"parameters", Json::parse(tool.parameters)},
                {"strict", false}});
        document["tool_choice"] = "auto";
    } else {
        document["tool_choice"] = "none";
    }
    return document;
}

ModelReply OpenAIResponsesModelClient::parse_response(const Json& response) const {
    if (!response.is_object())
        throw std::runtime_error("Responses 响应不是有效 JSON 对象。");
    ModelReply result;
    usage(response, result);
    const auto status = string_field(response, "status");
    const auto incomplete = response.value("incomplete_details", Json{});
    if (status == "incomplete" && incomplete.is_object() &&
        incomplete.value("reason", std::string{}) == "max_output_tokens") {
        result.truncated = true;
        return result;
    }
    if (status != "completed")
        throw std::runtime_error("Responses 未完成本轮回复：" + status + "。");
    const auto& output = response.at("output");
    if (!output.is_array())
        throw std::runtime_error("Responses output 必须是数组。");
    std::set<std::string> calls;
    for (const auto& item : output) {
        const auto type = string_field(item, "type");
        if (type == "function_call") {
            const auto id = string_field(item, "call_id");
            if (!calls.insert(id).second)
                throw std::runtime_error("Responses 同批工具调用编号重复。");
            result.tool_calls.push_back(
                {id, string_field(item, "name"), item.at("arguments").get<std::string>()});
        } else if (type == "message") {
            if (item.at("role") != "assistant" || !item.at("content").is_array())
                throw std::runtime_error("Responses 消息身份或内容无效。");
            for (const auto& content : item["content"]) {
                const auto content_type = string_field(content, "type");
                if (content_type == "refusal")
                    throw std::runtime_error("模型拒绝提供本轮回复。");
                if (content_type != "output_text")
                    throw std::runtime_error("Responses 返回了不支持的消息内容。");
                if (item.value("phase", std::string{}) != "commentary")
                    result.text += content.at("text").get<std::string>();
            }
        } else if (type != "reasoning") {
            throw std::runtime_error("Responses 返回了未接入的输出类型：" + type + "。");
        }
    }
    if (result.tool_calls.empty() &&
        result.text.find_first_not_of(" \t\r\n") == std::string::npos)
        throw std::runtime_error("Responses 返回了空回复。");
    result.response_items = output;
    return result;
}

CompactionReply OpenAIResponsesModelClient::compact(
    const std::vector<Message>& messages, const std::string& fixed_context,
    const std::string& summary_instructions,
    const std::vector<ToolDefinition>&,
    int max_output_tokens, Json context,
    std::shared_ptr<RequestControl> control) const {
    Json document{{"model", config_.name}, {"input", input_items(messages)}};
    auto instructions = summary_instructions;
    if (!fixed_context.empty()) {
        instructions += "\n\n只读固定背景（不属于待压缩历史，不要重复到摘要）：\n" + fixed_context;
    }
    // 原生 compact 接口没有 max_output_tokens 参数，只接受压缩目标指令。
    if (max_output_tokens > 0) {
        if (!instructions.empty()) instructions += "\n\n";
        instructions += "请精简压缩后的历史，目标不超过 " +
            std::to_string(max_output_tokens) +
            " tokens；合并已有摘要，不重复保留资料或固定背景，只保留继续任务必需的信息。";
    }
    if (!instructions.empty()) document["instructions"] = std::move(instructions);
    CompactionReply result;
    perform(document, config_.base_url + "/responses/compact", std::move(context),
            [&](const Json& response, std::chrono::milliseconds elapsed) {
        const auto& output = response.at("output");
        if (!output.is_array() || output.empty())
            throw std::runtime_error("OpenAI 返回了空压缩结果，原上下文保留。");
        bool compacted = false;
        std::set<std::string> pending;
        for (const auto& item : output) {
            const auto type = string_field(item, "type");
            if (type == "compaction") {
                string_field(item, "encrypted_content");
                compacted = true;
            } else if (type == "function_call") {
                if (!pending.insert(string_field(item, "call_id")).second)
                    throw std::runtime_error("OpenAI 压缩结果有重复的工具调用。");
            } else if (type == "function_call_output") {
                if (pending.erase(string_field(item, "call_id")) != 1)
                    throw std::runtime_error("OpenAI 压缩结果有未配对的工具结果。");
            } else if (type != "message" && type != "reasoning") {
                throw std::runtime_error("OpenAI 压缩结果包含未接入的协议类型。");
            }
        }
        if (!compacted || !pending.empty())
            throw std::runtime_error("OpenAI 压缩结果缺少压缩项或工具配对，原上下文保留。");
        Message message{"assistant", {}};
        message.response_items = output;
        result.messages.push_back(std::move(message));
        usage(response, result.usage);
        result.usage.elapsed = elapsed;
    }, std::move(control));
    return result;
}

}  // namespace coctrpg::ai
