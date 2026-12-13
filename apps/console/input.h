#pragma once

#include <string>

struct editline;

namespace coctrpg::console {

enum class InputStatus { waiting, line, ended };

// 平台文件负责行编辑和异步输出后的重绘；调度与命令处理共用一套实现。
class Input {
public:
    Input() = default;
    ~Input();
    Input(const Input&) = delete;
    Input& operator=(const Input&) = delete;

    InputStatus read(std::string& line, int timeout_ms, const std::string& prompt);
    void print(const std::string& text, bool error = false);
    // label 用于重定向输出，只在动作变化时打印，不输出动画或逐秒刷新。
    void status(const std::string& text, const std::string& label = {});

private:
    void clear();
    std::string buffer_;
    std::string prompt_;
    std::string rendered_prompt_;
    std::string status_;
    std::string status_label_;
    bool status_visible_ = false;
    int start_row_ = -1;
    int start_column_ = 0;
    bool ended_ = false;
    bool active_ = false;
    editline* editor_ = nullptr;
};

}  // namespace coctrpg::console
