#include "coctrpg/game/retrieval_approvals.h"

#include <stdexcept>

namespace coctrpg {
RetrievalApprovals::RetrievalApprovals(const std::string& admin_id, Chat& chat)
    : admin_id_(admin_id), chat_(chat) {}

void RetrievalApprovals::require_admin(const std::string& actor) const {
    if (actor != admin_id_ || !chat_.participant(actor).active ||
        chat_.participant(actor).type != ParticipantType::human)
        throw std::runtime_error("只有当前真人管理员可以处理检索审批。");
}

std::optional<bool> RetrievalApprovals::request(const ToolContext& context,
        const ToolCall& call, const nlohmann::json& preview) {
    chat_.require_access(context.actor, ChatOperation::read, context.group);
    chat_.require_access(context.actor, ChatOperation::write, context.group);
    const Turn turn{context.actor, context.group, context.turn};
    if (rejected_.count(turn)) return false;
    const auto scope = preview.at("scope").get<std::string>();
    const auto section = scope == "full" ? "" : preview.at("section_id").get<std::string>();
    if (grants_[turn].count({scope, section, preview.at("revision").get<std::uint64_t>()})) return true;
    for (const auto& item : requests_) {
        const auto& r = item.second;
        if (Turn{r.context.actor, r.context.group, r.context.turn} == turn && r.call.id == call.id) {
            if (r.call.name != call.name || r.call.arguments != call.arguments || r.preview != preview)
                throw std::invalid_argument("审批请求参数发生变化。");
            return r.decision;
        }
    }
    const auto id = next_id_++;
    requests_.emplace(id, Request{context, call, preview, std::nullopt});
    record(chat_.records(), "retrieval_approval_requested",
           {{"id", id}, {"actor", context.actor}, {"group", context.group},
            {"turn", context.turn}, {"call_id", call.id}, {"preview", preview}});
    return std::nullopt;
}

nlohmann::json RetrievalApprovals::pending(const std::string& actor) const {
    require_admin(actor);
    auto result = nlohmann::json::array();
    for (const auto& item : requests_) {
        const auto& r = item.second;
        if (!r.decision)
            result.push_back({{"id", item.first}, {"actor", r.context.actor},
                {"group", r.context.group}, {"preview", r.preview}});
    }
    return result;
}

void RetrievalApprovals::decide(const std::string& actor, std::uint64_t id, bool approved) {
    require_admin(actor);
    auto found = requests_.find(id);
    if (found == requests_.end() || found->second.decision)
        throw std::invalid_argument("审批不存在或已经处理。");
    auto& r = found->second;
    chat_.require_access(r.context.actor, ChatOperation::read, r.context.group);
    chat_.require_access(r.context.actor, ChatOperation::write, r.context.group);
    r.decision = approved;
    const Turn turn{r.context.actor, r.context.group, r.context.turn};
    if (approved) {
        const auto scope = r.preview.at("scope").get<std::string>();
        grants_[turn].insert({scope, scope == "full" ? "" :
                                    r.preview.at("section_id").get<std::string>(),
                             r.preview.at("revision").get<std::uint64_t>()});
    } else {
        rejected_.insert(turn);
        for (auto& item : requests_) {
            auto& other = item.second;
            if (Turn{other.context.actor, other.context.group, other.context.turn} == turn)
                other.decision = false;
        }
    }
    record(chat_.records(), "retrieval_approval_decided",
           {{"id", id}, {"admin", actor}, {"approved", approved},
            {"actor", r.context.actor}, {"group", r.context.group}, {"turn", r.context.turn}});
}

void RetrievalApprovals::cancel(const ToolContext& context) {
    const Turn turn{context.actor, context.group, context.turn};
    for (auto i = requests_.begin(); i != requests_.end();) {
        if (Turn{i->second.context.actor, i->second.context.group, i->second.context.turn} == turn)
            i = requests_.erase(i);
        else ++i;
    }
    grants_.erase(turn);
    rejected_.erase(turn);
}
}  // namespace coctrpg
