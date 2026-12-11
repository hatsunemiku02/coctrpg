#include "config.h"

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace coctrpg::console {
namespace {

using Json = nlohmann::json;

std::string read_text(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("无法打开文件：" + path.string());
    }
    std::ostringstream text;
    text << file.rdbuf();
    if (file.bad()) {
        throw std::runtime_error("无法读取文件：" + path.string());
    }
    return text.str();
}

const Json& object_field(const Json& object, const char* field) {
    if (!object.is_object() || !object.contains(field) || !object[field].is_object()) {
        throw std::runtime_error(std::string("配置项 ") + field + " 必须是对象。");
    }
    return object[field];
}

std::string string_field(const Json& object, const char* field) {
    if (!object.is_object() || !object.contains(field) || !object[field].is_string() ||
        object[field].get_ref<const std::string&>().find_first_not_of(" \t\r\n") ==
            std::string::npos) {
        throw std::runtime_error(std::string("配置项 ") + field + " 必须是非空字符串。");
    }
    return object[field].get<std::string>();
}

std::filesystem::path resolve_path(const std::filesystem::path& base,
                                   const std::filesystem::path& path) {
    return (path.is_absolute() ? path : base / path).lexically_normal();
}

}  // namespace

GameConfig load_config(const std::filesystem::path& path) {
    const auto config_path = std::filesystem::absolute(path);
    const auto document = Json::parse(read_text(config_path), nullptr, false);
    if (document.is_discarded()) {
        throw std::runtime_error("配置文件不是有效 JSON：" + config_path.string());
    }
    const auto& model = object_field(document, "model");
    AgentConfig config;
    config.model.base_url = string_field(model, "base_url");
    config.model.name = string_field(model, "name");
    const auto key_env = string_field(model, "api_key_env");
    const auto* key = std::getenv(key_env.c_str());
    if (key == nullptr || *key == '\0') {
        throw std::runtime_error("环境变量 " + key_env +
                                 " 未设置，请先设置模型 API 密钥。");
    }
    config.model.api_key = key;
    if (document.contains("agent")) {
        const auto& limits = object_field(document, "agent");
        for (const auto* field : {"max_requests", "max_tool_calls"}) {
            if (!limits.contains(field)) {
                continue;
            }
            const auto& value = limits[field];
            const int max = std::string(field) == "max_requests" ? 32 : 64;
            if (!value.is_number_integer() || value < 1 || value > max) {
                throw std::runtime_error(std::string("配置项 ") + field + " 超出允许范围。");
            }
            (std::string(field) == "max_requests" ? config.max_requests :
                                                  config.max_tool_calls) = value.get<int>();
        }
    }
    if (model.contains("timeout_seconds")) {
        const auto& timeout = model["timeout_seconds"];
        if (!timeout.is_number_integer() || timeout.get<std::int64_t>() < 1 ||
            timeout.get<std::int64_t>() > 600) {
            throw std::runtime_error("配置项 timeout_seconds 必须是 1 至 600 的整数。");
        }
        config.model.timeout_seconds = static_cast<int>(timeout.get<std::int64_t>());
    }

    const auto& paths = object_field(document, "paths");
    const auto resources = resolve_path(config_path.parent_path(),
                                        string_field(paths, "resources"));
    const auto& kp = object_field(document, "kp");
    config.system_prompt = read_text(resolve_path(resources, string_field(kp, "prompt_file")));
    if (config.system_prompt.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::runtime_error("KP 提示词不能为空。");
    }
    if (kp.contains("scenario_file")) {
        const auto scenario = read_text(resolve_path(resources, string_field(kp, "scenario_file")));
        if (scenario.find_first_not_of(" \t\r\n") == std::string::npos) {
            throw std::runtime_error("场景资料不能为空。");
        }
        config.system_prompt += "\n\n当前场景资料：\n" + scenario;
    }
    GameConfig game;
    game.kp.type = ParticipantType::ai;
    game.kp_agent = std::move(config);
    if (paths.contains("rules_directory")) {
        const auto directory = resolve_path(resources, string_field(paths, "rules_directory"));
        std::vector<std::filesystem::path> files;
        for (const auto& file : std::filesystem::recursive_directory_iterator(directory)) {
            const auto extension = file.path().extension().string();
            if (file.is_regular_file() && (extension == ".md" || extension == ".txt")) {
                files.push_back(file.path());
            }
        }
        std::sort(files.begin(), files.end());
        for (const auto& file : files) {
            game.rules.push_back({std::filesystem::relative(file, directory).generic_string(),
                                  read_text(file)});
        }
    }
    return game;
}

}  // namespace coctrpg::console
