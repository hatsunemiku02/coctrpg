#pragma once

#include <string>

namespace coctrpg::ai {

// 以 UTF-8 句末标点/换行为界；句尾引号和未完成的小数等待后续字节。
class SentenceBuffer {
public:
    void append(const std::string& text) { text_ += text; }
    const std::string& pending() const { return text_; }
    std::string take(bool final = false) {
        std::size_t end = 0;
        auto quotes = quotes_;
        auto ascii_quote = ascii_quote_;
        const auto quote = [&](const std::string& c) {
            if (c == "“" || c == "‘" || c == "「" || c == "『") ++quotes;
            else if (c == "”" || c == "’" || c == "」" || c == "』") {
                if (quotes > 0) --quotes;
            } else if (c == "\"") ascii_quote = !ascii_quote;
        };
        for (std::size_t i = 0; i < text_.size();) {
            const auto c = character(i);
            const auto next = i + c.size();
            quote(c);
            if (terminal(c) && !(c == "." && i > 0 && text_[i - 1] >= '0' &&
                text_[i - 1] <= '9' && next < text_.size() &&
                text_[next] >= '0' && text_[next] <= '9')) {
                end = next;
                while (end < text_.size()) {
                    const auto after = character(end);
                    if (!terminal(after) && after != "”" && after != "’" &&
                        after != "\"" && after != ")" && after != "）" &&
                        after != "」" && after != "』") break;
                    quote(after);
                    end += after.size();
                }
                if (end == text_.size() && !final && c != "\n" &&
                    (quotes > 0 || ascii_quote ||
                     (c == "." && i > 0 && text_[i - 1] >= '0' && text_[i - 1] <= '9') ||
                     (c == "…" && end == next))) return {};
                break;
            }
            i = next;
        }
        if (!end && final) end = text_.size();
        auto sentence = text_.substr(0, end);
        text_.erase(0, end);
        if (end) { quotes_ = quotes; ascii_quote_ = ascii_quote; }
        return sentence;
    }
private:
    std::string character(std::size_t at) const {
        const auto byte = static_cast<unsigned char>(text_[at]);
        const auto size = byte < 0x80 ? 1 : byte < 0xe0 ? 2 : byte < 0xf0 ? 3 : 4;
        return text_.substr(at, size);
    }
    static bool terminal(const std::string& c) {
        return c == "。" || c == "？" || c == "！" || c == "!" ||
               c == "?" || c == "." || c == "…" || c == "\n";
    }
    std::string text_;
    int quotes_ = 0;
    bool ascii_quote_ = false;
};

}  // namespace coctrpg::ai
