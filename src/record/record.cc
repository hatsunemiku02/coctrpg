#include "coctrpg/record.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>

namespace coctrpg {
namespace {
using Json = nlohmann::json;
thread_local Json context = Json::object();

std::int64_t timestamp() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string utc(std::int64_t micros) {
    const auto seconds = static_cast<std::time_t>(micros / 1000000);
    std::tm time{};
#ifdef _WIN32
    gmtime_s(&time, &seconds);
#else
    gmtime_r(&seconds, &time);
#endif
    std::ostringstream text;
    text << std::put_time(&time, "%Y-%m-%dT%H:%M:%S") << '.'
         << std::setfill('0') << std::setw(6) << micros % 1000000 << 'Z';
    return text.str();
}
}

Recorder::Recorder(const std::filesystem::path& root) {
    std::ostringstream id;
    id << timestamp() << '-' << std::hex << std::random_device{}();
    run_id_ = id.str();
    directory_ = std::filesystem::absolute(root / run_id_);
    if (!std::filesystem::create_directories(directory_)) {
        throw std::runtime_error("无法创建独立日志目录。");
    }
    events_.open(directory_ / "events.jsonl", std::ios::binary);
    conversations_.open(directory_ / "conversations.jsonl", std::ios::binary);
    if (!events_ || !conversations_) {
        throw std::runtime_error("无法打开日志文件。");
    }
    event("run_started", {{"format", "coctrpg.records"}, {"version", 1}});
}

Recorder::Scope::Scope(Json value) : previous_(context) {
    context.update(value);
}
Recorder::Scope::~Scope() { context = std::move(previous_); }

void Recorder::protect(std::string secret) {
    if (secret.empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    // 原始 HTTP/工具参数本身可能是 JSON 字符串，脱敏其转义形式。
    for (int level = 0; level < 4; ++level) {
        if (std::find(secrets_.begin(), secrets_.end(), secret) == secrets_.end()) {
            secrets_.push_back(secret);
        }
        const auto encoded = Json(secret).dump();
        secret = encoded.substr(1, encoded.size() - 2);
    }
}

std::string Recorder::redact_locked(std::string text) const {
    for (const auto& secret : secrets_) {
        for (std::size_t pos = 0; (pos = text.find(secret, pos)) != std::string::npos;) {
            text.replace(pos, secret.size(), "[redacted]");
            pos += 10;
        }
    }
    return text;
}
std::string Recorder::redact(std::string text) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return redact_locked(std::move(text));
}
nlohmann::json Recorder::sanitize_locked(Json value) const {
    if (value.is_string()) return redact_locked(value.get<std::string>());
    if (value.is_array()) {
        for (auto& item : value) item = sanitize_locked(std::move(item));
    } else if (value.is_object()) {
        Json sanitized = Json::object();
        for (auto it = value.begin(); it != value.end(); ++it) {
            sanitized[redact_locked(it.key())] = sanitize_locked(it.value());
        }
        return sanitized;
    }
    return value;
}
nlohmann::json Recorder::sanitize(Json value) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sanitize_locked(std::move(value));
}
bool Recorder::healthy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return healthy_;
}

void Recorder::capture_events(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    capture_events_ = enabled;
    captured_events_.clear();
}

std::vector<nlohmann::json> Recorder::take_events() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Json> events;
    events.swap(captured_events_);
    return events;
}

RecordStamp Recorder::write(std::ofstream& file, const std::string& type, Json data) noexcept {
    RecordStamp stamp;
    try {
        std::lock_guard<std::mutex> lock(mutex_);
        stamp = {run_id_, ++sequence_, timestamp()};
        if (!data.is_object()) data = {{"value", data}};
        Json entry{{"stamp", stamp}, {"timestamp", utc(stamp.timestamp_us)},
                   {"type", type}, {"context", context}, {"data", std::move(data)}};
        entry = sanitize_locked(std::move(entry));
        file << entry.dump(
            -1, ' ', false, Json::error_handler_t::replace) << '\n';
        file.flush();
        if (!file) throw std::runtime_error("日志文件写入失败");
        if (capture_events_ && &file == &events_) captured_events_.push_back(std::move(entry));
    } catch (...) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (healthy_) std::cerr << "日志写入失败：部分记录可能缺失，请检查磁盘和文件权限。\n";
        healthy_ = false;
    }
    return stamp;
}
RecordStamp Recorder::event(const std::string& type, Json data) noexcept {
    return write(events_, type, std::move(data));
}
RecordStamp Recorder::conversation(Json data) noexcept {
    return write(conversations_, "chat_message", std::move(data));
}

