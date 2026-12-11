#include "coctrpg/game/progress_permissions.h"

#include <stdexcept>

namespace coctrpg {

ProgressPermissions::ProgressPermissions(const std::string& admin_id,
                                         const std::string& kp_id, const Chat& chat)
    : admin_id_(admin_id), kp_id_(kp_id), chat_(chat) {}

bool ProgressPermissions::allows(const std::string& actor, ProgressOperation operation,
                                 ProgressVisibility visibility, GroupId group) const {
    try {
        if (!chat_.participant(actor).active) {
            return false;
        }
        const bool admin = !admin_id_.empty() && actor == admin_id_;
        const bool keeper = admin || (!kp_id_.empty() && actor == kp_id_);
        if (operation == ProgressOperation::save || operation == ProgressOperation::restore) {
            return admin;
        }
        if ((operation == ProgressOperation::write || visibility == ProgressVisibility::keeper) &&
            !keeper) {
            return false;
        }
        if (visibility == ProgressVisibility::group) {
            if (group == 0) {
                return false;
            }
            chat_.require_access(actor, ChatOperation::read, group);
        }
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

}  // namespace coctrpg
