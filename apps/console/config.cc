#include "config.h"

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <cmath>
#include <algorithm>
#include <fstream>
#include <limits>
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

Json read_config(const std::filesystem::path& path) {
    auto document = Json::parse(read_text(path), nullptr, false);
    if (document.is_discarded()) {
        throw std::runtime_error("配置文件不是有效 JSON：" + path.string());
    }
    return document;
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

std::vector<RuleSource> read_sources(const std::filesystem::path& directory) {
    std::vector<std::filesystem::path> files;
    for (const auto& file : std::filesystem::recursive_directory_iterator(directory)) {
        const auto extension = file.path().extension().string();
        if (file.is_regular_file() && (extension == ".md" || extension == ".txt")) {
            files.push_back(file.path());
        }
    }
    std::sort(files.begin(), files.end());
    std::vector<RuleSource> sources;
    for (const auto& file : files) {
        sources.push_back({std::filesystem::relative(file, directory).generic_string(),
                           read_text(file)});
    }
    return sources;
}

std::unique_ptr<MaterialRetriever> make_retriever(const std::string& backend) {
    if (backend == "keyword") {
        return make_keyword_retriever();
    }
    if (backend == "fts5") {
        return make_fts5_retriever();
    }
    if (backend == "fts5_trigram") {
        return make_fts5_retriever(Fts5Tokenization::trigram);
    }
    throw std::runtime_error("未知规则检索后端：" + backend);
}

}  // namespace

