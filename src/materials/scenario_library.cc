#include "coctrpg/scenario_library.h"
#include "materials/query_terms.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace coctrpg {
namespace {
using Json = nlohmann::json;

std::string trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    return first == std::string::npos ? "" :
        text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

std::string normalized(std::string text) {
    for (auto& c : text) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    for (const auto* punctuation : {" ", "\t", "\r", "\n", "、", "，", "。", "·",
                                   "∥", "◇", "【", "】", "：", ":", "-", "#", "（", "）"}) {
        for (std::size_t p; (p = text.find(punctuation)) != std::string::npos;)
            text.erase(p, std::char_traits<char>::length(punctuation));
    }
    return text;
}

std::size_t characters(const std::string& text) {
    return std::count_if(text.begin(), text.end(),
        [](unsigned char c) { return (c & 0xc0) != 0x80; });
}

std::string section_text(const ScenarioSection& section) {
    std::string text;
    for (const auto& p : section.parts)
        text += (text.empty() || p.continuation ? "" : "\n\n") + p.excerpt.text;
    return text;
}

bool sentence_end(const std::string& text) {
    for (const auto* ending : {"。", "！", "？", "：", "；", ".", "!", "?", "”", "）"}) {
        const auto n = std::char_traits<char>::length(ending);
        if (text.size() >= n && text.compare(text.size() - n, n, ending) == 0) return true;
    }
    return false;
}

std::string file_text(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    std::ostringstream text;
    if (!input || !(text << input.rdbuf()) || input.bad())
        throw std::runtime_error("无法读取剧本文件：" + path.string());
    return text.str();
}

std::vector<ScenarioSection> parse(const std::vector<RuleSource>& sources) {
    std::vector<ScenarioSection> result;
    std::map<int, std::string> headings;
    std::set<std::string> names;
    ScenarioPart part;
    const auto flush = [&] {
        if (!part.excerpt.text.empty()) {
            result.back().parts.push_back(std::move(part));
            part = {};
        }
    };
    for (const auto& source : sources) {
        if (trim(source.name).empty() || source.name.size() > 256 ||
            trim(source.text).empty() || source.text.size() > 8 * 1024 * 1024)
            throw std::invalid_argument("剧本来源和正文须非空，单文件不超过 8 MiB。");
        if (!names.insert(source.name).second) throw std::invalid_argument("剧本来源不能重名。");
        std::istringstream input(source.text);
        std::string line;
        std::size_t number = 0;
        std::size_t pdf_page = 0;
        bool generated = false, first_content = true;
        while (std::getline(input, line)) {
            ++number;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto text = trim(line);
            if (number == 1 && text.rfind("# ", 0) == 0 &&
                text.find("PDF 第") != std::string::npos) {
                generated = true;
                const auto page_start = text.find("PDF 第") + std::string("PDF 第").size();
                std::istringstream page(text.substr(page_start));
                page >> pdf_page;
                continue;
            }
            if (generated && number <= 5 &&
                ((text.rfind("作者：", 0) == 0 && text.find("原件：") != std::string::npos) ||
                 text.rfind("原文按段落整理", 0) == 0))
                continue;
            const auto hashes = text.find_first_not_of('#');
            const bool heading = !text.empty() && text.front() == '#' &&
                hashes != std::string::npos && hashes <= 6 && text[hashes] == ' ';
            if (heading && normalized(text.substr(hashes)) == "正文") continue;
            if (text.empty()) {
                flush();
                continue;
            }
            if (heading) {
                flush();
                const int level = static_cast<int>(hashes);
                headings.erase(headings.lower_bound(level), headings.end());
                headings[level] = trim(text.substr(hashes));
                auto chapter = headings.find(2);
                result.push_back({"s" + std::to_string(result.size() + 1),
                    headings[level], chapter == headings.end() ? headings.begin()->second :
                                                               chapter->second,
                    level, {}});
            }
            if (result.empty())
                result.push_back({"s1", "剧本开头", "剧本开头", 0, {}});
            if (part.excerpt.text.empty()) {
                part.excerpt = {source.name, result.back().chapter, number, number, line};
                part.pdf_page = pdf_page;
                if (first_content && !heading && !result.back().parts.empty())
                    part.continuation = !sentence_end(result.back().parts.back().excerpt.text);
            } else {
                part.excerpt.text += '\n' + line;
                part.excerpt.last_line = number;
            }
            first_content = false;
        }
        flush();
    }
    return result;
}

Json part_json(const ScenarioPart& p) {
    const auto& e = p.excerpt;
    return {{"source", e.source}, {"chapter", e.chapter}, {"first_line", e.first_line},
            {"last_line", e.last_line}, {"text", e.text}, {"continuation", p.continuation},
            {"pdf_page", p.pdf_page}};
}
}  // namespace

