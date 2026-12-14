#include "coctrpg/progress.h"

#include <nlohmann/json.hpp>

#include <stdexcept>
#include <utility>

namespace coctrpg {
namespace {

using Json = nlohmann::json;

const std::vector<std::string> kinds{"location", "clue", "npc", "event", "pending"};
const std::vector<std::string> visibilities{"public", "group", "keeper"};

Json encode(const ProgressFact& fact) {
    return {{"id", fact.id}, {"kind", kinds.at(static_cast<std::size_t>(fact.kind))},
            {"text", fact.text},
            {"visibility", visibilities.at(static_cast<std::size_t>(fact.visibility))},
            {"group", fact.group}};
}

std::size_t index(const std::vector<std::string>& options, const std::string& value) {
    for (std::size_t i = 0; i < options.size(); ++i) {
        if (options[i] == value) {
            return i;
        }
    }
    throw std::invalid_argument("未知进度类型或可见范围。");
}

ProgressFact decode(const Json& json) {
    if (!json.is_object() || json.size() != 5 ||
        !json.contains("id") || !json["id"].is_string() ||
        !json.contains("kind") || !json["kind"].is_string() ||
        !json.contains("text") || !json["text"].is_string() ||
        !json.contains("visibility") || !json["visibility"].is_string() ||
        !json.contains("group") || !json["group"].is_number_integer() ||
        json["group"] < 0) {
        throw std::invalid_argument("进度记录字段无效。");
    }
    return {json["id"].get<std::string>(),
            static_cast<ProgressKind>(index(kinds, json["kind"].get<std::string>())),
            json["text"].get<std::string>(),
            static_cast<ProgressVisibility>(
                index(visibilities, json["visibility"].get<std::string>())),
            json["group"].get<GroupId>()};
}

}  // namespace

Progress::Progress(ProgressAuthorization& authorization, Records records)
    : authorization_(authorization), records_(std::move(records)) {}

void Progress::require_access(const std::string& actor, ProgressOperation operation,
                              ProgressVisibility visibility, GroupId group) const {
    if (!authorization_.allows(actor, operation, visibility, group)) {
        throw std::runtime_error("没有访问此跑团进度的权限。");
    }
}

void Progress::validate(const std::map<std::string, ProgressFact>& facts) const {
    std::size_t bytes = 0;
    for (const auto& entry : facts) {
        const auto& fact = entry.second;
        if (fact.id.find_first_not_of(" \t\r\n") == std::string::npos ||
            fact.text.find_first_not_of(" \t\r\n") == std::string::npos ||
            fact.id.size() > 128 || fact.text.size() > 2048 ||
            static_cast<std::size_t>(fact.kind) >= kinds.size() ||
            static_cast<std::size_t>(fact.visibility) >= visibilities.size() ||
            ((fact.visibility == ProgressVisibility::group) != (fact.group != 0))) {
            throw std::invalid_argument(
                "进度需要非空 ID 和正文（最多 128/2048 字节）；仅 group 范围使用非零群 ID。");
        }
        bytes += fact.id.size() + fact.text.size();
    }
    if (facts.size() > 128 || bytes > 32768) {
        throw std::invalid_argument("当前进度超过 128 条或 32 KiB，请合并已完成事件。");
    }
}

std::vector<ProgressFact> Progress::read(const std::string& actor, GroupId group) const {
    require_access(actor, ProgressOperation::read, ProgressVisibility::group, group);
    std::vector<ProgressFact> result;
    for (const auto& entry : facts_) {
        const auto& fact = entry.second;
        if ((fact.visibility != ProgressVisibility::group || fact.group == group) &&
            authorization_.allows(actor, ProgressOperation::read, fact.visibility, fact.group)) {
            result.push_back(fact);
        }
    }
    return result;
}

nlohmann::json Progress::update(const std::string& actor, ProgressFact fact) {
    require_access(actor, ProgressOperation::write, fact.visibility, fact.group);
    const auto found = facts_.find(fact.id);
    if (found != facts_.end()) {
        require_access(actor, ProgressOperation::write, found->second.visibility, found->second.group);
    }
    auto next = facts_;
    const auto id = fact.id;
    next[id] = std::move(fact);
    validate(next);
    const auto before = found == facts_.end() ? Json{} : encode(found->second);
    auto after = encode(next.at(id));
    facts_.swap(next);
    record(records_, "progress_changed",
           {{"actor", actor}, {"id", id}, {"before", before}, {"after", after}});
    return after;
}

void Progress::remove(const std::string& actor, const std::string& id) {
    const auto found = facts_.find(id);
    // 不在错误消息中泄漏记录内容；未知 ID 也必须有写权限。
    require_access(actor, ProgressOperation::write,
                   found == facts_.end() ? ProgressVisibility::public_fact : found->second.visibility,
                   found == facts_.end() ? 0 : found->second.group);
    if (found == facts_.end()) {
        throw std::invalid_argument("进度记录不存在。");
    }
    const auto before = encode(found->second);
    facts_.erase(found);
    record(records_, "progress_changed",
           {{"actor", actor}, {"id", id}, {"before", before}, {"after", nullptr}});
}

std::string Progress::context(const std::string& actor, GroupId group) const {
    Json facts = Json::array();
    for (const auto& fact : read(actor, group)) {
        facts.push_back(encode(fact));
    }
    return facts.dump();
}

std::string Progress::save(const std::string& actor) const {
    require_access(actor, ProgressOperation::save, ProgressVisibility::keeper, 0);
    Json facts = Json::array();
    for (const auto& entry : facts_) {
        facts.push_back(encode(entry.second));
    }
    return Json{{"format", "coctrpg.progress"}, {"version", 1}, {"facts", facts}}.dump(2);
}

void Progress::restore(const std::string& actor, const std::string& json) {
    require_access(actor, ProgressOperation::restore, ProgressVisibility::keeper, 0);
    if (json.size() > 256 * 1024) {
        throw std::invalid_argument("进度存档超过 256 KiB。");
    }
    const auto document = Json::parse(json, nullptr, false);
    if (!document.is_object() || document.size() != 3 ||
        document.value("format", Json{}) != "coctrpg.progress" ||
        !document.contains("version") || !document["version"].is_number_integer() ||
        document.value("version", Json{}) != 1 ||
        !document.contains("facts") || !document["facts"].is_array()) {
        throw std::invalid_argument("不是有效的跑团进度存档。");
    }
    std::map<std::string, ProgressFact> next;
    for (const auto& item : document["facts"]) {
        auto fact = decode(item);
        require_access(actor, ProgressOperation::write, fact.visibility, fact.group);
        const auto id = fact.id;
        if (!next.emplace(id, std::move(fact)).second) {
            throw std::invalid_argument("存档含有重复的进度 ID。");
        }
    }
    validate(next);
    facts_.swap(next);
    record(records_, "progress_restored", {{"actor", actor}, {"state", Json::parse(save(actor))}});
}

}  // namespace coctrpg
