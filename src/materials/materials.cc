#include "coctrpg/materials.h"

#include <algorithm>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace coctrpg {
namespace {

std::string trim(const std::string& text) {
    const auto begin = text.find_first_not_of(" \t\r\n");
    return begin == std::string::npos ? std::string{} :
           text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
}

std::string lowercase(std::string text) {
    for (auto& c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

std::string excerpt(const std::string& text) {
    std::size_t end = std::min<std::size_t>(text.size(), 1800);
    // 不把 UTF-8 字符截成半个；截取内容仍是原文的连续前缀。
    while (end < text.size() && end > 0 &&
           (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) {
        --end;
    }
    return text.substr(0, end);
}

}  // namespace

Materials::Materials(MaterialAuthorization& authorization)
    : authorization_(authorization) {}

void Materials::load(const std::string& actor, RuleSource source) {
    if (!authorization_.allows_load(actor)) {
        throw std::runtime_error("没有加载规则资料的权限。");
    }
    if (trim(source.name).empty() || source.name.size() > 256 ||
        trim(source.text).empty() || source.text.size() > 8 * 1024 * 1024) {
        throw std::invalid_argument("规则资料需要非空来源和正文，单文件不超过 8 MiB。");
    }
    std::vector<RuleExcerpt> parsed;
    std::istringstream stream(source.text);
    std::string line;
    std::string chapter;
    std::vector<std::string> headings;
    RuleExcerpt passage;
    bool heading_only = false;
    std::size_t number = 0;
    const auto flush = [&] {
        if (!passage.text.empty()) {
            parsed.push_back(std::move(passage));
            passage = {};
        }
        heading_only = false;
    };
    while (std::getline(stream, line)) {
        ++number;
        const auto stripped = trim(line);
        const auto hashes = stripped.find_first_not_of('#');
        const bool heading = !stripped.empty() && stripped.front() == '#' &&
                             hashes != std::string::npos && hashes <= 6 &&
                             stripped[hashes] == ' ';
        if (stripped.empty() && heading_only) {
            passage.text += '\n' + line;
            passage.last_line = number;
            continue;  // 标题后的空行不把标题与实际正文拆成两个命中。
        }
        if (stripped.empty() || heading || passage.text.size() + line.size() > 1800) {
            flush();
        }
        if (stripped.empty()) {
            continue;
        }
        if (heading) {
            headings.resize(hashes);
            headings.back() = trim(stripped.substr(hashes));
            chapter.clear();
            for (const auto& title : headings) {
                if (!title.empty()) {
                    chapter += (chapter.empty() ? "" : " / ") + title;
                }
            }
        }
        if (passage.text.empty()) {
            passage.source = source.name;
            passage.chapter = chapter;
            passage.first_line = number;
        } else {
            passage.text += '\n';
        }
        passage.text += line;
        passage.last_line = number;
        heading_only = heading;
    }
    flush();
    // 解析成功后才替换同名来源，失败不会破坏旧资料。
    auto next = passages_;
    next.erase(std::remove_if(next.begin(), next.end(), [&](const RuleExcerpt& p) {
        return p.source == source.name;
    }), next.end());
    next.insert(next.end(), std::make_move_iterator(parsed.begin()),
                std::make_move_iterator(parsed.end()));
    passages_.swap(next);
}

std::vector<std::string> Materials::sources() const {
    std::vector<std::string> result;
    for (const auto& passage : passages_) {
        if (std::find(result.begin(), result.end(), passage.source) == result.end()) {
            result.push_back(passage.source);
        }
    }
    return result;
}

std::vector<RuleExcerpt> Materials::search(const std::string& query, int limit) const {
    if (trim(query).empty() || query.size() > 256 || limit < 1 || limit > 5) {
        throw std::invalid_argument("检索词需为 1～256 字节，结果数量需为 1～5。");
    }
    std::istringstream words(lowercase(query));
    std::vector<std::string> terms;
    std::string word;
    while (words >> word) {
        if (std::find(terms.begin(), terms.end(), word) == terms.end()) {
            terms.push_back(word);
        }
    }
    std::vector<std::pair<int, std::size_t>> matches;
    for (std::size_t i = 0; i < passages_.size(); ++i) {
        const auto text = lowercase(passages_[i].text);
        const auto heading = lowercase(passages_[i].chapter);
        int score = 0;
        for (const auto& term : terms) {
            score += text.find(term) != std::string::npos ? 1 : 0;
            score += heading.find(term) != std::string::npos ? 3 : 0;
        }
        if (score > 0) {
            matches.emplace_back(score, i);
        }
    }
    std::stable_sort(matches.begin(), matches.end(), [](const auto& a, const auto& b) {
        return a.first > b.first;
    });
    std::vector<RuleExcerpt> result;
    for (const auto& match : matches) {
        if (result.size() == static_cast<std::size_t>(limit)) {
            break;
        }
        auto passage = passages_[match.second];
        // 长单行在命中处附近截取，以免命中词在被裁掉的尾部。
        if (passage.text.size() > 1800) {
            const auto folded = lowercase(passage.text);
            auto hit = std::string::npos;
            for (const auto& term : terms) {
                hit = std::min(hit, folded.find(term));
            }
            auto begin = hit == std::string::npos || hit < 300 ? 0 : hit - 300;
            while (begin > 0 &&
                   (static_cast<unsigned char>(passage.text[begin]) & 0xc0) == 0x80) {
                --begin;
            }
            passage.text = excerpt(passage.text.substr(begin));
            passage.truncated = true;
        }
        result.push_back(std::move(passage));
    }
    return result;
}

}  // namespace coctrpg
