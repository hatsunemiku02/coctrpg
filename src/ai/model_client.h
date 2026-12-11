#pragma once

#include "coctrpg/model.h"

#include <string>
#include <vector>

namespace coctrpg::ai {

struct Message {
    std::string role;
    std::string content;
};

class ModelClient {
public:
    explicit ModelClient(ModelConfig config);
    ModelReply complete(const std::vector<Message>& messages) const;

private:
    ModelConfig config_;
};

}  // namespace coctrpg::ai
