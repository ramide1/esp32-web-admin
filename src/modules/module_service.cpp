#include "modules/module_service.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>

#include "cJSON.h"
#include "esp_log.h"
#include "nvs.h"

namespace esp_admin::modules {
namespace {

constexpr char tag[] = "modules";

using JsonPointer = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

constexpr const char* metrics_module_id = "metrics";
constexpr const char* files_module_id = "files";
constexpr const char* cron_module_id = "cron";
constexpr const char* terminal_module_id = "terminal";
constexpr const char* records_module_id = "records";
// Secciones nativas que llegan con el firmware: su interfaz esta en el
// propio panel ("index.html", "app.css" y "app.js"), no en un paquete, y sus
// datos privados viven en el area privada del firmware ("private/<id>/data/").
// Se comportan como el resto de secciones del panel (entrada propia en el
// menu e interruptor en Configuracion).
constexpr const char* cameras_module_id = "cameras";
constexpr const char* bluetooth_module_id = "bluetooth";
constexpr const char* settings_module_id = "settings";

}  // namespace

std::vector<ModuleService::ModuleEntry> ModuleService::default_entries() {
    return {
        ModuleEntry{metrics_module_id, "Resumen", false, true},
        ModuleEntry{files_module_id, "Archivos", false, true},
        ModuleEntry{cron_module_id, "Tareas programadas", false, true},
        ModuleEntry{terminal_module_id, "Terminal", false, true},
        ModuleEntry{records_module_id, "Registros", false, true},
        ModuleEntry{cameras_module_id, "Cámaras IP", false, true},
        ModuleEntry{bluetooth_module_id, "Bluetooth", false, true},
        ModuleEntry{settings_module_id, "Configuración", true, true},
    };
}

esp_err_t ModuleService::load() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (entries_.empty()) {
        entries_ = default_entries();
    }

    const esp_err_t result = load_locked();
    if (result != ESP_OK) {
        ESP_LOGW(tag, "Unable to load the module state: %s", esp_err_to_name(result));
    }
    return result;
}

std::vector<ModuleDescriptor> ModuleService::modules() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<ModuleDescriptor> descriptors;
    descriptors.reserve(entries_.size());
    for (const ModuleEntry& entry : entries_) {
        descriptors.push_back(
            ModuleDescriptor{entry.id, entry.label, entry.required, entry.enabled});
    }
    return descriptors;
}

std::optional<ModuleDescriptor> ModuleService::module(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto iterator = std::find_if(
        entries_.begin(), entries_.end(),
        [&id](const ModuleEntry& entry) { return entry.id == id; });
    if (iterator == entries_.end()) {
        return std::nullopt;
    }
    return ModuleDescriptor{iterator->id, iterator->label, iterator->required, iterator->enabled};
}

bool ModuleService::enabled(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto iterator = std::find_if(
        entries_.begin(), entries_.end(),
        [&id](const ModuleEntry& entry) { return entry.id == id; });
    if (iterator == entries_.end()) {
        return false;
    }
    return iterator->enabled;
}

esp_err_t ModuleService::set_enabled(const std::string& id, bool enabled) {
    return set_enabled({{id, enabled}});
}

esp_err_t ModuleService::set_enabled(
    const std::vector<std::pair<std::string, bool>>& updates) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (entries_.empty()) {
        entries_ = default_entries();
    }

    for (const auto& [id, enabled] : updates) {
        const auto iterator = std::find_if(
            entries_.begin(), entries_.end(),
            [&id](const ModuleEntry& entry) { return entry.id == id; });
        if (iterator == entries_.end()) {
            ESP_LOGW(tag, "Rejected an unknown module: %s", id.c_str());
            return ESP_ERR_NOT_FOUND;
        }
        if (iterator->required && !enabled) {
            ESP_LOGW(tag, "The required module %s cannot be disabled", id.c_str());
            return ESP_ERR_INVALID_ARG;
        }
    }

    // El estado se aplica en memoria y se guarda en NVS. Si el guardado
    // falla, se deshace el cambio: si no, la interfaz mostraria un estado
    // que un reinicio volveria a deshacer.
    //
    // Se guarda una copia del estado anterior completa en lugar de ir
    // apilando los cambios: asi un JSON con identificadores repetidos
    // ("{"modules":{"a":true,"a":false}}") no deja un estado intermedio al
    // deshacer.
    const std::vector<ModuleEntry> previous = entries_;
    for (const auto& [id, enabled] : updates) {
        const auto iterator = std::find_if(
            entries_.begin(), entries_.end(),
            [&id](const ModuleEntry& entry) { return entry.id == id; });
        iterator->enabled = enabled;
        ESP_LOGI(tag, "Module %s is now %s", id.c_str(), enabled ? "enabled" : "disabled");
    }

    const esp_err_t result = save_locked();
    if (result != ESP_OK) {
        entries_ = previous;
        ESP_LOGE(tag, "Unable to save the module state: %s", esp_err_to_name(result));
        return result;
    }
    return ESP_OK;
}

esp_err_t ModuleService::load_locked() {
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(nvs_namespace_, NVS_READONLY, &handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (result != ESP_OK) {
        return result;
    }

    std::size_t size = 0;
    result = nvs_get_blob(handle, nvs_state_key_, nullptr, &size);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        return ESP_OK;
    }
    if (result != ESP_OK || size == 0) {
        nvs_close(handle);
        return result == ESP_OK ? ESP_FAIL : result;
    }

    std::vector<std::uint8_t> serialized(size);
    result = nvs_get_blob(handle, nvs_state_key_, serialized.data(), &size);
    nvs_close(handle);
    if (result != ESP_OK) {
        return result;
    }

    JsonPointer root(cJSON_ParseWithLength(reinterpret_cast<const char*>(serialized.data()),
                                           serialized.size()),
                     &cJSON_Delete);
    if (!root) {
        return ESP_FAIL;
    }

    const cJSON* states = cJSON_GetObjectItemCaseSensitive(root.get(), "modules");
    if (states == nullptr || !cJSON_IsObject(states)) {
        return ESP_FAIL;
    }

    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, states) {
        if (item->string == nullptr || !cJSON_IsBool(item)) {
            continue;
        }
        const auto iterator = std::find_if(
            entries_.begin(), entries_.end(),
            [item](const ModuleEntry& entry) { return entry.id == item->string; });
        if (iterator != entries_.end()) {
            iterator->enabled = cJSON_IsTrue(item);
        }
    }

    return ESP_OK;
}

esp_err_t ModuleService::save_locked() const {
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }

    cJSON* states = cJSON_AddObjectToObject(root.get(), "modules");
    if (states == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    for (const ModuleEntry& entry : entries_) {
        if (cJSON_AddBoolToObject(states, entry.id.c_str(), entry.enabled) == nullptr) {
            return ESP_ERR_NO_MEM;
        }
    }

    char* serialized = cJSON_PrintUnformatted(root.get());
    if (serialized == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(nvs_namespace_, NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_blob(handle, nvs_state_key_, serialized, std::strlen(serialized));
    }
    if (result == ESP_OK) {
        result = nvs_commit(handle);
    }
    nvs_close(handle);
    cJSON_free(serialized);
    return result;
}

}  // namespace esp_admin::modules
