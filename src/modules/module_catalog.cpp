#include "modules/module_catalog.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>

#include "cJSON.h"
#include "esp_log.h"
#include "nvs.h"

namespace esp_admin::modules {
namespace {

constexpr char tag[] = "module-cat";

using JsonPointer = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

// Secciones del panel que vienen con el firmware. Su interfaz esta en el
// propio panel (index.html, app.css y app.js): no son paquetes y no viven en
// "modules/". Solo usan el runtime de acciones y sus datos privados, en el
// area privada del firmware ("private/<id>/data"), fuera de la raiz web.
struct NativeSection {
    const char* id;
    const char* label;
    const char* version;
    const char* description;
    ModulePermissions permissions;
    std::size_t max_response_bytes;
    std::size_t max_storage_bytes;
};

constexpr NativeSection native_sections[] = {
    {"cameras",
     "Cámaras IP",
     "2.0.0",
     "Descubre cámaras ONVIF, consulta sus perfiles y instantáneas, mueve el PTZ y sondea streams RTSP.",
     ModulePermissions{.storage = true, .http = true, .camera = true},
     // Las instantaneas de una camara IP superan con facilidad los 256 KiB y
     // se vuelcan a flash (nunca se guardan enteras en RAM), asi que el limite
     // de respuesta puede ser generoso.
     524288,
     393216},
    {"bluetooth",
     "Bluetooth",
     "1.0.0",
     "Enlaza el móvil con el ESP32 por Bluetooth Low Energy, envía archivos y reproduce multimedia.",
     ModulePermissions{.storage = true, .bluetooth = true},
     65536,
     131072},
};

constexpr std::size_t maximum_manifest_bytes = 8192;
constexpr std::size_t maximum_label_length = 64;
constexpr std::size_t maximum_version_length = 32;
constexpr std::size_t maximum_description_length = 256;
constexpr std::size_t maximum_limit_bytes = 262144;
constexpr std::size_t maximum_allowed_hosts = 16;

const char* const known_permissions[] = {"storage", "http", "metrics", "schedule", "log",
                                         "bluetooth", "camera"};

bool is_known_permission(const std::string& permission) {
    for (const char* candidate : known_permissions) {
        if (permission == candidate) {
            return true;
        }
    }
    return false;
}

// Un host es un nombre de dominio o una direccion IPv4: sin esquema, sin
// ruta y sin comodines. Las URL se comprobara una por una al usarlas.
bool is_valid_host(const std::string& host) {
    if (host.empty() || host.size() > 253) {
        return false;
    }
    for (const char character : host) {
        const bool allowed = (character >= 'a' && character <= 'z') ||
                             (character >= 'A' && character <= 'Z') ||
                             (character >= '0' && character <= '9') || character == '.' ||
                             character == '-';
        if (!allowed) {
            return false;
        }
    }
    return host.front() != '.' && host.back() != '.' && host.find("..") == std::string::npos;
}

bool read_optional_string(const cJSON* object, const char* key, std::string& value) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (item == nullptr) {
        return true;
    }
    if (!cJSON_IsString(item) || item->valuestring == nullptr) {
        return false;
    }
    value = item->valuestring;
    return true;
}

bool read_optional_bool(const cJSON* object, const char* key, bool& value) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (item == nullptr) {
        return true;
    }
    if (!cJSON_IsBool(item)) {
        return false;
    }
    value = cJSON_IsTrue(item);
    return true;
}

}  // namespace

bool ModuleCatalog::is_valid_id(const std::string& id) noexcept {
    if (id.empty() || id.size() > 32) {
        return false;
    }
    for (const char character : id) {
        const bool allowed = (character >= 'a' && character <= 'z') ||
                             (character >= '0' && character <= '9') || character == '-';
        if (!allowed) {
            return false;
        }
    }
    return id.front() != '-' && id.back() != '-';
}

std::string ModuleCatalog::package_directory(const std::string& id) {
    // Los paquetes que instala el usuario viven en "modules/<id>/". Las
    // secciones del firmware no son paquetes: su interfaz esta en el panel.
    return "modules/" + id;
}

