#include "settings/settings_service.h"

#include <algorithm>
#include <cstring>

#include "esp_log.h"
#include "nvs.h"

namespace esp_admin::settings {
namespace {

constexpr char tag[] = "settings";

// The locales offered by the web interface. The identifiers follow the
// ISO 639-1 codes and match the dictionaries in src/assets/js/app.js.
const std::vector<std::string> supported_locales = {"es", "en", "pt"};

}  // namespace

esp_err_t SettingsService::load() {
    std::lock_guard<std::mutex> lock(mutex_);

    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(nvs_namespace_, NVS_READONLY, &handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (result != ESP_OK) {
        return result;
    }

    char stored[16] = {};
    size_t length = sizeof(stored);
    result = nvs_get_str(handle, nvs_locale_key_, stored, &length);
    nvs_close(handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (result != ESP_OK) {
        return result;
    }

    if (is_supported_locale(stored)) {
        locale_ = stored;
    } else {
        ESP_LOGW(tag, "Ignoring the unsupported locale: %s", stored);
    }
    return ESP_OK;
}

std::string SettingsService::locale() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return locale_;
}

esp_err_t SettingsService::set_locale(const std::string& locale) {
    if (!is_supported_locale(locale)) {
        return ESP_ERR_INVALID_ARG;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (locale == locale_) {
        return ESP_OK;
    }

    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(nvs_namespace_, NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_str(handle, nvs_locale_key_, locale.c_str());
    }
    if (result == ESP_OK) {
        result = nvs_commit(handle);
    }
    nvs_close(handle);
    if (result != ESP_OK) {
        return result;
    }

    locale_ = locale;
    ESP_LOGI(tag, "The interface language is now %s", locale.c_str());
    return ESP_OK;
}

const std::vector<std::string>& SettingsService::available_locales() {
    return supported_locales;
}

bool SettingsService::is_supported_locale(const std::string& locale) {
    return std::find(supported_locales.begin(), supported_locales.end(), locale) !=
           supported_locales.end();
}

}  // namespace esp_admin::settings
