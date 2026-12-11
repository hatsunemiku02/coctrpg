#pragma once

#include "coctrpg/materials.h"

namespace coctrpg {

class MaterialPermissions : public MaterialAuthorization {
public:
    explicit MaterialPermissions(const std::string& admin_id,
                                 const std::string* reader_id = nullptr)
        : admin_id_(admin_id), reader_id_(reader_id) {}
    bool allows_load(const std::string& actor) const override {
        return !admin_id_.empty() && actor == admin_id_;
    }
    bool allows_read(const std::string& actor) const override {
        return !reader_id_ || (!reader_id_->empty() && actor == *reader_id_);
    }

private:
    const std::string& admin_id_;
    const std::string* reader_id_;
};

}  // namespace coctrpg