GameConfig load_config(const std::filesystem::path& path) {
    const auto config_path = std::filesystem::absolute(path);
    const auto document = read_config(config_path);
    AgentConfig config;
    if (document.contains("agent")) {
        const auto& agent = object_field(document, "agent");
        if (agent.contains("runtime")) config.runtime = string_field(agent, "runtime");
        if (agent.contains("runtime_options"))
            config.runtime_options = object_field(agent, "runtime_options");
    }
    const auto model = config.runtime == "native" ? object_field(document, "model")
                                                 : nlohmann::json::object();
    if (config.runtime == "native") {
        // 旧配置省略 backend 时仍按原有云端协议读取。
        const auto backend = model.contains("backend") ? string_field(model, "backend") : "openai";
        if (backend == "ollama") {
            config.model.backend = ModelBackend::ollama;
        } else if (backend == "openai" || backend == "openai_responses") {
            config.model.backend = backend == "openai" ? ModelBackend::openai
                                                     : ModelBackend::openai_responses;
            config.model.timeout_seconds = 60;
            config.context_window_tokens = 65536;
            config.max_output_tokens = 2048;
            config.summary_tokens = 1024;
        } else {
            throw std::runtime_error("未知模型后端：" + backend);
        }
        config.model.base_url = string_field(model, "base_url");
        config.model.name = string_field(model, "name");
        if (model.contains("api_key_env")) {
            const auto key_env = string_field(model, "api_key_env");
            const auto* key = std::getenv(key_env.c_str());
            if (key == nullptr || *key == '\0') {
                throw std::runtime_error("环境变量 " + key_env +
                                         " 未设置，请先设置模型 API 密钥。");
            }
            config.model.api_key = key;
        } else if (config.model.backend != ModelBackend::ollama) {
            throw std::runtime_error("云端模型须配置 api_key_env。");
        }
        if (model.contains("reasoning_effort")) {
            config.model.reasoning_effort = string_field(model, "reasoning_effort");
        }
        if (model.contains("thinking_budget")) {
            const auto& budget = model["thinking_budget"];
            if (!budget.is_number_integer() || budget < -1 || budget == 0 ||
                budget > std::numeric_limits<int>::max()) {
                throw std::runtime_error("配置项 thinking_budget 须为正整数或 -1（不设上限）。");
            }
            config.model.thinking_budget = budget.get<int>();
        }
        if (model.contains("pricing")) {
            const auto& price = object_field(model, "pricing");
            config.model.pricing["currency"] = string_field(price, "currency");
            for (const auto* field : {"input_per_million", "output_per_million",
                                      "cached_input_per_million"}) {
                if (!price.contains(field)) continue;
                if (!price[field].is_number() || !std::isfinite(price[field].get<double>()) ||
                    price[field] < 0) {
                    throw std::runtime_error(std::string("模型单价无效：") + field);
                }
                config.model.pricing[field] = price[field];
            }
        }
    }
    if (config.runtime == "native" && document.contains("agent")) {
        const auto& limits = object_field(document, "agent");
        struct Limit {
            const char* name;
            int AgentConfig::*member;
            int maximum;
        };
        for (const auto& limit : {
                 Limit{"max_requests", &AgentConfig::max_requests, 32},
                 Limit{"max_tool_calls", &AgentConfig::max_tool_calls, 64},
                 Limit{"context_window_tokens", &AgentConfig::context_window_tokens, 2000000},
                 Limit{"max_output_tokens", &AgentConfig::max_output_tokens, 1999999},
                 Limit{"summary_tokens", &AgentConfig::summary_tokens, 1999999},
                 Limit{"recent_messages", &AgentConfig::recent_messages, 10000}}) {
            if (!limits.contains(limit.name)) {
                continue;
            }
            const auto& value = limits[limit.name];
            if (!value.is_number_integer() || value < 1 || value > limit.maximum) {
                throw std::runtime_error(std::string("配置项 ") + limit.name + " 超出允许范围。");
            }
            config.*(limit.member) = value.get<int>();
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
    config.context = read_text(resolve_path(resources, string_field(kp, "overview_file")));
    if (config.context.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::runtime_error("KP 剧本概述不能为空。");
    }
    if (config.runtime == "native") {
        config.compaction_prompt = read_text(resolve_path(resources,
            kp.contains("compaction_prompt_file") ? string_field(kp, "compaction_prompt_file")
                                                 : "prompts/compaction.txt"));
        if (config.compaction_prompt.find_first_not_of(" \t\r\n") == std::string::npos)
            throw std::runtime_error("压缩提示词不能为空。");
    }
    GameConfig game;
    if (document.contains("response_schedule")) {
        const auto& schedule = object_field(document, "response_schedule");
        struct Limit {
            const char* name;
            int ResponseSchedule::*member;
            int minimum;
            int maximum;
        };
        for (const auto& limit : {
                 Limit{"quiet_ms", &ResponseSchedule::quiet_ms, 0, 60000},
                 Limit{"max_wait_ms", &ResponseSchedule::max_wait_ms, 1, 600000},
                 Limit{"max_concurrent", &ResponseSchedule::max_concurrent, 1, 16}}) {
            if (!schedule.contains(limit.name)) {
                continue;
            }
            const auto& value = schedule[limit.name];
            if (!value.is_number_integer() || value < limit.minimum || value > limit.maximum) {
                throw std::runtime_error(std::string("配置项 ") + limit.name + " 超出允许范围。");
            }
            game.response_schedule.*(limit.member) = value.get<int>();
        }
    }
    if (document.contains("retrieval")) {
        const auto& retrieval = object_field(document, "retrieval");
        game.retriever = make_retriever(string_field(retrieval, "backend"));
        if (retrieval.contains("scenario_backend")) {
            game.scenario_retriever = make_retriever(string_field(retrieval, "scenario_backend"));
        }
    }
    game.kp.type = ParticipantType::ai;
    game.kp_agent = std::move(config);
    if (paths.contains("rules_directory")) {
        const auto directory = resolve_path(resources, string_field(paths, "rules_directory"));
        game.rules = read_sources(directory);
    }
    if (kp.contains("scenario_library")) {
        game.scenario_library = resolve_path(resources, string_field(kp, "scenario_library"));
    } else if (kp.contains("scenario_directory")) {
        const auto directory = resolve_path(resources, string_field(kp, "scenario_directory"));
        game.scenario = read_sources(directory);
        if (game.scenario.empty()) {
            throw std::runtime_error("剧本检索目录没有 Markdown 或文本资料。");
        }
    } else if (kp.contains("scenario_file")) {
        const auto file = resolve_path(resources, string_field(kp, "scenario_file"));
        game.scenario.push_back({file.filename().string(), read_text(file)});
    }
    return game;
}

std::string load_case_prompt(const std::filesystem::path& path,
                             const std::string& case_name) {
    const auto config_path = std::filesystem::absolute(path);
    const auto document = read_config(config_path);
    const auto& paths = object_field(document, "paths");
    const auto resources = resolve_path(config_path.parent_path(),
                                        string_field(paths, "resources"));
    const auto& kp = object_field(document, "kp");
    std::string prompt_file;
    if (kp.contains("case_prompts")) {
        const auto& cases = object_field(kp, "case_prompts");
        if (cases.contains(case_name)) {
            prompt_file = string_field(cases, case_name.c_str());
        }
    }
    if (prompt_file.empty()) {
        if (case_name != "start" && case_name != "save") {
            throw std::runtime_error("未配置 case 提示词：" + case_name);
        }
        prompt_file = "prompts/cases/" + case_name + ".txt";
    }
    auto prompt = read_text(resolve_path(resources, prompt_file));
    if (prompt.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::runtime_error("case 提示词不能为空：" + case_name);
    }
    return prompt;
}

}  // namespace coctrpg::console