std::string ModuleCatalog::data_directory(const std::string& id) {
    // Las secciones del firmware guardan sus datos privados fuera de la raiz
    // web ("private/<id>/data"): el gestor de archivos no las muestra.
    if (is_builtin(id)) {
        return "private/" + id + "/data";
    }
    return "modules/" + id + "/data";
}

std::optional<std::string> ModuleCatalog::resolve_data_path(const std::string& id,
                                                             const std::string& relative) {
    if (relative.empty() || !FileSystemService::is_valid_path(relative)) {
        return std::nullopt;
    }
    const std::string directory = data_directory(id);
    const std::string full = FileSystemService::join_path(directory, relative);
    if (!FileSystemService::is_valid_path(full)) {
        return std::nullopt;
    }
    return full;
}

bool ModuleCatalog::is_private_data_path(const std::string& path) noexcept {
    // Los datos privados de un modulo no se sirven como recursos estaticos:
    // solo son accesibles con las acciones del runtime. Hay dos raices:
    // "private/" (secciones del firmware, fuera de la raiz web) y "modules/"
    // (paquetes instalados por el usuario).
    if (FileSystemService::is_private_path(path)) {
        return true;
    }
    constexpr std::string_view prefixes[] = {"modules/"};
    const std::string_view view(path);
    for (const std::string_view prefix : prefixes) {
        if (view.size() <= prefix.size() || view.compare(0, prefix.size(), prefix) != 0) {
            continue;
        }
        const std::string_view tail = view.substr(prefix.size());
        const std::size_t slash = tail.find('/');
        if (slash == std::string_view::npos) {
            continue;
        }
        if (tail.substr(0, slash).empty()) {
            continue;
        }
        const std::string_view rest = tail.substr(slash + 1);
        if (rest == "data" || rest.starts_with("data/")) {
            return true;
        }
    }
    return false;
}

bool ModuleCatalog::is_builtin(const std::string& id) noexcept {
    for (const NativeSection& section : native_sections) {
        if (id == section.id) {
            return true;
        }
    }
    return false;
}

bool ModuleCatalog::is_reserved_package_path(const std::string& path) noexcept {
    // Los paquetes del usuario viven en "modules/<id>/". Si el identificador
    // es el de una seccion del panel, la ruta esta reservada: subir ficheros
    // ahi dejaria archivos huerfanos que el gestor de archivos no puede
    // borrar (la carpeta esta protegida).
    constexpr std::string_view prefix = "modules/";
    const std::string_view view(path);
    if (view.size() <= prefix.size() || view.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    const std::string_view tail = view.substr(prefix.size());
    const std::size_t slash = tail.find('/');
    const std::string_view id = slash == std::string_view::npos ? tail : tail.substr(0, slash);
    if (id.empty()) {
        return false;
    }
    return is_builtin(std::string(id));
}

std::vector<std::string> ModuleCatalog::builtin_ids() {
    std::vector<std::string> result;
    for (const NativeSection& section : native_sections) {
        result.emplace_back(section.id);
    }
    return result;
}

std::optional<InstalledModule> ModuleCatalog::native_section(const std::string& id) {
    for (const NativeSection& section : native_sections) {
        if (id != section.id) {
            continue;
        }
        InstalledModule module;
        module.id = section.id;
        module.label = section.label;
        module.version = section.version;
        module.description = section.description;
        module.permissions = section.permissions;
        module.max_response_bytes = section.max_response_bytes;
        module.max_storage_bytes = section.max_storage_bytes;
        module.enabled = true;
        module.builtin = true;
        return module;
    }
    return std::nullopt;
}

esp_err_t ModuleCatalog::load() {
    std::lock_guard<std::mutex> lock(mutex_);
    const esp_err_t result = load_locked();
    if (result != ESP_OK) {
        ESP_LOGW(tag, "Unable to load the installed modules: %s", esp_err_to_name(result));
    }
    return result;
}

std::vector<InstalledModule> ModuleCatalog::modules() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<InstalledModule> result;
    // Las secciones del firmware: su interfaz esta en el panel y no son
    // paquetes.
    for (const NativeSection& section : native_sections) {
        InstalledModule module;
        module.id = section.id;
        module.label = section.label;
        module.version = section.version;
        module.description = section.description;
        module.permissions = section.permissions;
        module.max_response_bytes = section.max_response_bytes;
        module.max_storage_bytes = section.max_storage_bytes;
        module.enabled = true;
        module.builtin = true;
        result.push_back(std::move(module));
    }
    result.reserve(result.size() + entries_.size());
    for (const Entry& entry : entries_) {
        InstalledModule module;
        std::string error_message;
        if (read_manifest(entry.id, module, error_message) != ESP_OK) {
            // El paquete se borro de LittleFS pero sigue en el registro: se
            // ignora y se limpia al guardar el estado.
            ESP_LOGW(tag, "Ignoring the module %s: %s", entry.id.c_str(),
                     error_message.c_str());
            continue;
        }
        module.enabled = entry.enabled;
        module.builtin = false;
        result.push_back(std::move(module));
    }
    return result;
}

