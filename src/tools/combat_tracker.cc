#include "coctrpg/combat_tracker.h"
#include "state.h"

#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace coctrpg {

CombatTracker::CombatTracker(CombatAuthorization& authorization,
                             const CharacterManager& characters, Records records)
    : authorization_(authorization), characters_(characters), records_(std::move(records)) {}

CombatState CombatTracker::start(const std::string& actor,
                                 std::vector<std::string> order) {
    require_access(actor);
    if (combat_) {
        throw std::invalid_argument("已有正在进行的战斗。");
    }
    if (order.empty()) {
        throw std::invalid_argument("战斗顺序不能为空。");
    }
    std::set<std::string> unique;
    for (const auto& id : order) {
        characters_.read(actor, id);
        if (!unique.insert(id).second) {
            throw std::invalid_argument("战斗角色重复：" + id);
        }
    }
    combat_ = CombatState{std::move(order), 0, 1};
    record(records_, "combat_started", {{"actor", actor}, {"state", *combat_}});
    return *combat_;
}

CombatState CombatTracker::next(const std::string& actor) {
    require_access(actor);
    if (!combat_) {
        throw std::invalid_argument("没有正在进行的战斗。");
    }
    if (combat_->turn + 1 == combat_->order.size()) {
        if (combat_->round == std::numeric_limits<std::uint64_t>::max()) {
            throw std::overflow_error("战斗轮次已用尽。");
        }
        combat_->turn = 0;
        ++combat_->round;
    } else {
        ++combat_->turn;
    }
    record(records_, "combat_advanced", {{"actor", actor}, {"state", *combat_}});
    return *combat_;
}

void CombatTracker::stop(const std::string& actor) {
    require_access(actor);
    if (!combat_) {
        throw std::invalid_argument("没有正在进行的战斗。");
    }
    record(records_, "combat_stopped", {{"actor", actor}, {"state", *combat_}});
    combat_.reset();
}

std::optional<CombatState> CombatTracker::read(const std::string& actor) const {
    require_access(actor);
    return combat_;
}

void CombatTracker::require_access(const std::string& actor) const {
    if (!authorization_.allows_manage(actor)) {
        throw std::runtime_error("没有执行此操作的权限。");
    }
    if (combat_) {
        for (const auto& id : combat_->order) {
            characters_.read(actor, id);
        }
    }
}

nlohmann::json CombatTracker::save_state() const {
    return combat_ ? nlohmann::json(*combat_) : nlohmann::json{};
}
void CombatTracker::restore_state(const std::string& actor, const nlohmann::json& value) {
    combat_.reset();
    if (value.is_null()) return;
    auto saved = value.get<CombatState>();
    state::require(saved.turn < saved.order.size() && saved.round > 0);
    start(actor, saved.order);
    combat_ = std::move(saved);
}

}  // namespace coctrpg
