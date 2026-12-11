#include "input.h"

#include <windows.h>

#include <iostream>
#include <stdexcept>

namespace coctrpg::console {

Input::~Input() = default;

InputStatus Input::read(std::string& line, int timeout_ms, const std::string& prompt) {
    prompt_ = prompt;
    if (!active_) {
        std::cout << prompt_ << std::flush;
        active_ = true;
    }
    const auto handle = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (!GetConsoleMode(handle, &mode)) {
        // 管道输入用 PeekNamedPipe 检查，避免等待模型时阻塞主线程。
        DWORD available = 0;
        if (!PeekNamedPipe(handle, nullptr, 0, nullptr, &available, nullptr)) {
            if (GetLastError() == ERROR_BROKEN_PIPE) {
                ended_ = true;
            } else if (GetFileType(handle) == FILE_TYPE_DISK) {
                available = 4096;
            } else {
                throw std::runtime_error("无法检查终端输入。");
            }
        }
        if (available) {
            char bytes[4096];
            DWORD count = 0;
            if (!ReadFile(handle, bytes, available < sizeof(bytes) ? available : sizeof(bytes),
                          &count, nullptr)) {
                throw std::runtime_error("无法读取终端输入。");
            }
            buffer_.append(bytes, count);
            ended_ = count == 0;
        } else if (!ended_) {
            Sleep(static_cast<DWORD>(timeout_ms));
        }
    } else if (WaitForSingleObject(handle, static_cast<DWORD>(timeout_ms)) == WAIT_OBJECT_0) {
        INPUT_RECORD record;
        DWORD count = 0;
        if (!ReadConsoleInputW(handle, &record, 1, &count)) {
            throw std::runtime_error("无法读取终端输入。");
        }
        if (count && record.EventType == KEY_EVENT && record.Event.KeyEvent.bKeyDown) {
            const auto ch = record.Event.KeyEvent.uChar.UnicodeChar;
            if (ch == L'\r') {
                buffer_ += '\n';
                std::cout << '\n';
            } else if (ch == L'\b') {
                if (!buffer_.empty()) {
                    auto begin = buffer_.size() - 1;
                    while (begin > 0 &&
                           (static_cast<unsigned char>(buffer_[begin]) & 0xc0) == 0x80) {
                        --begin;
                    }
                    buffer_.erase(begin);
                    std::cout << "\b \b" << std::flush;
                }
            } else if (ch == 4 || ch == 26) {
                ended_ = true;
            } else if (ch >= 32) {
                char bytes[4];
                const auto size = WideCharToMultiByte(CP_UTF8, 0, &ch, 1, bytes,
                                                     sizeof(bytes), nullptr, nullptr);
                buffer_.append(bytes, size);
                std::cout.write(bytes, size).flush();
            }
        }
    }
    const auto newline = buffer_.find('\n');
    if (newline != std::string::npos) {
        line = buffer_.substr(0, newline);
        buffer_.erase(0, newline + 1);
        active_ = false;
        return InputStatus::line;
    }
    if (ended_ && !buffer_.empty()) {
        line = std::move(buffer_);
        buffer_.clear();
        active_ = false;
        return InputStatus::line;
    }
    return ended_ ? InputStatus::ended : InputStatus::waiting;
}

void Input::print(const std::string& text, bool error) {
    if (text.empty()) {
        return;
    }
    if (active_) {
        std::cout << '\n';
    }
    (error ? std::cerr : std::cout) << text << std::flush;
    if (active_) {
        std::cout << prompt_ << buffer_ << std::flush;
    }
}

}  // namespace coctrpg::console