std::optional<InstalledModule> ModuleCatalog::module(const std::string& id) const {
    for (InstalledModule& candidate : modules()) {
        if (candidate.id == id) {
            return candidate;
        }
    }
    return std::nullopt;
}

std::vector<InstalledModule> ModuleCatalog::installed_modules() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<InstalledModule> result;
    for (const Entry& entry : entries_) {
        InstalledModule module;
        std::string error_message;
        if (read_manifest(entry.id, module, error_message) != ESP_OK) {
            continue;
        }
        module.enabled = entry.enabled;
        module.builtin = false;
        result.push_back(std::move(module));
    }
    return result;
}

bool ModuleCatalog::enabled(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto iterator = std::find_if(
        entries_.begin(), entries_.end(),
        [&id](const Entry& entry) { return entry.id == id; });
    if (iterator == entries_.end()) {
        return false;
    }
    return iterator->enabled;
}

esp_err_t ModuleCatalog::install(const std::string& id, std::string& error_message) {
    if (!is_valid_id(id)) {
        error_message = "El identificador del módulo no es válido";
        return ESP_ERR_INVALID_ARG;
    }
    if (is_builtin(id)) {
        // Las secciones del firmware no se instalan: ya estan en el panel.
        error_message = "Ese identificador es una sección del panel";
        return ESP_ERR_INVALID_ARG;
    }

    InstalledModule module;
    const esp_err_t manifest_result = read_manifest(id, module, error_message);
    if (manifest_result != ESP_OK) {
        return manifest_result;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const auto iterator = std::find_if(
        entries_.begin(), entries_.end(),
        [&id](const Entry& entry) { return entry.id == id; });
    if (iterator == entries_.end()) {
        entries_.push_back(Entry{id, true});
    }
    // Al actualizar un paquete ya instalado se conserva su estado: un modulo
    // desactivado no se reactiva solo porque se hayan subido archivos nuevos.

    const esp_err_t result = save_locked();
    if (result != ESP_OK) {
        error_message = "No se pudo guardar el estado de los módulos";
        return result;
    }
    ESP_LOGI(tag, "Module installed: %s (%s)", module.id.c_str(), module.version.c_str());
    return ESP_OK;
}

esp_err_t ModuleCatalog::uninstall(const std::string& id) {
    if (is_builtin(id)) {
        // Los modulos integrados forman parte del firmware: no se quitan.
        return ESP_ERR_INVALID_STATE;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto iterator = std::find_if(
            entries_.begin(), entries_.end(),
            [&id](const Entry& entry) { return entry.id == id; });
        if (iterator == entries_.end()) {
            return ESP_ERR_NOT_FOUND;
        }
        entries_.erase(iterator);
        const esp_err_t result = save_locked();
        if (result != ESP_OK) {
            return result;
        }
    }

    // El paquete se borra despues de quitarlo del registro: si el borrado
    // falla, el modulo ya no aparece en el panel pero sus archivos siguen
    // occupying espacio (se pueden borrar con el gestor de archivos).
    const std::string directory = package_directory(id);
    if (storage_.directory_exists(directory)) {
        const esp_err_t result = storage_.delete_entry(directory, true);
        if (result != ESP_OK) {
            ESP_LOGW(tag, "Unable to delete the package of %s: %s", id.c_str(),
                     esp_err_to_name(result));
        }
    }
    ESP_LOGI(tag, "Module uninstalled: %s", id.c_str());
    return ESP_OK;
}

esp_err_t ModuleCatalog::set_enabled(const std::string& id, bool enabled) {
    if (is_builtin(id)) {
        // El estado de las secciones del panel lo guarda el registro de
        // modulos (PUT /api/modules), no el catalogo de paquetes.
        return ESP_ERR_INVALID_STATE;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto iterator = std::find_if(
        entries_.begin(), entries_.end(),
        [&id](const Entry& entry) { return entry.id == id; });
    if (iterator == entries_.end()) {
        return ESP_ERR_NOT_FOUND;
    }
    iterator->enabled = enabled;
    ESP_LOGI(tag, "Module %s is now %s", id.c_str(), enabled ? "enabled" : "disabled");
    return save_locked();
}

esp_err_t ModuleCatalog::load_locked() {
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open("modcat", NVS_READONLY, &handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        // Todavia no hay catalogo: no hay ningun paquete instalado.
        return ESP_OK;
    }
    if (result != ESP_OK) {
        return result;
    }

    std::size_t size = 0;
    result = nvs_get_blob(handle, "state", nullptr, &size);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        return ESP_OK;
    }
    if (result != ESP_OK || size == 0) {
        nvs_close(handle);
        return result == ESP_OK ? ESP_FAIL : result;
    }

    std::vector<std::uint8_t> serialized(size);
    result = nvs_get_blob(handle, "state", serialized.data(), &size);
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

    const cJSON* modules = cJSON_GetObjectItemCaseSensitive(root.get(), "modules");
    if (modules == nullptr || !cJSON_IsObject(modules)) {
        return ESP_FAIL;
    }

    entries_.clear();
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, modules) {
        if (item->string == nullptr || !is_valid_id(item->string)) {
            continue;
        }
        // Las secciones del firmware no son paquetes: no pueden estar en el
        // catalogo.
        if (is_builtin(item->string)) {
            continue;
        }
        const cJSON* enabled_item = cJSON_GetObjectItemCaseSensitive(item, "enabled");
        const bool enabled = enabled_item != nullptr && cJSON_IsTrue(enabled_item);
        entries_.push_back(Entry{item->string, enabled});
    }

    return ESP_OK;
}

