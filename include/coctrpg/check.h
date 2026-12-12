#pragma once

#include <string>

namespace coctrpg {

struct CheckResult {
    int target_value = 0;
    std::string conclusion;
    bool passed = false;
};

// CoC 第七版普通技能/属性检定；难度为普通、困难或极难。
CheckResult evaluate_check(int value, int roll, const std::string& difficulty);

}  // namespace coctrpg
