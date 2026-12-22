#include "modules/section_store.h"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "cJSON.h"
#include "esp_log.h"
#include "modules/module_catalog.h"
#include "nvs.h"
#include "storage/filesystem_service.h"

namespace esp_admin::modules {
namespace {

constexpr char tag[] = "section-store";

// El estado completo de una seccion cabe en una pagina de NVS (4 KiB): la
// particion es de 20 KiB y la comparten el Wi-Fi, el registro de modulos, el
// programador de tareas y las secciones del panel.
constexpr std::size_t maximum_state_bytes = 3500;
constexpr std::size_t maximum_document_name_bytes = 64;
// El documento mas grande que cabe en el estado de una seccion (el limite
// final lo pone el tamano del blob de NVS).
constexpr std::size_t maximum_document_bytes = 3000;

using JsonPointer = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

bool ends_with_json(const std::string& name) {
    constexpr char extension[] = ".json";
    constexpr std::size_t length = sizeof(extension) - 1;
    if (name.size() <= length) {
        return false;
    }
    std::size_t start = name.size() - length;
    for (std::size_t index = 0; index < length; ++index) {
        const char character = static_cast<char>(
            std::tolower(static_cast<unsigned char>(name[start + index])));
        if (character != extension[index]) {
            return false;
        }
    }
    return true;
}

}  // namespace

std::string SectionStore::namespace_for(const std::string& section) {
    std::string result = "sec_";
    for (const char character : section) {
        const unsigned char value = static_cast<unsigned char>(character);
        if (std::isalnum(value) != 0 || character == '_') {
            result.push_back(static_cast<char>(std::tolower(value)));
        }
    }
    // El nombre de un espacio de nombres de NVS no puede pasar de 15
    // caracteres.
    if (result.size() > 15) {
        result.resize(15);
    }
    return result;
}

bool SectionStore::is_document_name(const std::string& name) noexcept {
    return is_valid_document_name(name);
}

bool SectionStore::is_valid_document_name(const std::string& name) noexcept {
    if (name.empty() || name.size() > maximum_document_name_bytes) {
        return false;
    }
    // Solo un nombre plano: las carpetas siguen en el almacenamiento.
    if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos) {
        return false;
    }
    if (name == "." || name == "..") {
        return false;
    }
    return ends_with_json(name);
}

void SectionStore::ensure_loaded_locked(const std::string& section) const {
    Section& state = sections_[section];
    if (state.loaded) {
        return;
    }
    state.loaded = true;
    state.documents.clear();

    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(namespace_for(section).c_str(), NVS_READONLY, &handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        return;
    }
    if (result != ESP_OK) {
        ESP_LOGW(tag, "Unable to open the NVS namespace of %s: %s", section.c_str(),
                 esp_err_to_name(result));
        return;
    }

    std::size_t size = 0;
    result = nvs_get_blob(handle, "state", nullptr, &size);
    if (result != ESP_OK || size == 0) {
        nvs_close(handle);
        return;
    }

    std::vector<std::uint8_t> serialized(size);
    result = nvs_get_blob(handle, "state", serialized.data(), &size);
    nvs_close(handle);
    if (result != ESP_OK) {
        ESP_LOGW(tag, "Unable to read the state of %s: %s", section.c_str(),
                 esp_err_to_name(result));
        return;
    }

    JsonPointer root(cJSON_ParseWithLength(reinterpret_cast<const char*>(serialized.data()),
                                           serialized.size()),
                     &cJSON_Delete);
    if (!root) {
        ESP_LOGW(tag, "The state of %s is not valid JSON", section.c_str());
        return;
    }

    const cJSON* documents = cJSON_GetObjectItemCaseSensitive(root.get(), "documents");
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, documents) {
        if (!cJSON_IsString(item) || item->valuestring == nullptr) {
            continue;
        }
        state.documents[std::string(item->string)] = std::string(item->valuestring);
    }
}

