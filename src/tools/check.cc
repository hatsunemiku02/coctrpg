#include "coctrpg/check.h"

#include <stdexcept>

namespace coctrpg {

CheckResult evaluate_check(int value, int roll, const std::string& difficulty) {
    if (value < 0 || roll < 1 || roll > 100) {
        throw std::invalid_argument("检定数值须为非负整数，D100 骰点须为 1 至 100。");
    }
    CheckResult result;
    if (difficulty == "普通") {
        result.target_value = value;
    } else if (difficulty == "困难") {
        result.target_value = value / 2;
    } else if (difficulty == "极难") {
        result.target_value = value / 5;
    } else {
        throw std::invalid_argument("检定难度须为普通、困难或极难。");
    }
    if (roll == 1) {
        result.conclusion = "大成功";
        result.passed = true;
    } else if (roll == 100 || (value < 50 && roll >= 96)) {
        result.conclusion = "大失败";
    } else {
        if (roll <= value / 5) {
            result.conclusion = "极难成功";
        } else if (roll <= value / 2) {
            result.conclusion = "困难成功";
        } else if (roll <= value) {
            result.conclusion = "普通成功";
        } else {
            result.conclusion = "失败";
        }
        result.passed = roll <= result.target_value;
    }
    return result;
}

}  // namespace coctrpg