std::string record_statistics(const std::filesystem::path& path) {
    std::ifstream file(std::filesystem::is_directory(path) ? path / "events.jsonl" : path);
    if (!file) throw std::runtime_error("无法打开日志。");
    std::set<std::string> started, completed;
    std::uint64_t input = 0, output = 0, cached = 0, reasoning = 0;
    std::uint64_t tools = 0, tool_errors = 0, errors = 0, interrupted = 0, unknown = 0;
    double amount = 0;
    std::uint64_t unpriced = 0, malformed = 0;
    std::map<std::string, double> costs;
    std::string line;
    while (std::getline(file, line)) {
        try {
        const auto entry = Json::parse(line, nullptr, false);
        if (!entry.is_object() || !entry.contains("data") || !entry["data"].is_object()) {
            ++malformed;
            continue;
        }
        const auto& data = entry["data"];
        const auto type = entry.value("type", "");
        const auto id = entry.at("stamp").at("run_id").get<std::string>() + ":" +
                        data.value("request_id", std::string{});
        if (type == "http_started") started.insert(id);
        if (type == "tool_result" && !data.value("deduplicated", false)) {
            ++tools;
            tool_errors += !data.value("ok", false);
        }
        if (type == "http_completed" && completed.insert(id).second) {
            const auto status = data.value("status", "");
            if (status == "interrupted") ++interrupted;
            else if (status != "ok") ++errors;
            const auto usage = data.value("usage", Json{});
            const auto valid_count = [](const Json& value) {
                return value.is_number_integer() && value >= 0;
            };
            const auto* input_field = usage.contains("prompt_tokens") ? "prompt_tokens" : "input_tokens";
            const auto* output_field = usage.contains("completion_tokens") ? "completion_tokens" : "output_tokens";
            if (!usage.is_object() || !usage.contains(input_field) ||
                !usage.contains(output_field) ||
                !valid_count(usage[input_field]) ||
                !valid_count(usage[output_field])) {
                ++unknown;
                continue;
            }
            const auto in = usage[input_field].get<std::uint64_t>();
            const auto out = usage[output_field].get<std::uint64_t>();
            std::uint64_t cache = 0;
            const auto detail = usage.value(
                usage.contains("prompt_tokens_details") ? "prompt_tokens_details" : "input_tokens_details", Json{});
            if (detail.is_object() && detail.contains("cached_tokens") &&
                valid_count(detail["cached_tokens"])) {
                cache = detail["cached_tokens"].get<std::uint64_t>();
            }
            input += in;
            output += out;
            cached += cache;
            const auto output_detail = usage.value(
                usage.contains("completion_tokens_details") ? "completion_tokens_details" : "output_tokens_details", Json{});
            if (output_detail.is_object() && output_detail.contains("reasoning_tokens") &&
                valid_count(output_detail["reasoning_tokens"])) {
                reasoning += output_detail["reasoning_tokens"].get<std::uint64_t>();
            }
            const auto price = data.value("pricing", Json{});
            const auto valid_price = [](const Json& value) {
                return value.is_number() && std::isfinite(value.get<double>()) && value >= 0;
            };
            if (cache > in || !price.is_object() ||
                !price.contains("input_per_million") || !price.contains("output_per_million") ||
                !valid_price(price["input_per_million"]) || !valid_price(price["output_per_million"]) ||
                (cache && (!price.contains("cached_input_per_million") ||
                           !valid_price(price["cached_input_per_million"])))) {
                ++unpriced;
                continue;
            }
            amount = ((in - cache) * price["input_per_million"].get<double>() +
                      out * price["output_per_million"].get<double>() +
                      cache * price.value("cached_input_per_million", 0.0)) / 1000000.0;
            costs[price.value("currency", "CNY")] += amount;
        }
        } catch (const Json::exception&) {
            ++malformed;
        }
    }
    std::uint64_t pending = 0;
    for (const auto& id : started) pending += !completed.count(id);
    std::ostringstream text;
    text << "HTTP 已完成 " << completed.size() << "，未完成 " << pending
         << "，失败 " << errors;
    if (interrupted) text << "，打断 " << interrupted;
    text << "；工具执行 " << tools << "，失败 " << tool_errors << "\n"
         << "输入 token " << input << "，输出 " << output
         << "，缓存输入 " << cached << "（已含在输入内），推理 "
         << reasoning << "（已含在输出内）\n";
    for (const auto& cost : costs) {
        text << "按付费单价估算：" << std::fixed << std::setprecision(6)
             << cost.second << ' ' << cost.first << "\n";
    }
    if (costs.empty() && unpriced) text << "按付费估算费用：未知，请配置当前模型单价。\n";
    text << "未知用量 " << unknown + pending << "，缺少可用单价 " << unpriced
         << "，损坏日志行 " << malformed << "；以上费用不扣免费额度。";
    return text.str();
}
}  // namespace coctrpg
