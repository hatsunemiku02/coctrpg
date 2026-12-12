#include "coctrpg/materials.h"

#include <algorithm>
#include <iterator>
#include <set>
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

std::string excerpt(const std::string& text) {
    std::size_t end = std::min<std::size_t>(text.size(), 1800);
    // 不把 UTF-8 字符截成半个；截取内容仍是原文的连续前缀。
    while (end < text.size() && end > 0 &&
           (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) {
        --end;
    }
    return text.substr(0, end);
}

std::vector<RuleExcerpt> parse(const RuleSource& source) {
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
    return parsed;
}

}  // namespace

Materials::Materials(MaterialAuthorization& authorization,
                     std::unique_ptr<MaterialRetriever> retriever, Records records, std::string kind)
    : authorization_(authorization), retriever_(std::move(retriever)),
      records_(std::move(records)), kind_(std::move(kind)) {
    if (!retriever_) {
        throw std::invalid_argument("规则检索后端不能为空。");
    }
    retriever_->replace({});  // 构造注入的后端与空资料保持一致。
}

void Materials::load(const std::string& actor, std::vector<RuleSource> sources) {
    if (!authorization_.allows_load(actor)) {
        throw std::runtime_error("没有加载规则资料的权限。");
    }
    if (sources.empty()) {
        return;
    }
    std::set<std::string> names;
    for (const auto& source : sources) {
        if (trim(source.name).empty() || source.name.size() > 256 ||
            trim(source.text).empty() || source.text.size() > 8 * 1024 * 1024) {
            throw std::invalid_argument("规则资料需要非空来源和正文，单文件不超过 8 MiB。");
        }
        if (!names.insert(source.name).second) {
            throw std::invalid_argument("同一批规则资料的来源不能重名：" + source.name);
        }
    }
    auto next = passages_;
    next.erase(std::remove_if(next.begin(), next.end(), [&](const RuleExcerpt& p) {
        return names.count(p.source) != 0;
    }), next.end());
    for (const auto& source : sources) {
        auto parsed = parse(source);
        next.insert(next.end(), std::make_move_iterator(parsed.begin()),
                    std::make_move_iterator(parsed.end()));
    }
    // 先更新索引；后端失败时旧原文不变，成功后的交换不会抛异常。
    retriever_->replace(next);
    passages_.swap(next);
    nlohmann::json loaded = nlohmann::json::array();
    for (const auto& source : sources) loaded.push_back({{"source", source.name}, {"text", source.text}});
    record(records_, "materials_loaded", {{"actor", actor}, {"kind", kind_}, {"sources", loaded}});
}

std::vector<std::string> Materials::sources(const std::string& actor) const {
    if (!authorization_.allows_read(actor)) {
        throw std::runtime_error("没有读取资料的权限。");
    }
    std::vector<std::string> result;
    for (const auto& passage : passages_) {
        if (std::find(result.begin(), result.end(), passage.source) == result.end()) {
            result.push_back(passage.source);
        }
    }
    return result;
}

std::vector<RuleExcerpt> Materials::search(const std::string& actor,
                                         const std::string& query, int limit) const {
    record(records_, "retrieval_requested", {{"actor", actor}, {"kind", kind_},
           {"query", query}, {"limit", limit}});
    try {
    if (!authorization_.allows_read(actor)) {
        throw std::runtime_error("没有读取资料的权限。");
    }
    if (trim(query).empty() || query.size() > 256 || limit < 1 || limit > 5) {
        throw std::invalid_argument("检索词需为 1～256 字节，结果数量需为 1～5。");
    }
    const auto matches = retriever_->search(query, limit);
    if (matches.size() > static_cast<std::size_t>(limit)) {
        throw std::runtime_error("规则检索后端返回的命中数量超过上限。");
    }
    std::vector<RuleExcerpt> result;
    std::vector<std::size_t> seen;
    for (const auto& match : matches) {
        if (match.passage_index >= passages_.size() ||
            std::find(seen.begin(), seen.end(), match.passage_index) != seen.end()) {
            throw std::runtime_error("规则检索后端返回了越界或重复的段落下标。");
        }
        seen.push_back(match.passage_index);
        auto passage = passages_[match.passage_index];
        if (match.match_offset &&
            (*match.match_offset >= passage.text.size() ||
             (static_cast<unsigned char>(passage.text[*match.match_offset]) & 0xc0) == 0x80)) {
            throw std::runtime_error("规则检索后端返回了无效的 UTF-8 命中位置。");
        }
        // 长单行在命中处附近截取，以免命中词在被裁掉的尾部。
        if (passage.text.size() > 1800) {
            const auto hit = match.match_offset.value_or(0);
            auto begin = hit < 300 ? 0 : hit - 300;
            while (begin > 0 &&
                   (static_cast<unsigned char>(passage.text[begin]) & 0xc0) == 0x80) {
                --begin;
            }
            passage.text = excerpt(passage.text.substr(begin));
            passage.truncated = true;
        }
        result.push_back(std::move(passage));
    }
    nlohmann::json excerpts = nlohmann::json::array();
    for (const auto& p : result) {
        excerpts.push_back({{"source", p.source}, {"chapter", p.chapter},
            {"first_line", p.first_line}, {"last_line", p.last_line},
            {"text", p.text}, {"truncated", p.truncated}});
    }
    record(records_, "retrieval_result", {{"actor", actor}, {"kind", kind_},
           {"query", query}, {"excerpts", excerpts}, {"ok", true}});
    return result;
    } catch (const std::exception& error) {
        record(records_, "retrieval_result", {{"actor", actor}, {"kind", kind_},
               {"query", query}, {"ok", false}, {"error", error.what()}});
        throw;
    }
}

}  // namespace coctrpg
