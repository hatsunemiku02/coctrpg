#pragma once

#include "coctrpg/character_manager.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace coctrpg {

struct CombatState {
    std::vector<std::string> order;
    std::size_t turn = 0;
    std::uint64_t round = 1;
};

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(CombatState, order, turn, round)

class CombatAuthorization {
public:
    virtual ~CombatAuthorization() = default;
    virtual bool allows_manage(const std::string& actor) const = 0;
};

class CombatTracker {
public:
    CombatTracker(CombatAuthorization& authorization, const CharacterManager& characters,
                  Records records = {});
    nlohmann::json save_state() const;
    void restore_state(const std::string& actor, const nlohmann::json& state);

    CombatState start(const std::string& actor, std::vector<std::string> order);
    CombatState next(const std::string& actor);
    void stop(const std::string& actor);
    std::optional<CombatState> read(const std::string& actor) const;

private:
    void require_access(const std::string& actor) const;

    CombatAuthorization& authorization_;
    const CharacterManager& characters_;
    Records records_;
    std::optional<CombatState> combat_;
};

}  // namespace coctrpg