ScenarioLibrary::ScenarioLibrary(MaterialAuthorization& authorization,
        std::unique_ptr<MaterialRetriever> retriever, Records records)
    : authorization_(authorization), retriever_(std::move(retriever)), records_(std::move(records)) {
    if (!retriever_) throw std::invalid_argument("剧本检索后端不能为空。");
    retriever_->replace({});
}

void ScenarioLibrary::require_read(const std::string& actor) const {
    if (!authorization_.allows_read(actor)) throw std::runtime_error("没有读取剧本的权限。");
}

void ScenarioLibrary::replace(std::vector<ScenarioSection> sections) {
    std::vector<RuleExcerpt> passages;
    std::set<std::string> ids;
    for (const auto& s : sections) {
        if (s.id.empty() || trim(s.title).empty() || trim(s.chapter).empty() ||
            s.level < 0 || s.level > 6 || !ids.insert(s.id).second)
            throw std::invalid_argument("剧本小节字段无效或编号重复。");
        RuleExcerpt passage;
        passage.chapter = s.title + " / " + s.chapter;
        for (const auto& p : s.parts) {
            const auto& e = p.excerpt;
            if (trim(e.source).empty() || e.first_line == 0 || e.last_line < e.first_line ||
                e.text.empty() || e.text.size() > 8 * 1024 * 1024)
                throw std::invalid_argument("剧本原文或出处无效。");
        }
        passage.text = section_text(s);
        passages.push_back(std::move(passage));
    }
    retriever_->replace(passages);
    sections_.swap(sections);
    ++revision_;
}

void ScenarioLibrary::load(const std::string& actor, const std::vector<RuleSource>& sources) {
    if (!authorization_.allows_load(actor)) throw std::runtime_error("没有导入剧本的权限。");
    replace(parse(sources));
    record(records_, "scenario_prepared", {{"actor", actor}, {"sources", sources.size()},
                                         {"sections", sections_.size()}});
}

void ScenarioLibrary::load_file(const std::string& actor, const std::filesystem::path& path) {
    if (!authorization_.allows_load(actor)) throw std::runtime_error("没有导入剧本的权限。");
    if (path.extension() == ".json") {
        const auto data = Json::parse(file_text(path));
        if (data.at("format") == "coctrpg.scenario.sources") {
            std::vector<RuleSource> sources;
            for (const auto& s : data.at("sources"))
                sources.push_back({s.at("name"), s.at("text")});
            load(actor, sources);
            return;
        }
        if (data.at("format") != "coctrpg.scenario" || data.at("version") != 1 ||
            !data.at("sections").is_array())
            throw std::invalid_argument("不是有效的剧本资料库。");
        std::vector<ScenarioSection> sections;
        for (const auto& s : data.at("sections")) {
            ScenarioSection section{s.at("id"), s.at("title"), s.at("chapter"), s.at("level"), {}};
            for (const auto& p : s.at("parts"))
                section.parts.push_back({{p.at("source"), p.at("chapter"), p.at("first_line"),
                    p.at("last_line"), p.at("text")}, p.value("continuation", false),
                    p.value("pdf_page", std::size_t{0})});
            sections.push_back(std::move(section));
        }
        replace(std::move(sections));
        record(records_, "scenario_library_loaded", {{"actor", actor}, {"file", path.string()},
                                                    {"sections", sections_.size()}});
        return;
    }
    std::vector<std::filesystem::path> files;
    if (std::filesystem::is_directory(path)) {
        for (const auto& e : std::filesystem::recursive_directory_iterator(path))
            if (e.is_regular_file() &&
                (e.path().extension() == ".md" || e.path().extension() == ".txt"))
                files.push_back(e.path());
        std::sort(files.begin(), files.end());
    } else {
        if (path.extension() != ".md" && path.extension() != ".txt")
            throw std::invalid_argument("请导入 Markdown/txt 或资料库；PDF 使用 scripts/scenario-tool.py。");
        files.push_back(path);
    }
    if (files.empty()) throw std::invalid_argument("剧本目录没有 Markdown/txt。");
    std::vector<RuleSource> sources;
    for (const auto& file : files)
        sources.push_back({std::filesystem::is_directory(path) ?
            std::filesystem::relative(file, path).generic_string() : file.filename().string(),
            file_text(file)});
    load(actor, sources);
}

