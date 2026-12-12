#include "coctrpg/dice_roller.h"

#include <stdexcept>

namespace coctrpg {

DiceRoller::DiceRoller(DiceAuthorization& authorization, Records records)
    : authorization_(authorization), records_(std::move(records)), random_(std::random_device{}()) {}

DiceResult DiceRoller::roll(const std::string& actor, DiceRequest request) {
    if (!authorization_.allows_roll(actor)) {
        throw std::runtime_error("没有执行此操作的权限。");
    }
    if (request.count < 1 || request.count > 1000 || request.sides < 1) {
        throw std::invalid_argument("骰子数量须为 1 至 1000，面数须为正整数。");
    }
    std::uniform_int_distribution<int> distribution(1, request.sides);
    DiceResult result;
    result.total = request.modifier;
    result.rolls.reserve(static_cast<std::size_t>(request.count));
    for (int index = 0; index < request.count; ++index) {
        const auto roll = distribution(random_);
        result.rolls.push_back(roll);
        result.total += roll;
    }
    record(records_, "dice_rolled", {{"actor", actor}, {"count", request.count},
           {"sides", request.sides}, {"modifier", request.modifier},
           {"rolls", result.rolls}, {"total", result.total}});
    return result;
}

}  // namespace coctrpg
