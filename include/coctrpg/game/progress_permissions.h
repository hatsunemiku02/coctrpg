#pragma once

#include "coctrpg/progress.h"

namespace coctrpg {

class ProgressPermissions : public ProgressAuthorization {
public:
    ProgressPermissions(const std::string& admin_id, const std::string& kp_id, const Chat& chat);
    bool allows(const std::string& actor, ProgressOperation operation,
                ProgressVisibility visibility, GroupId group) const override;

private:
    const std::string& admin_id_;
    const std::string& kp_id_;
    const Chat& chat_;
};

}  // namespace coctrpg
