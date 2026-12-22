#pragma once

#include "app_config_generated.h"

namespace esp_admin::config {

inline constexpr bool authentication_enabled() noexcept {
    return admin_token[0] != '\0';
}

}  // namespace esp_admin::config
