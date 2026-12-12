#pragma once

#include "coctrpg/function_tools.h"

#include <map>
#include <set>
#include <tuple>

namespace coctrpg {

class RetrievalApprovals final : public FunctionApprovals {
public:
    RetrievalApprovals(const std::string& admin_id, Chat& chat);
    std::optional<bool> request(const ToolContext& context, const ToolCall& call,
                                const nlohmann::json& preview) override;
    nlohmann::json pending(const std::string& actor) const;
    void decide(const std::string& actor, std::uint64_t id, bool approved);
    void cancel(const ToolContext& context) override;

private:
    using Turn = std::tuple<std::string, GroupId, std::uint64_t>;
    struct Request {
        ToolContext context;
        ToolCall call;
        nlohmann::json preview;
        std::optional<bool> decision;
    };
    void require_admin(const std::string& actor) const;
    const std::string& admin_id_;
    Chat& chat_;
    std::uint64_t next_id_ = 1;
    std::map<std::uint64_t, Request> requests_;
    std::map<Turn, std::set<std::tuple<std::string, std::string, std::uint64_t>>> grants_;
    std::set<Turn> rejected_;
};
}  // namespace coctrpg
