#pragma once

#include "coctrpg/record.h"

#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace coctrpg {

struct DiceRequest {
    int count = 1;
    int sides = 100;
    int modifier = 0;
};

struct DiceResult {
    std::vector<int> rolls;
    std::int64_t total = 0;
};

class DiceAuthorization {
public:
    virtual ~DiceAuthorization() = default;
    virtual bool allows_roll(const std::string& actor) const = 0;
};

class DiceRoller {
public:
    explicit DiceRoller(DiceAuthorization& authorization, Records records = {});
    DiceResult roll(const std::string& actor, DiceRequest request);

private:
    DiceAuthorization& authorization_;
    Records records_;
    std::mt19937 random_;
};

}  // namespace coctrpg