Json ScenarioLibrary::save(const std::string& actor) const {
    if (!authorization_.allows_load(actor)) throw std::runtime_error("没有导出剧本的权限。");
    Json data{{"format", "coctrpg.scenario"}, {"version", 1}, {"sections", Json::array()}};
    for (const auto& s : sections_) {
        Json parts = Json::array();
        for (const auto& p : s.parts) parts.push_back(part_json(p));
        data["sections"].push_back({{"id", s.id}, {"title", s.title}, {"chapter", s.chapter},
                                   {"level", s.level}, {"parts", parts}});
    }
    return data;
}

std::vector<std::string> ScenarioLibrary::sources(const std::string& actor) const {
    require_read(actor);
    std::vector<std::string> result;
    for (const auto& s : sections_) for (const auto& p : s.parts)
        if (std::find(result.begin(), result.end(), p.excerpt.source) == result.end())
            result.push_back(p.excerpt.source);
    return result;
}

Json ScenarioLibrary::directory(const std::string& actor) const {
    require_read(actor);
    Json result = Json::array();
    for (const auto& s : sections_)
        result.push_back({{"id", s.id}, {"title", s.title}, {"chapter", s.chapter}});
    return result;
}

std::string ScenarioLibrary::context(const std::string& actor) const {
    if (!authorization_.allows_read(actor)) return {};
    Json entries = Json::array();
    std::size_t total = 0;
    for (const auto& s : sections_) {
        if (s.level > 2) continue;
        ++total;
        if (entries.size() < 32)
            entries.push_back({{"section_id", s.id}, {"title", s.title}, {"chapter", s.chapter}});
    }
    return Json{{"sections", entries}, {"truncated", total > entries.size()}}.dump();
}

std::vector<std::size_t> ScenarioLibrary::select(const std::string& id,
                                                const std::string& scope) const {
    std::vector<std::size_t> result;
    const auto found = std::find_if(sections_.begin(), sections_.end(),
        [&](const auto& s) { return s.id == id; });
    if (scope != "full" && found == sections_.end()) throw std::invalid_argument("剧本小节不存在。");
    const auto index = static_cast<std::size_t>(found - sections_.begin());
    if (scope == "section") result.push_back(index);
    else if (scope == "neighbors") {
        for (auto i = index == 0 ? 0 : index - 1; i < std::min(sections_.size(), index + 2); ++i)
            result.push_back(i);
    } else if (scope == "chapter" || scope == "full") {
        for (std::size_t i = 0; i < sections_.size(); ++i)
            if (scope == "full" || sections_[i].chapter == found->chapter) result.push_back(i);
    } else throw std::invalid_argument("读取范围须为 section/neighbors/chapter/full。");
    return result;
}

Json ScenarioLibrary::window(const std::vector<std::size_t>& selected,
                            std::size_t offset, std::size_t max_bytes) const {
    if (max_bytes < 256 || max_bytes > 12000) throw std::invalid_argument("正文窗口须为 256～12000 字节。");
    std::size_t total = 0, chars = 0, next = offset, used = 0, sent_chars = 0;
    bool exhausted = false;
    Json excerpts = Json::array();
    for (const auto index : selected) for (const auto& p : sections_[index].parts) {
        const auto& e = p.excerpt;
        total += total && !p.continuation ? 2 : 0;
        const auto start = total;
        total += e.text.size();
        chars += characters(e.text);
        if (total <= offset || used >= max_bytes || exhausted) continue;
        const auto begin = offset > start ? offset - start : 0;
        if (begin < e.text.size() &&
            (static_cast<unsigned char>(e.text[begin]) & 0xc0) == 0x80)
            throw std::invalid_argument("续读位置必须位于 UTF-8 字符边界。");
        // 能完整放进一个窗口的段落，留到下一窗口，不切成两半。
        if (used && e.text.size() - begin <= max_bytes &&
            e.text.size() - begin > max_bytes - used) {
            exhausted = true;
            continue;
        }
        auto end = std::min(e.text.size(), begin + max_bytes - used);
        while (end < e.text.size() && end > begin &&
               (static_cast<unsigned char>(e.text[end]) & 0xc0) == 0x80) --end;
        if (end == begin) { exhausted = true; continue; }
        auto value = part_json(p);
        value["section_id"] = sections_[index].id;
        value["text"] = e.text.substr(begin, end - begin);
        value["first_line"] = e.first_line + std::count(e.text.begin(), e.text.begin() + begin, '\n');
        value["last_line"] = value["first_line"].get<std::size_t>() +
            std::count(e.text.begin() + begin, e.text.begin() + end, '\n');
        value["truncated"] = begin != 0 || end != e.text.size();
        excerpts.push_back(std::move(value));
        used += end - begin;
        sent_chars += characters(e.text.substr(begin, end - begin));
        next = start + end;
        if (end < e.text.size()) exhausted = true;
    }
    if (offset > total) throw std::invalid_argument("续读位置超过正文长度。");
    return {{"excerpts", excerpts}, {"offset", offset}, {"next_offset", next},
            {"truncated", next < total}, {"total_bytes", total}, {"total_chars", chars},
            {"sent_bytes", used}, {"sent_chars", sent_chars}, {"starts_at_beginning", offset == 0}};
}

