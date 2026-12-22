#pragma once

#include <mutex>
#include <string>
#include <vector>

#include "esp_err.h"

namespace esp_admin::settings {

// Preferencias del dispositivo que no pertenecen a un módulo concreto.
// Se guardan en NVS, en el espacio de nombres "settings".
class SettingsService {
public:
    SettingsService() = default;

    SettingsService(const SettingsService&) = delete;
    SettingsService& operator=(const SettingsService&) = delete;

    esp_err_t load();

    std::string locale() const;

    esp_err_t set_locale(const std::string& locale);

    static const std::vector<std::string>& available_locales();
    static bool is_supported_locale(const std::string& locale);

private:
    static constexpr const char* nvs_namespace_ = "settings";
    static constexpr const char* nvs_locale_key_ = "locale";
    static constexpr const char* default_locale_ = "es";

    mutable std::mutex mutex_;
    std::string locale_{default_locale_};
};

}  // namespace esp_admin::settings
