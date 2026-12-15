#pragma once

#include "coctrpg/agent_config.h"

namespace coctrpg::ai::native {

nlohmann::json configuration(const AgentConfig&);
AgentConfig configuration(const nlohmann::json&);
void runtime_config(AgentConfig& saved, const AgentConfig& current);
void validate_config(const std::string& participant_id, const AgentConfig&);

}  // namespace coctrpg::ai::native
