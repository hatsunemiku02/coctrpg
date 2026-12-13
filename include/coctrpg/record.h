#pragma once

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace coctrpg {

struct RecordStamp {
    std::string run_id;
    std::uint64_t sequence = 0;
    std::int64_t timestamp_us = 0;
};

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(RecordStamp, run_id, sequence, timestamp_us)

// 同一记录器的两个文件共用严格顺序。写入错误只报告，不让业务重做。
class Recorder {
public:
    explicit Recorder(const std::filesystem::path& root);
    RecordStamp event(const std::string& type, nlohmann::json data = {}) noexcept;
    RecordStamp conversation(nlohmann::json data) noexcept;
    const std::filesystem::path& directory() const { return directory_; }
    void protect(std::string secret);
    std::string redact(std::string text) const;
    nlohmann::json sanitize(nlohmann::json value) const;
    bool healthy() const;
    // 可选的实时事件副本，已脱敏；由消费线程取走，写日志线程不操作终端。
    void capture_events(bool enabled);
    std::vector<nlohmann::json> take_events();

    // 只在执行线程传播关联信息，不把日志内容送进模型上下文。
    class Scope {
    public:
        explicit Scope(nlohmann::json context);
        ~Scope();
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
    private:
        nlohmann::json previous_;
    };

private:
    RecordStamp write(std::ofstream& file, const std::string& type,
                      nlohmann::json data) noexcept;
    std::string redact_locked(std::string text) const;
    nlohmann::json sanitize_locked(nlohmann::json value) const;
    mutable std::mutex mutex_;
    std::filesystem::path directory_;
    std::string run_id_;
    std::uint64_t sequence_ = 0;
    bool healthy_ = true;
    std::ofstream events_;
    std::ofstream conversations_;
    std::vector<std::string> secrets_;
    bool capture_events_ = false;
    std::vector<nlohmann::json> captured_events_;
};

using Records = std::shared_ptr<Recorder>;
inline RecordStamp record(const Records& records, const std::string& type,
                          nlohmann::json data = {}) {
    return records ? records->event(type, std::move(data)) : RecordStamp{};
}

// 一次真实 HTTP 完成算一笔；未完成请求、未知用量/价格单独显示。
std::string record_statistics(const std::filesystem::path& file);

}  // namespace coctrpg
