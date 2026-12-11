#include "input.h"

#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <stdexcept>

namespace coctrpg::console {

InputStatus Input::read(std::string& line, int timeout_ms) {
    auto newline = buffer_.find('\n');
    if (newline == std::string::npos && !ended_) {
        pollfd descriptor{STDIN_FILENO, POLLIN, 0};
        const auto ready = ::poll(&descriptor, 1, timeout_ms);
        if (ready < 0 && errno != EINTR) {
            throw std::runtime_error("无法等待终端输入。");
        }
        if (ready > 0) {
            char bytes[4096];
            const auto count = ::read(STDIN_FILENO, bytes, sizeof(bytes));
            if (count > 0) {
                buffer_.append(bytes, static_cast<std::size_t>(count));
            } else if (count == 0) {
                ended_ = true;
            } else if (errno != EINTR) {
                throw std::runtime_error("无法读取终端输入。");
            }
        }
        newline = buffer_.find('\n');
    }
    if (newline != std::string::npos) {
        line = buffer_.substr(0, newline);
        buffer_.erase(0, newline + 1);
        return InputStatus::line;
    }
    if (ended_ && !buffer_.empty()) {
        line = std::move(buffer_);
        buffer_.clear();
        return InputStatus::line;
    }
    return ended_ ? InputStatus::ended : InputStatus::waiting;
}

}  // namespace coctrpg::console
