#include "coctrpg/combat_tracker.h"

#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace coctrpg {

CombatTracker::CombatTracker(CombatAuthorization& authorization,
                             const CharacterManager& characters)
    : authorization_(authorization), characters_(characters) {}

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
    return *combat_;
}

void CombatTracker::stop(const std::string& actor) {
    require_access(actor);
    if (!combat_) {
        throw std::invalid_argument("没有正在进行的战斗。");
    }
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

}  // namespace coctrpg
