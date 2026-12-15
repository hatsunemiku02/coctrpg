#include "ai/agent/native/native_publication.h"

#include <algorithm>
#include <stdexcept>

namespace coctrpg::ai::native {

void Publication::begin_request() {
    request_text.clear();
    request_published.clear();
    publication_index.reset();
}

void Publication::append_delta(const std::string& delta) {
    request_text += delta;
    sentences.append(delta);
}

void Publication::accept(std::size_t index) {
    publication_index = index;
    visible[index] = request_published;
}

void Publication::append_text(const std::string& text) {
    if (text.empty()) return;
    // 流式部分已经发布；非流式后端和旧暂停存档仍逐句补发。
    if (text.compare(0, request_text.size(), request_text) != 0)
        throw std::runtime_error("模型流式正文与最终回复不一致，已发布内容保留。");
    sentences.append(text.substr(request_text.size()));
    request_text = text;
}

void Publication::failed_request(std::vector<Message>& protocol, const Records& records, const std::string& reason) {
    record(records, "response_discarded", {{"text", sentences.pending()}, {"reason", reason}});
    sentences = SentenceBuffer{};
    if (!publication_index && !request_published.empty()) {
        protocol.push_back({"assistant", request_published});
        publication_index = protocol.size() - 1;
        visible[*publication_index] = request_published;
    }
}

bool Publication::publish(const AgentHost& chat, GroupId group,
                          const Records& records, ModelReply& result, bool final) {
    auto& buffer = legacy.empty() ? sentences : legacy.front().second;
    auto available = buffer;
    final = final || !legacy.empty();
    if (available.take(final).empty()) return false;
    const auto now = std::chrono::steady_clock::now();
    if (now < next_sentence) return true;
    const auto sentence = buffer.take(final);
    if (legacy.empty()) {
        request_published += sentence;
        if (publication_index) visible[*publication_index] = request_published;
    } else {
        visible[legacy.front().first] += sentence;
        if (buffer.pending().empty()) legacy.erase(legacy.begin());
    }
    const auto first = sentence.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return true;
    const auto last = sentence.find_last_not_of(" \t\r\n");
    const auto text = sentence.substr(first, last - first + 1);
    const auto message = chat.send_message(group, text);
    ids.insert(message.id);
    if (!result.text.empty()) result.text += '\n';
    result.text += text;
    record(records, "response_sentence", {{"message_id", message.id}, {"text", text},
        {"sentence", ids.size()}});
    next_sentence = now + std::chrono::milliseconds(650);
    return true;
}

std::string Publication::interrupt(std::vector<Message>& protocol) {
    std::string discarded = publication_index ? std::string{} : sentences.pending();
    for (std::size_t i = 0; i < protocol.size(); ++i) {
        auto& message = protocol[i];
        if (message.role != "assistant") continue;
        const auto shown = visible.find(i);
        const auto text = shown == visible.end() ? std::string{} : shown->second;
        if (text != message.content) {
            discarded += message.content.substr(std::min(text.size(), message.content.size()));
            message.content = text;
            message.reasoning.clear();
            message.response_items = nlohmann::json::array();
        }
    }
    // 尚在流式接收的正文没有完整 assistant 工具协议，只保留实际发布部分。
    if (!publication_index && !request_published.empty())
        protocol.push_back({"assistant", request_published});
    return discarded;
}

void Publication::erase_prefix(std::size_t count) {
    std::map<std::size_t, std::string> retained;
    for (auto& item : visible)
        if (item.first >= count) retained.emplace(item.first - count, std::move(item.second));
    visible.swap(retained);
    legacy.erase(std::remove_if(legacy.begin(), legacy.end(),
        [&](const auto& item) { return item.first < count; }), legacy.end());
    for (auto& item : legacy) item.first -= count;
    if (publication_index) {
        if (*publication_index < count) publication_index.reset();
        else *publication_index -= count;
    }
}

}  // namespace coctrpg::ai::native
