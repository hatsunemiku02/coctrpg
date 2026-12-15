#pragma once

#include "coctrpg/agent_host.h"
#include "coctrpg/model_client.h"
#include "ai/agent/native/sentence_buffer.h"

#include <map>
#include <set>

namespace coctrpg::ai::native {

// 公开正文与协议位置由同一对象维护，失败、打断和压缩均保留已发布部分。
class Publication {
public:
    void begin_request();
    void append_delta(const std::string&);
    void append_text(const std::string&);
    void accept(std::size_t index);
    void discard_pending() { sentences = SentenceBuffer{}; }
    const std::string& pending_text() const { return sentences.pending(); }
    bool has_published() const { return !request_published.empty(); }
    bool has_legacy() const { return !legacy.empty(); }
    const std::set<std::uint64_t>& published_ids() const { return ids; }
    void failed_request(std::vector<Message>&, const Records&, const std::string& reason);
    bool publish(const AgentHost&, GroupId, const Records&, ModelReply&, bool final);
    std::string interrupt(std::vector<Message>&);
    void erase_prefix(std::size_t count);
    nlohmann::json save_state() const;
    void restore_state(const nlohmann::json&, const std::vector<Message>&,
                       std::string& result_text, bool has_calls);

private:
    SentenceBuffer sentences;
    std::vector<std::pair<std::size_t, SentenceBuffer>> legacy;
    std::string request_text;
    std::string request_published;
    std::map<std::size_t, std::string> visible;
    std::optional<std::size_t> publication_index;
    std::set<std::uint64_t> ids;
    std::chrono::steady_clock::time_point next_sentence{};
};

}  // namespace coctrpg::ai::native
