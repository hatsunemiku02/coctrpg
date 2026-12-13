#include "input.h"

#include <windows.h>

#include <iostream>
#include <stdexcept>

namespace coctrpg::console {

Input::~Input() {
    if (status_visible_) clear();
}

InputStatus Input::read(std::string& line, int timeout_ms, const std::string& prompt) {
    prompt_ = prompt;
    if (!active_) {
        if (status_visible_) clear();
        CONSOLE_SCREEN_BUFFER_INFO screen{};
        const bool interactive = GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &screen);
        start_row_ = interactive ? screen.dwCursorPosition.Y : -1;
        start_column_ = screen.dwCursorPosition.X;
        rendered_prompt_ = (interactive ? status_ : std::string{}) + prompt_;
        std::cout << rendered_prompt_ << std::flush;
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

void Input::clear() {
    const auto handle = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO screen{};
    if ((active_ || status_visible_) && start_row_ >= 0 &&
        GetConsoleScreenBufferInfo(handle, &screen)) {
        const COORD start{static_cast<SHORT>(start_column_), static_cast<SHORT>(start_row_)};
        const DWORD length = (screen.dwCursorPosition.Y - start.Y + 1) * screen.dwSize.X - start.X;
        DWORD written = 0;
        FillConsoleOutputCharacterW(handle, L' ', length, start, &written);
        FillConsoleOutputAttribute(handle, screen.wAttributes, length, start, &written);
        SetConsoleCursorPosition(handle, start);
    } else if (active_) {
        std::cout << '\n';
    }
    status_visible_ = false;
}

void Input::print(const std::string& text, bool error) {
    if (text.empty()) return;
    const bool redraw_status = status_visible_;
    clear();
    (error ? std::cerr : std::cout) << text << std::flush;
    CONSOLE_SCREEN_BUFFER_INFO screen{};
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &screen)) {
        start_row_ = screen.dwCursorPosition.Y;
        start_column_ = screen.dwCursorPosition.X;
    }
    if (active_) {
        std::cout << rendered_prompt_ << buffer_ << std::flush;
    } else if (redraw_status) {
        std::cout << status_ << std::flush;
        status_visible_ = true;
    }
}

void Input::status(const std::string& text, const std::string& label) {
    if (text == status_) return;
    CONSOLE_SCREEN_BUFFER_INFO screen{};
    if (!GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &screen)) {
        const auto& description = label.empty() ? text : label;
        if (description != status_label_ && !description.empty()) print(description + '\n');
        status_label_ = description;
        status_ = text;
        return;
    }
    clear();
    status_ = text;
    rendered_prompt_ = status_ + prompt_;
    if (!active_) {
        GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &screen);
        start_row_ = screen.dwCursorPosition.Y;
        start_column_ = screen.dwCursorPosition.X;
    }
    if (active_) {
        std::cout << rendered_prompt_ << buffer_ << std::flush;
    } else if (!text.empty()) {
        std::cout << text << std::flush;
        status_visible_ = true;
    }
}

}  // namespace coctrpg::console