Json ScenarioLibrary::read(const std::string& actor, const std::string& id,
                          const std::string& scope, std::size_t offset,
                          std::size_t max_bytes) const {
    require_read(actor);
    const auto selected = select(id, scope);
    auto result = window(selected, offset, max_bytes);
    result["scope"] = scope;
    result["section_id"] = id;
    result["revision"] = revision_;
    result["range"] = Json::array();
    if (scope == "full") result["range"].push_back("完整剧本");
    else if (scope == "chapter") result["range"].push_back(sections_[selected.front()].chapter);
    else for (const auto i : selected) result["range"].push_back(sections_[i].title);
    return result;
}

Json ScenarioLibrary::search(const std::string& actor, const std::string& query, int limit) const {
    require_read(actor);
    if (trim(query).empty() || query.size() > 256 || limit < 1 || limit > 5)
        throw std::invalid_argument("查询须为 1～256 字节，结果数量须为 1～5 个小节。");
    record(records_, "retrieval_requested", {{"actor", actor}, {"kind", "scenario"},
                                           {"query", query}, {"limit", limit}});
    std::vector<std::pair<int, std::size_t>> title_hits;
    const auto terms = materials::query_terms(query);
    for (std::size_t i = 0; i < sections_.size(); ++i) {
        const auto title = normalized(sections_[i].title);
        int score = 0;
        for (const auto& word : terms) {
            const auto term = normalized(word);
            if (!term.empty() && title.find(term) != std::string::npos)
                score += title == term ? 2 : 1;
        }
        if (score) title_hits.push_back({score, i});
    }
    std::stable_sort(title_hits.begin(), title_hits.end(),
        [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::size_t> hits;
    std::map<std::size_t, std::size_t> offsets;
    for (const auto& hit : title_hits) hits.push_back(hit.second);
    for (const auto& hit : retriever_->search(query, limit)) {
        if (hit.passage_index >= sections_.size()) throw std::runtime_error("剧本检索下标越界。");
        if (std::find(hits.begin(), hits.end(), hit.passage_index) == hits.end())
            hits.push_back(hit.passage_index);
        offsets[hit.passage_index] = hit.match_offset.value_or(0);
    }
    // 两字中文、标点差异或精确正文词的兜底，不依赖 trigram 分词。
    if (hits.size() < static_cast<std::size_t>(limit)) {
        for (std::size_t i = 0; i < sections_.size(); ++i) {
            if (std::find(hits.begin(), hits.end(), i) != hits.end()) continue;
            for (const auto& term : terms) {
                const auto offset = section_text(sections_[i]).find(term);
                if (offset != std::string::npos) {
                    hits.push_back(i);
                    offsets[i] = offset;
                    break;
                }
            }
        }
    }
    Json result{{"sources", sources(actor)}, {"sections", Json::array()}, {"excerpts", Json::array()}};
    for (const auto index : hits) {
        if (result["sections"].size() >= static_cast<std::size_t>(limit)) break;
        const auto budget = std::min<std::size_t>(6000, 12000 / limit);
        std::size_t begin = 0;
        if (std::none_of(title_hits.begin(), title_hits.end(),
                        [&](const auto& hit) { return hit.second == index; }) &&
            offsets[index] > budget / 2) {
            const auto text = section_text(sections_[index]);
            begin = offsets[index] - 300;
            while (begin > 0 && begin < text.size() &&
                   (static_cast<unsigned char>(text[begin]) & 0xc0) == 0x80) --begin;
        }
        auto section = window({index}, begin, budget);
        section["section_id"] = sections_[index].id;
        section["title"] = sections_[index].title;
        section["chapter"] = sections_[index].chapter;
        for (auto& p : section["excerpts"]) result["excerpts"].push_back(p);
        section.erase("excerpts");
        result["sections"].push_back(std::move(section));
    }
    record(records_, "retrieval_result", {{"actor", actor}, {"kind", "scenario"},
        {"query", query}, {"ok", true}, {"sections", result["sections"]},
        {"excerpts", result["excerpts"]}});
    return result;
}
}  // namespace coctrpg
