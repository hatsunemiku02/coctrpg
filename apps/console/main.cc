#include "coctrpg/session.h"

#include <iostream>

int main() {
    [[maybe_unused]] coctrpg::Session session;

    std::cout << "CoC TRPG 控制台骨架已启动。\n"
              << "当前尚未接入模型、资料检索、骰点与存档功能。\n";
    return 0;
}
