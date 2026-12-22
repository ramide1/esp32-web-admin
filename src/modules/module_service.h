#pragma once

#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "esp_err.h"

namespace esp_admin::modules {

struct ModuleDescriptor {
    std::string id;
    std::string label;
    bool required{false};
    bool enabled{true};
};

class ModuleService {
public:
    ModuleService() = default;

    ModuleService(const ModuleService&) = delete;
    ModuleService& operator=(const ModuleService&) = delete;

    esp_err_t load();

    std::vector<ModuleDescriptor> modules() const;
    std::optional<ModuleDescriptor> module(const std::string& id) const;
    bool enabled(const std::string& id) const;

    esp_err_t set_enabled(const std::string& id, bool enabled);
    esp_err_t set_enabled(const std::vector<std::pair<std::string, bool>>& updates);

private:
    static constexpr const char* nvs_namespace_ = "modules";
    static constexpr const char* nvs_state_key_ = "state";

    struct ModuleEntry {
        std::string id;
        std::string label;
        bool required{false};
        bool enabled{true};
    };

    static std::vector<ModuleEntry> default_entries();

    esp_err_t load_locked();
    esp_err_t save_locked() const;

    mutable std::mutex mutex_;
    std::vector<ModuleEntry> entries_{};
};

}  // namespace esp_admin::modules
