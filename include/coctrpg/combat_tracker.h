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

class CombatAuthorization {
public:
    virtual ~CombatAuthorization() = default;
    virtual bool allows_manage(const std::string& actor) const = 0;
};

class CombatTracker {
public:
    CombatTracker(CombatAuthorization& authorization, const CharacterManager& characters);

    CombatState start(const std::string& actor, std::vector<std::string> order);
    CombatState next(const std::string& actor);
    void stop(const std::string& actor);
    std::optional<CombatState> read(const std::string& actor) const;

private:
    void require_access(const std::string& actor) const;

    CombatAuthorization& authorization_;
    const CharacterManager& characters_;
    std::optional<CombatState> combat_;
};

}  // namespace coctrpg
