#pragma once

#include "coctrpg/materials.h"

namespace coctrpg {

class MaterialPermissions : public MaterialAuthorization {
public:
    explicit MaterialPermissions(const std::string& admin_id) : admin_id_(admin_id) {}
    bool allows_load(const std::string& actor) const override {
        return !admin_id_.empty() && actor == admin_id_;
    }

private:
    const std::string& admin_id_;
};

}  // namespace coctrpg