esp_err_t SectionStore::save_locked(const std::string& section) const {
    const Section& state = sections_[section];

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddNumberToObject(root.get(), "version", 1);
    cJSON* documents = cJSON_AddObjectToObject(root.get(), "documents");
    if (documents == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    for (const auto& entry : state.documents) {
        cJSON_AddStringToObject(documents, entry.first.c_str(), entry.second.c_str());
    }

    char* serialized = cJSON_PrintUnformatted(root.get());
    if (serialized == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    const std::size_t length = std::strlen(serialized);
    if (length > maximum_state_bytes) {
        cJSON_free(serialized);
        ESP_LOGW(tag, "The state of %s does not fit in NVS (%u bytes)", section.c_str(),
                 static_cast<unsigned>(length));
        return ESP_ERR_INVALID_SIZE;
    }

    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(namespace_for(section).c_str(), NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_blob(handle, "state", serialized, length);
    }
    if (result == ESP_OK) {
        result = nvs_commit(handle);
    }
    nvs_close(handle);
    cJSON_free(serialized);

    if (result != ESP_OK) {
        ESP_LOGW(tag, "Unable to save the state of %s: %s", section.c_str(),
                 esp_err_to_name(result));
    }
    return result;
}

esp_err_t SectionStore::load(const std::string& section) {
    std::lock_guard<std::mutex> lock(mutex_);
    ensure_loaded_locked(section);
    return ESP_OK;
}

std::vector<SectionStore::Document> SectionStore::documents(const std::string& section) const {
    std::lock_guard<std::mutex> lock(mutex_);
    ensure_loaded_locked(section);

    std::vector<Document> result;
    const Section& state = sections_[section];
    for (const auto& entry : state.documents) {
        result.push_back(Document{entry.first, entry.second.size()});
    }
    return result;
}

std::optional<std::string> SectionStore::read(const std::string& section,
                                               const std::string& name) const {
    if (!is_valid_document_name(name)) {
        return std::nullopt;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ensure_loaded_locked(section);

    const Section& state = sections_[section];
    const auto iterator = state.documents.find(name);
    if (iterator == state.documents.end()) {
        return std::nullopt;
    }
    return iterator->second;
}

esp_err_t SectionStore::write(const std::string& section, const std::string& name,
                               const std::string& content) {
    if (!is_valid_document_name(name)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (content.size() > maximum_document_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    ensure_loaded_locked(section);

    Section& state = sections_[section];
    const auto previous = state.documents.find(name);
    const bool existed = previous != state.documents.end();
    const std::string previous_content = existed ? previous->second : std::string();

    state.documents[name] = content;
    const esp_err_t result = save_locked(section);
    if (result != ESP_OK) {
        // El estado en memoria sigue en linea con NVS.
        if (existed) {
            state.documents[name] = previous_content;
        } else {
            state.documents.erase(name);
        }
        return result;
    }
    return ESP_OK;
}

esp_err_t SectionStore::erase(const std::string& section, const std::string& name) {
    if (!is_valid_document_name(name)) {
        return ESP_ERR_INVALID_ARG;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    ensure_loaded_locked(section);

    Section& state = sections_[section];
    const auto iterator = state.documents.find(name);
    if (iterator == state.documents.end()) {
        return ESP_ERR_NOT_FOUND;
    }

    const std::string previous_content = iterator->second;
    state.documents.erase(iterator);
    const esp_err_t result = save_locked(section);
    if (result != ESP_OK) {
        state.documents[name] = previous_content;
        return result;
    }
    return ESP_OK;
}

std::size_t SectionStore::used_bytes(const std::string& section) const {
    std::lock_guard<std::mutex> lock(mutex_);
    ensure_loaded_locked(section);

    std::size_t total = 0;
    const Section& state = sections_[section];
    for (const auto& entry : state.documents) {
        total += entry.second.size();
    }
    return total;
}

esp_err_t SectionStore::migrate(const std::string& section, FileSystemService& storage) {
    const std::string directory = ModuleCatalog::data_directory(section);

    const auto storage_guard = storage.lock();
    std::vector<FileInfo> entries;
    if (storage.list_directory(directory, entries) != ESP_OK) {
        // No hay datos privados todavia: no hay nada que migrar.
        return ESP_OK;
    }

    for (const FileInfo& entry : entries) {
        if (entry.directory || !is_document_name(entry.name)) {
            continue;
        }

        FILE* file = nullptr;
        std::size_t size = 0;
        if (storage.open_file(entry.path, file, size) != ESP_OK || file == nullptr) {
            continue;
        }
        std::string content(size, '\0');
        const std::size_t read = std::fread(content.data(), 1, size, file);
        std::fclose(file);
        content.resize(read);

        const std::optional<std::string> existing = this->read(section, entry.name);
        if (existing.has_value()) {
            if (*existing == content) {
                // La copia de LittleFS es identica: se puede borrar.
                storage.delete_entry(entry.path, true);
            } else {
                ESP_LOGW(tag, "The document %s of %s is already in NVS: the old copy is kept",
                         entry.name.c_str(), section.c_str());
            }
            continue;
        }

        const esp_err_t result = write(section, entry.name, content);
        if (result != ESP_OK) {
            ESP_LOGW(tag, "Unable to move the document %s of %s to NVS: %s", entry.name.c_str(),
                     section.c_str(), esp_err_to_name(result));
            continue;
        }
        storage.delete_entry(entry.path, true);
        ESP_LOGI(tag, "Moved the document %s of %s to NVS", entry.name.c_str(), section.c_str());
    }

    return ESP_OK;
}

}  // namespace esp_admin::modules