esp_err_t ModuleCatalog::save_locked() const {
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    cJSON* modules = cJSON_AddObjectToObject(root.get(), "modules");
    if (modules == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    for (const Entry& entry : entries_) {
        cJSON* item = cJSON_AddObjectToObject(modules, entry.id.c_str());
        if (item == nullptr || cJSON_AddBoolToObject(item, "enabled", entry.enabled) == nullptr) {
            return ESP_ERR_NO_MEM;
        }
    }

    char* serialized = cJSON_PrintUnformatted(root.get());
    if (serialized == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open("modcat", NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_blob(handle, "state", serialized, std::strlen(serialized));
    }
    if (result == ESP_OK) {
        result = nvs_commit(handle);
    }
    nvs_close(handle);
    cJSON_free(serialized);
    return result;
}

esp_err_t ModuleCatalog::read_manifest(const std::string& id, InstalledModule& module,
                                        std::string& error_message) const {
    // El manifiesto se lee entero con el almacenamiento bloqueado.
    const auto storage_guard = storage_.lock();

    const std::string manifest_path = package_directory(id) + "/module.json";

    FILE* file = nullptr;
    std::size_t size = 0;
    const esp_err_t open_result = storage_.open_file(manifest_path, file, size);
    if (open_result != ESP_OK || file == nullptr) {
        error_message = "El paquete no está subido o no tiene manifiesto";
        return ESP_ERR_NOT_FOUND;
    }

    if (size == 0 || size > maximum_manifest_bytes) {
        std::fclose(file);
        error_message = "El manifiesto tiene un tamaño no válido";
        return ESP_ERR_INVALID_SIZE;
    }

    std::vector<char> content(size + 1, '\0');
    const std::size_t read_bytes = std::fread(content.data(), 1, size, file);
    std::fclose(file);
    if (read_bytes != size) {
        error_message = "No se pudo leer el manifiesto";
        return ESP_FAIL;
    }

    JsonPointer root(cJSON_ParseWithLength(content.data(), size), &cJSON_Delete);
    if (!root) {
        error_message = "El manifiesto no es un JSON válido";
        return ESP_ERR_INVALID_ARG;
    }

    std::string manifest_id;
    std::string version;
    std::string label;
    std::string description;
    std::string type;
    std::string entry;
    std::string style;
    std::string script;
    bool same_origin = false;

    if (!read_optional_string(root.get(), "id", manifest_id) ||
        !read_optional_string(root.get(), "version", version) ||
        !read_optional_string(root.get(), "label", label) ||
        !read_optional_string(root.get(), "description", description) ||
        !read_optional_string(root.get(), "type", type) ||
        !read_optional_string(root.get(), "entry", entry) ||
        !read_optional_string(root.get(), "style", style) ||
        !read_optional_string(root.get(), "script", script) ||
        !read_optional_bool(root.get(), "same_origin", same_origin)) {
        error_message = "El manifiesto tiene campos con el tipo equivocado";
        return ESP_ERR_INVALID_ARG;
    }

    if (manifest_id != id) {
        error_message = "El identificador del manifiesto no coincide con el directorio";
        return ESP_ERR_INVALID_ARG;
    }
    if (same_origin) {
        // El campo ya no se concede: compartir el origen del panel permitiria
        // al paquete leer su token de administracion y su DOM. Se avisa, pero
        // el modulo se carga igual para no dejar de funcionar un paquete que
        // ya estaba instalado.
        ESP_LOGW(tag, "The manifest of %s asks for same_origin, which is no longer granted",
                 id.c_str());
        same_origin = false;
    }
    if (version.empty() || version.size() > maximum_version_length) {
        error_message = "La versión del módulo no es válida";
        return ESP_ERR_INVALID_ARG;
    }
    if (label.empty() || label.size() > maximum_label_length) {
        error_message = "El nombre del módulo no es válido";
        return ESP_ERR_INVALID_ARG;
    }
    if (description.size() > maximum_description_length) {
        error_message = "La descripción del módulo es demasiado larga";
        return ESP_ERR_INVALID_ARG;
    }
    if (type.empty()) {
        type = "frontend";
    }
    if (type != "frontend") {
        error_message =
            "Solo se admiten módulos de interfaz ('frontend'): no hay runtime de scripts";
        return ESP_ERR_INVALID_ARG;
    }
    if (entry.empty()) {
        entry = "index.html";
    }

    // Los ficheros que declara el manifiesto tienen que existir en el paquete.
    const std::string directory = package_directory(id);
    const char* const file_keys[] = {"entry", "style", "script"};
    std::string* const file_values[] = {&entry, &style, &script};
    for (std::size_t index = 0; index < 3; ++index) {
        if (file_values[index]->empty()) {
            continue;
        }
        if (!FileSystemService::is_valid_filename(*file_values[index]) ||
            file_values[index]->find('/') != std::string::npos) {
            error_message = std::string("El fichero declarado en '") + file_keys[index] +
                            "' no tiene un nombre válido";
            return ESP_ERR_INVALID_ARG;
        }
        if (!storage_.file_exists(directory + "/" + *file_values[index])) {
            error_message = std::string("Falta el fichero '") + *file_values[index] + "'";
            return ESP_ERR_INVALID_ARG;
        }
    }

    ModulePermissions permissions;
    const cJSON* permission_list = cJSON_GetObjectItemCaseSensitive(root.get(), "permissions");
    if (permission_list != nullptr) {
        if (!cJSON_IsArray(permission_list)) {
            error_message = "La lista de permisos no es válida";
            return ESP_ERR_INVALID_ARG;
        }
        const cJSON* permission = nullptr;
        cJSON_ArrayForEach(permission, permission_list) {
            if (!cJSON_IsString(permission) || permission->valuestring == nullptr) {
                error_message = "La lista de permisos tiene un elemento no válido";
                return ESP_ERR_INVALID_ARG;
            }
            const std::string name = permission->valuestring;
            if (!is_known_permission(name)) {
                error_message = "Permiso desconocido: " + name;
                return ESP_ERR_INVALID_ARG;
            }
            if (name == "storage") permissions.storage = true;
            if (name == "http") permissions.http = true;
            if (name == "metrics") permissions.metrics = true;
            if (name == "schedule") permissions.schedule = true;
            if (name == "log") permissions.log = true;
            if (name == "bluetooth") permissions.bluetooth = true;
            if (name == "camera") permissions.camera = true;
        }
    }

    std::vector<std::string> allowed_hosts;
    std::size_t max_response_bytes = 65536;
    std::size_t max_storage_bytes = 65536;

    const cJSON* http = cJSON_GetObjectItemCaseSensitive(root.get(), "http");
    if (http != nullptr) {
        if (!cJSON_IsObject(http)) {
            error_message = "La sección 'http' del manifiesto no es válida";
            return ESP_ERR_INVALID_ARG;
        }
        const cJSON* hosts = cJSON_GetObjectItemCaseSensitive(http, "allowed_hosts");
        if (hosts != nullptr) {
            if (!cJSON_IsArray(hosts)) {
                error_message = "La lista de hosts permitidos no es válida";
                return ESP_ERR_INVALID_ARG;
            }
            const cJSON* host = nullptr;
            cJSON_ArrayForEach(host, hosts) {
                if (!cJSON_IsString(host) || host->valuestring == nullptr ||
                    !is_valid_host(host->valuestring)) {
                    error_message = "La lista de hosts permitidos tiene un elemento no válido";
                    return ESP_ERR_INVALID_ARG;
                }
                if (allowed_hosts.size() >= maximum_allowed_hosts) {
                    error_message = "La lista de hosts permitidos es demasiado larga";
                    return ESP_ERR_INVALID_ARG;
                }
                allowed_hosts.emplace_back(host->valuestring);
            }
        }
        const cJSON* limit = cJSON_GetObjectItemCaseSensitive(http, "max_response_bytes");
        if (limit != nullptr) {
            if (!cJSON_IsNumber(limit) || limit->valuedouble < 0 ||
                limit->valuedouble > maximum_limit_bytes) {
                error_message = "El límite de respuesta no es válido";
                return ESP_ERR_INVALID_ARG;
            }
            max_response_bytes = static_cast<std::size_t>(limit->valuedouble);
        }
    }

    const cJSON* storage = cJSON_GetObjectItemCaseSensitive(root.get(), "storage");
    if (storage != nullptr) {
        if (!cJSON_IsObject(storage)) {
            error_message = "La sección 'storage' del manifiesto no es válida";
            return ESP_ERR_INVALID_ARG;
        }
        const cJSON* limit = cJSON_GetObjectItemCaseSensitive(storage, "max_bytes");
        if (limit != nullptr) {
            if (!cJSON_IsNumber(limit) || limit->valuedouble < 0 ||
                limit->valuedouble > maximum_limit_bytes) {
                error_message = "El límite de almacenamiento no es válido";
                return ESP_ERR_INVALID_ARG;
            }
            max_storage_bytes = static_cast<std::size_t>(limit->valuedouble);
        }
    }

    module.id = id;
    module.label = label;
    module.version = version;
    module.description = description;
    module.type = type;
    module.entry = entry;
    module.style = style;
    module.script = script;
    module.permissions = permissions;
    module.allowed_hosts = std::move(allowed_hosts);
    module.max_response_bytes = max_response_bytes;
    module.max_storage_bytes = max_storage_bytes;
    module.same_origin = same_origin;
    return ESP_OK;
}

}  // namespace esp_admin::modules
