#pragma once

#include <nlohmann/json.hpp>

#include <functional>
#include <map>
#include <string>

namespace coctrpg::ai {

// SSE framing and delta assembly stay below the common ModelClient interface.
// A partial stream never produces an executable model reply.
class ChatCompletionStream {
public:
    using Json = nlohmann::json;
    explicit ChatCompletionStream(std::function<void(const Json&)> activity,
                                  bool responses = false);
    void append(const char* data, std::size_t size);
    Json finish();
    Json snapshot() const;
    bool seen() const { return seen_; }

private:
    void line(std::string text);
    void event();
    void activity(const std::string& phase, const Json& details = Json::object());
    std::function<void(const Json&)> activity_;
    std::string pending_;
    std::string data_;
    std::string phase_;
    bool seen_ = false;
    bool json_ = false;
    bool done_ = false;
    bool finished_ = false;
    Json response_;
    std::map<int, Json> tools_;
    bool responses_ = false;
    std::map<std::string, std::string> phases_;
};

}  // namespace coctrpg::ai
