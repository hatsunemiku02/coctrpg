#pragma once

#include <string>

namespace coctrpg::console {

enum class InputStatus { waiting, line, ended };

// 平台文件只负责限时读取输入；调度与命令处理共用一套实现。
class Input {
public:
    InputStatus read(std::string& line, int timeout_ms);

private:
    std::string buffer_;
    bool ended_ = false;
};

}  // namespace coctrpg::console
