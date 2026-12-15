#include "ai/model/protocol/chat_completion_stream.h"

#include <stdexcept>
#include <utility>

namespace coctrpg::ai {
namespace {
using Json = nlohmann::json;

void append_field(Json& target, const Json& source, const char* field) {
    if (!source.contains(field) || source.at(field).is_null()) return;
    if (!source.at(field).is_string())
        throw std::runtime_error("模型流式字段必须是字符串。");
    target[field] = target.value(field, std::string{}) + source.at(field).get<std::string>();
}
}

ChatCompletionStream::ChatCompletionStream(std::function<void(const Json&)> activity,
                                         bool responses)
    : activity_(std::move(activity)),
      response_({{"choices", Json::array({{{"index", 0},
          {"message", {{"role", "assistant"}, {"content", ""}, {"reasoning", ""}}},
          {"finish_reason", nullptr}}})}}), responses_(responses) {}

void ChatCompletionStream::append(const char* data, std::size_t size) {
    if (json_) return;
    pending_.append(data, size);
    std::size_t begin = 0;
    for (auto end = pending_.find('\n'); end != std::string::npos;
         end = pending_.find('\n', begin)) {
        line(pending_.substr(begin, end - begin));
        begin = end + 1;
        if (json_) break;
    }
    pending_.erase(0, begin);
}

void ChatCompletionStream::line(std::string text) {
    if (!text.empty() && text.back() == '\r') text.pop_back();
    if (!seen_) {
        const auto first = text.find_first_not_of(" \t");
        if (first != std::string::npos && (text[first] == '{' || text[first] == '[')) {
            json_ = true;  // HTTP errors and older endpoints may return plain JSON.
            return;
        }
    }
    if (text.empty()) {
        event();
    } else if (text.rfind("data:", 0) == 0) {
        seen_ = true;
        auto value = text.substr(5);
        if (!value.empty() && value.front() == ' ') value.erase(0, 1);
        if (!data_.empty()) data_ += '\n';
        data_ += value;
    } // SSE comments, event names, IDs and retry hints carry no model data.
}

void ChatCompletionStream::activity(const std::string& phase, const Json& details) {
    if (phase == phase_ && details.empty()) return;
    phase_ = phase;
    auto event = details;
    event["phase"] = phase;
    activity_(event);
}

void ChatCompletionStream::event() {
    if (data_.empty()) return;
    auto payload = std::move(data_);
    data_.clear();
    if (done_) throw std::runtime_error("模型流式结束后仍返回数据。");
    if (payload == "[DONE]") {
        done_ = true;
        return;
    }
    const auto chunk = Json::parse(payload);
    if (!chunk.is_object()) throw std::runtime_error("模型流式事件必须是对象。");
    if (responses_) {
        const auto type = chunk.value("type", std::string{});
        if (type == "response.output_item.added") {
            const auto& item = chunk.at("item");
            phases_[item.at("id").get<std::string>()] = item.value("phase", std::string{});
            if (item.value("type", std::string{}) == "function_call") activity("preparing_tool");
            if (item.value("type", std::string{}) == "reasoning") activity("thinking");
        } else if (type == "response.output_text.delta") {
            if (phases_.at(chunk.at("item_id").get<std::string>()) != "commentary")
                activity("writing", {{"text_delta", chunk.at("delta")}});
        } else if (type == "response.completed" || type == "response.incomplete" ||
                   type == "response.failed") {
            response_ = chunk.at("response");
            done_ = finished_ = true;
        } else if (type == "error") {
            response_["error"] = chunk;
            done_ = finished_ = true;
        }
        return;
    }
    if (chunk.contains("error")) {
        response_["error"] = chunk.at("error");
        return;
    }
    for (const auto* field : {"id", "model", "created", "system_fingerprint", "timings"})
        if (chunk.contains(field)) response_[field] = chunk.at(field);
    if (chunk.contains("usage") && chunk.at("usage").is_object())
        response_["usage"] = chunk.at("usage");
    if (chunk.contains("progress") && chunk.at("progress").is_object()) {
        const auto& progress = chunk.at("progress");
        if (progress.contains("phase") && progress.at("phase").is_string())
            activity(progress.at("phase").get<std::string>(), progress);
    }
    if (!chunk.contains("choices")) return;
    if (!chunk.at("choices").is_array())
        throw std::runtime_error("模型流式 choices 必须是数组。");
    auto& choice = response_["choices"][0];
    auto& message = choice["message"];
    for (const auto& value : chunk.at("choices")) {
        if (!value.is_object() || !value.contains("index") ||
            !value.at("index").is_number_integer())
            throw std::runtime_error("模型流式 choice 缺少有效 index。");
        if (value.at("index") != 0) continue;
        if (value.contains("finish_reason") && !value.at("finish_reason").is_null()) {
            if (!value.at("finish_reason").is_string())
                throw std::runtime_error("模型流式 finish_reason 必须是字符串。");
            choice["finish_reason"] = value.at("finish_reason");
            finished_ = true;
        }
        if (!value.contains("delta")) continue;
        const auto& delta = value.at("delta");
        if (!delta.is_object()) throw std::runtime_error("模型流式 delta 必须是对象。");
        if (finished_ && delta.empty()) continue;
        for (const auto* field : {"reasoning", "reasoning_content", "content"}) {
            append_field(message, delta, field);
            if (delta.contains(field) && delta.at(field).is_string() &&
                !delta.at(field).get_ref<const std::string&>().empty())
                activity(std::string(field) == "content" ? "writing" : "thinking",
                    std::string(field) == "content" ? Json{{"text_delta", delta.at(field)}}
                                                    : Json::object());
        }
        if (!delta.contains("tool_calls") || delta.at("tool_calls").is_null()) continue;
        if (!delta.at("tool_calls").is_array())
            throw std::runtime_error("模型流式 tool_calls 必须是数组。");
        if (delta.at("tool_calls").empty()) continue;
        for (const auto& call : delta.at("tool_calls")) {
            if (!call.is_object() || !call.contains("index") ||
                !call.at("index").is_number_integer() ||
                call.at("index") < 0 || call.at("index") > 1024)
                throw std::runtime_error("模型流式工具缺少有效 index。");
            auto& tool = tools_[call.at("index").get<int>()];
            if (tool.is_null()) tool = {{"id", ""}, {"type", "function"},
                                        {"function", {{"name", ""}, {"arguments", ""}}}};
            append_field(tool, call, "id");
            if (call.contains("type")) tool["type"] = call.at("type");
            if (call.contains("function")) {
                if (!call.at("function").is_object())
                    throw std::runtime_error("模型流式 function 必须是对象。");
                append_field(tool["function"], call.at("function"), "name");
                append_field(tool["function"], call.at("function"), "arguments");
            }
        }
        activity("preparing_tool");
    }
}

ChatCompletionStream::Json ChatCompletionStream::snapshot() const {
    auto result = response_;
    if (!responses_ && !tools_.empty()) {
        auto& calls = result["choices"][0]["message"]["tool_calls"] = Json::array();
        for (const auto& tool : tools_) calls.push_back(tool.second);
    }
    return result;
}

ChatCompletionStream::Json ChatCompletionStream::finish() {
    if (!pending_.empty()) line(std::move(pending_));
    event();
    if (!seen_) return Json::value_t::discarded;
    if (!response_.contains("error") && (!done_ || !finished_))
        throw std::runtime_error("模型流式回复未完整结束，已保留日志，未执行工具。");
    return snapshot();
}

}  // namespace coctrpg::ai
