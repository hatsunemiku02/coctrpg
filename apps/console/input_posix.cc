#include "input.h"

#include <histedit.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cerrno>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <iostream>
#include <stdexcept>

namespace coctrpg::console {
namespace {

int wait_input(int timeout_ms) {
    pollfd descriptor{STDIN_FILENO, POLLIN, 0};
    const auto ready = ::poll(&descriptor, 1, timeout_ms);
    if (ready < 0 && errno != EINTR) {
        throw std::runtime_error("无法等待终端输入。");
    }
    return ready;
}

int cursor_row(const std::wstring& text, int columns) {
    int row = 0;
    int column = 0;
    for (const auto ch : text) {
        const auto measured = ::wcwidth(ch);
        const auto width = ch == L'\t' ? 8 - column % 8 : measured < 0 ? 2 : measured;
        if (column + width > columns) {
            ++row;
            column = 0;
        }
        column += width;
        row += column / columns;
        column %= columns;
    }
    return row;
}

}  // namespace

Input::~Input() {
    if (status_visible_) clear();
    if (editor_) {
        el_end(editor_);
    }
}

InputStatus Input::read(std::string& line, int timeout_ms, const std::string& prompt) {
    prompt_ = prompt;
    rendered_prompt_ = status_ + prompt_;
    if (!editor_ && ::isatty(STDIN_FILENO) && ::isatty(STDOUT_FILENO)) {
        std::setlocale(LC_CTYPE, "");
        if (MB_CUR_MAX == 1 && !std::setlocale(LC_CTYPE, "UTF-8")) {
            std::setlocale(LC_CTYPE, "C.UTF-8");
        }
        editor_ = el_init("coctrpg", stdin, stdout, stderr);
        if (!editor_) {
            throw std::runtime_error("无法初始化终端行编辑。");
        }
        el_set(editor_, EL_CLIENTDATA, this);
        el_set(editor_, EL_PROMPT, +[](EditLine* editor) -> const char* {
            Input* input = nullptr;
            el_get(editor, EL_CLIENTDATA, &input);
            return input->rendered_prompt_.c_str();
        });
        el_set(editor_, EL_EDITOR, "emacs");
        el_set(editor_, EL_SIGNAL, 1);
        // 双宽字符跨行插入时重绘文字，避免终端按单个列位插入而拆开字符。
        for (const auto* capability : {"im", "ic", "IC"}) {
            el_set(editor_, EL_SETTC, capability, "", nullptr);
        }
    }
    if (!active_) {
        if (status_visible_) clear();
        if (editor_) {
            el_set(editor_, EL_UNBUFFERED, 1);
        } else {
            std::cout << prompt_ << std::flush;
        }
        active_ = true;
    }
    if (editor_) {
        if (wait_input(timeout_ms) <= 0) {
            return InputStatus::waiting;
        }
        int count = 0;
        errno = 0;
        const auto* text = el_gets(editor_, &count);
        if (!text || count <= 0) {
            if (errno != 0 && errno != EINTR) {
                throw std::runtime_error("无法读取终端输入。");
            }
            return InputStatus::waiting;
        }
        if (text[count - 1] == '\4') {
            ended_ = true;
        } else if (text[count - 1] != '\n') {
            return InputStatus::waiting;
        } else {
            line.assign(text, static_cast<std::size_t>(count - 1));
        }
        el_set(editor_, EL_UNBUFFERED, 0);
        active_ = false;
        return ended_ ? InputStatus::ended : InputStatus::line;
    }

    auto newline = buffer_.find('\n');
    if (newline == std::string::npos && !ended_) {
        if (wait_input(timeout_ms) > 0) {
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
    if (editor_ && active_) {
        winsize size{};
        ::ioctl(STDOUT_FILENO, TIOCGWINSZ, &size);
        const auto* input = el_wline(editor_);
        std::wstring prefix(rendered_prompt_.size(), L'\0');
        const char* bytes = rendered_prompt_.c_str();
        std::mbstate_t state{};
        const auto count = std::mbsrtowcs(prefix.data(), &bytes, prefix.size(), &state);
        if (count == static_cast<std::size_t>(-1)) {
            throw std::runtime_error("终端提示符不是有效的 UTF-8 文字。");
        }
        prefix.resize(count);
        prefix.append(input->buffer, input->cursor);
        const auto row = cursor_row(prefix, size.ws_col ? size.ws_col : 80);
        // 清除当前输入占用的所有行；libedit 保留文字与光标位置，输出后重新绘制。
        std::cout << '\r';
        if (row > 0) {
            std::cout << "\033[" << row << 'A';
        }
        std::cout << "\033[J" << std::flush;
    } else if (status_visible_) {
        std::cout << "\r\033[2K" << std::flush;
        status_visible_ = false;
    }
}

void Input::print(const std::string& text, bool error) {
    if (text.empty()) return;
    const bool redraw_status = status_visible_;
    clear();
    (error ? std::cerr : std::cout) << text << std::flush;
    if (editor_ && active_) {
        el_set(editor_, EL_REFRESH);
        std::fflush(stdout);
    } else {
        active_ = false;
        if (redraw_status) {
            std::cout << status_ << std::flush;
            status_visible_ = true;
        }
    }
}

void Input::status(const std::string& text, const std::string& label) {
    if (text == status_) return;
    if (!::isatty(STDIN_FILENO) || !::isatty(STDOUT_FILENO)) {
        const auto& description = label.empty() ? text : label;
        if (description != status_label_ && !description.empty()) print(description + '\n');
        status_label_ = description;
        status_ = text;
        return;
    }
    clear();
    status_ = text;
    rendered_prompt_ = status_ + prompt_;
    if (editor_ && active_) {
        el_set(editor_, EL_REFRESH);
        std::fflush(stdout);
    } else if (!text.empty()) {
        std::cout << text << std::flush;
        status_visible_ = true;
    }
}

}  // namespace coctrpg::console
