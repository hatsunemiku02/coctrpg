#include "ai/model/ollama/ollama_model_client.h"

#include "ai/model/protocol/chat_completions.h"

#include <utility>
#include <map>
#include <stdexcept>

namespace coctrpg::ai {

OllamaModelClient::OllamaModelClient(ModelConfig config, Records records)
    : ModelClient(std::move(config), std::move(records)) {
    if (config_.reasoning_effort == "medium")
        throw std::invalid_argument("Ollama 思考档位支持 low、high、xhigh 或 off。");
}

std::string OllamaModelClient::request_url() const {
    return config_.base_url + "/chat/completions";
}

nlohmann::json OllamaModelClient::make_request(
    const std::vector<Message>& messages, const std::vector<ToolDefinition>& tools,
    int max_output_tokens) const {
    auto request = chat_completions::request(
        config_, messages, tools, max_output_tokens, "reasoning");
    request["stream"] = true;
    request["stream_options"] = {{"include_usage", true}};
    request["include_progress"] = true;
    return request;
}

ModelReply OllamaModelClient::parse_response(const nlohmann::json& response) const {
    return chat_completions::reply(response, "reasoning");
}

CompactionReply OllamaModelClient::compact(
    const std::vector<Message>& messages, const std::string& fixed_context,
    const std::string& instructions,
    const std::vector<ToolDefinition>& tools,
    int max_output_tokens, nlohmann::json context,
    std::shared_ptr<RequestControl> control) const {
    using Json = nlohmann::json;
    validate_messages(messages);
    Json input = Json::array();
    // 背景辅助理解；它始终由 Agent 单独注入，不属于替换后的历史。
    if (!fixed_context.empty()) {
        input.push_back({{"type", "message"}, {"role", "system"},
                         {"content", fixed_context}});
    }
    // Responses 要求整个请求的 call_id 唯一；旧轮次可以复用模型生成的编号。
    std::map<std::string, std::string> calls;
    for (const auto& message : messages) {
        if (message.role == "tool") {
            input.push_back({{"type", "function_call_output"},
                {"call_id", calls.at(message.tool_call_id)}, {"output", message.content}});
            continue;
        }
        if (!message.reasoning.empty()) {
            input.push_back({{"type", "reasoning"},
                {"summary", Json::array({{{"type", "summary_text"},
                                         {"text", message.reasoning}}})}});
        }
        if (!message.content.empty()) {
            input.push_back({{"type", "message"}, {"role", message.role},
                             {"content", message.content}});
        }
        for (const auto& call : message.tool_calls) {
            const auto prefix = call.name == "ollama_compaction_summary"
                                    ? "call_ollama_compaction_" : "call_context_";
            const auto id = prefix + std::to_string(input.size());
            calls[call.id] = id;
            input.push_back({{"type", "function_call"}, {"call_id", id},
                            {"name", call.name}, {"arguments", call.arguments}});
        }
    }
    Json document{{"model", config_.name}, {"input", std::move(input)},
                  {"summary_only", true}, {"instructions", instructions}};
    if (max_output_tokens > 0) document["max_output_tokens"] = max_output_tokens;
    for (const auto& tool : tools)
        document["tools"].push_back({{"type", "function"}, {"name", tool.name},
            {"description", tool.description}, {"parameters", Json::parse(tool.parameters)}});
    CompactionReply result;
    perform(document, config_.base_url + "/responses/compact", std::move(context),
            [&](const Json& response, std::chrono::milliseconds elapsed) {
        const auto& output = response.at("output");
        if (!output.is_array() || output.size() != 1 || output[0].at("type") != "compaction")
            throw std::runtime_error("Ollama 返回了无效的压缩结果，原上下文保留。");
        const auto payload = Json::parse(output[0].at("encrypted_content").get<std::string>());
        const auto summary = payload.at("summary").get<std::string>();
        if (payload.at("type") != "ollama_compaction" || payload.at("version") != 1 ||
            summary.find_first_not_of(" \t\r\n") == std::string::npos ||
            summary.rfind("Compaction warning:", 0) == 0 ||
            !payload.at("retained").is_array() || !payload.at("retained").empty())
            throw std::runtime_error("Ollama 压缩结果无效或遗漏了原始资料，原上下文保留。");
        const auto id = "call_ollama_compaction_" +
            std::to_string(std::hash<std::string>{}(payload.dump()));
        result.messages.push_back({"assistant", {},
            {{id, "ollama_compaction_summary", R"({"version":1})"}}});
        result.messages.push_back({"tool", summary, {}, id});
        validate_messages(result.messages);
        result.usage.elapsed = elapsed;
        if (response.contains("usage") && response["usage"].is_object()) {
            const auto& usage = response["usage"];
            if (usage.contains("input_tokens") && usage["input_tokens"].is_number_integer() &&
                usage["input_tokens"] >= 0)
                result.usage.prompt_tokens = usage["input_tokens"].get<std::uint64_t>();
            if (usage.contains("output_tokens") && usage["output_tokens"].is_number_integer() &&
                usage["output_tokens"] >= 0)
                result.usage.completion_tokens = usage["output_tokens"].get<std::uint64_t>();
        }
    }, std::move(control));
    return result;
}

}  // namespace coctrpg::ai
