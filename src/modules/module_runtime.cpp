#include "modules/module_runtime.h"

#include "app_config.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// sdkconfig.h va primero: esp_http_client.h decide con la macro
// CONFIG_ESP_HTTP_CLIENT_SAVE_RESPONSE_HEADERS si declara la funcion que
// devuelve las cabeceras de la respuesta.
#include "sdkconfig.h"

#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "mbedtls/base64.h"

namespace esp_admin::modules {
namespace {

constexpr char tag[] = "module-rt";

using JsonPointer = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

constexpr std::size_t maximum_parameters_bytes = 16384;
// Un script es un parametro mas: el limite del cuerpo de la peticion manda.
constexpr std::size_t maximum_script_bytes = maximum_parameters_bytes;
// Tope de ejecucion de un script: mas tiempo solo bloquea el servidor HTTP.
constexpr std::uint32_t maximum_script_timeout_ms = 30000;
constexpr std::size_t maximum_storage_file_bytes = 32768;
constexpr std::size_t maximum_in_memory_response_bytes = 65536;
constexpr std::size_t maximum_request_headers = 8;
// El limite es generoso porque las cabeceras de WS-Security de ONVIF
// (UsernameToken con nonce y sello de tiempo) ocupan varios cientos de
// caracteres.
constexpr std::size_t maximum_header_length = 1024;
constexpr std::size_t maximum_request_body_bytes = 4096;
constexpr int request_timeout_ms = 10000;

const char* const supported_actions[] = {
    "storage.list", "storage.read", "storage.write", "storage.delete",
    "http.request",  "metrics.read", "schedule.list", "log.write",
    "bluetooth.status", "camera.discover", "camera.rtsp_probe", "camera.capture",
    "script.run",
};

std::string to_lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    return value;
}

std::optional<std::string> json_string(const cJSON* object, const char* key) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsString(item) || item->valuestring == nullptr) {
        return std::nullopt;
    }
    return std::string(item->valuestring);
}

InvokeResult failure(InvokeStatus status, const char* code, const std::string& message) {
    InvokeResult result;
    result.status = status;
    result.error_code = code;
    result.error_message = message;
    return result;
}

InvokeResult success_with(std::string data) {
    InvokeResult result;
    result.status = InvokeStatus::Ok;
    result.data = std::move(data);
    return result;
}

// Serializa un objeto cJSON y lo devuelve como texto.
std::string serialize(const cJSON* object) {
    if (object == nullptr) {
        return "{}";
    }
    char* serialized = cJSON_PrintUnformatted(object);
    if (serialized == nullptr) {
        return "{}";
    }
    std::string result(serialized);
    cJSON_free(serialized);
    return result;
}

// Tamano exacto que ocupa un texto al escaparlo como cadena JSON.
std::size_t json_escaped_size(std::string_view text) {
    std::size_t size = 0;
    for (const char raw : text) {
        const unsigned char character = static_cast<unsigned char>(raw);
        if (character == '"' || character == '\\' || character == '\b' || character == '\f' ||
            character == '\n' || character == '\r' || character == '\t') {
            size += 2;
        } else if (character < 0x20) {
            size += 6;
        } else {
            ++size;
        }
    }
    return size;
}

// Copia un texto al JSON final escapando lo que la especificacion exige.
void append_json_escaped(std::string& output, std::string_view text) {
    for (const char raw : text) {
        const unsigned char character = static_cast<unsigned char>(raw);
        switch (character) {
            case '"':
                output += "\\\"";
                break;
            case '\\':
                output += "\\\\";
                break;
            case '\b':
                output += "\\b";
                break;
            case '\f':
                output += "\\f";
                break;
            case '\n':
                output += "\\n";
                break;
            case '\r':
                output += "\\r";
                break;
            case '\t':
                output += "\\t";
                break;
            default:
                if (character < 0x20) {
                    char escaped[7];
                    std::snprintf(escaped, sizeof escaped, "\\u%04x", character);
                    output += escaped;
                } else {
                    output += raw;
                }
                break;
        }
    }
}

// Tamano de un bloque en base64 (con relleno).
std::size_t base64_size(std::size_t raw_size) { return ((raw_size + 2) / 3) * 4; }

// Valida UTF-8 mientras llega el cuerpo: una secuencia multibyte puede
// quedar partida entre dos lecturas, asi que los bytes incompletos se
// guardan hasta el bloque siguiente.
class Utf8Stream {
public:
    // Devuelve false si el texto no es UTF-8 valido. En `output` deja los
    // bytes que ya forman secuencias completas.
    bool feed(const char* data, std::size_t size, std::string& output) {
        std::size_t index = 0;
        while (index < size) {
            const unsigned char byte = static_cast<unsigned char>(data[index]);
            if (pending_length_ > 0) {
                if ((byte & 0xc0) != 0x80) {
                    return false;
                }
                pending_[pending_length_++] = static_cast<char>(byte);
                ++index;
                if (pending_length_ == expected_length_) {
                    output.append(pending_, pending_length_);
                    pending_length_ = 0;
                }
                continue;
            }
            if (byte < 0x80) {
                output.push_back(static_cast<char>(byte));
                ++index;
                continue;
            }
            if ((byte & 0xe0) == 0xc0) {
                expected_length_ = 2;
            } else if ((byte & 0xf0) == 0xe0) {
                expected_length_ = 3;
            } else if ((byte & 0xf8) == 0xf0) {
                expected_length_ = 4;
            } else {
                return false;
            }
            pending_[0] = static_cast<char>(byte);
            pending_length_ = 1;
            ++index;
        }
        return true;
    }

    // Queda una secuencia a medias (solo vale si el cuerpo se corto).
    bool pending() const { return pending_length_ > 0; }

private:
    char pending_[4] = {};
    std::size_t pending_length_ = 0;
    std::size_t expected_length_ = 0;
};

std::string base64_encode(const std::string& data) {
    if (data.empty()) {
        return {};
    }
    std::size_t output_size = 0;
    if (mbedtls_base64_encode(nullptr, 0, &output_size,
                              reinterpret_cast<const unsigned char*>(data.data()), data.size()) != 0) {
        return {};
    }
    std::string encoded(output_size, '\0');
    if (mbedtls_base64_encode(reinterpret_cast<unsigned char*>(encoded.data()), encoded.size(),
                              &output_size,
                              reinterpret_cast<const unsigned char*>(data.data()), data.size()) != 0) {
        return {};
    }
    encoded.resize(output_size);
    return encoded;
}

// Decodifica texto en base64. Devuelve false si el texto no es base64 valido.
bool base64_decode(const std::string& encoded, std::string& decoded) {
    if (encoded.empty()) {
        decoded.clear();
        return true;
    }
    std::size_t output_size = 0;
    if (mbedtls_base64_decode(nullptr, 0, &output_size,
                              reinterpret_cast<const unsigned char*>(encoded.data()),
                              encoded.size()) != 0) {
        return false;
    }
    std::string buffer(output_size, '\0');
    if (mbedtls_base64_decode(reinterpret_cast<unsigned char*>(buffer.data()), buffer.size(),
                              &output_size,
                              reinterpret_cast<const unsigned char*>(encoded.data()),
                              encoded.size()) != 0) {
        return false;
    }
    buffer.resize(output_size);
    decoded = std::move(buffer);
    return true;
}

struct ParsedUrl {
    std::string scheme;
    std::string host;
    std::uint16_t port{0};
    std::string path;
};

std::optional<ParsedUrl> parse_url(const std::string& url) {
    if (url.size() > 512) {
        return std::nullopt;
    }
    const std::size_t scheme_end = url.find("://");
    if (scheme_end == std::string::npos) {
        return std::nullopt;
    }

    ParsedUrl parsed;
    parsed.scheme = to_lower(url.substr(0, scheme_end));
    if (parsed.scheme != "http" && parsed.scheme != "https") {
        return std::nullopt;
    }

    const std::size_t authority_start = scheme_end + 3;
    const std::size_t path_start = url.find('/', authority_start);
    std::string authority = url.substr(
        authority_start, path_start == std::string::npos ? std::string::npos : path_start - authority_start);
    parsed.path = path_start == std::string::npos ? "/" : url.substr(path_start);

    // Se descarta cualquier informacion de usuario: las credenciales en la
    // URL no forman parte del protocolo del modulo.
    const std::size_t at = authority.rfind('@');
    if (at != std::string::npos) {
        authority = authority.substr(at + 1);
    }

    const std::size_t colon = authority.rfind(':');
    if (colon != std::string::npos && authority.find(']') == std::string::npos) {
        const std::string port_text = authority.substr(colon + 1);
        if (port_text.empty() ||
            port_text.find_first_not_of("0123456789") != std::string::npos) {
            return std::nullopt;
        }
        const long port = std::strtol(port_text.c_str(), nullptr, 10);
        if (port <= 0 || port > 65535) {
            return std::nullopt;
        }
        parsed.port = static_cast<std::uint16_t>(port);
        authority = authority.substr(0, colon);
    }

    if (authority.size() >= 2 && authority.front() == '[' && authority.back() == ']') {
        authority = authority.substr(1, authority.size() - 2);
    }
    if (authority.empty()) {
        return std::nullopt;
    }
    parsed.host = to_lower(authority);
    return parsed;
}

// Los modulos integrados guardan en su configuracion privada los hosts a los
// que pueden acceder: el administrador los introduce desde la interfaz del
// modulo. Los paquetes instalados se rigen solo por su manifiesto.
std::vector<std::string> read_allowed_hosts(const FileSystemService& storage,
                                             const SectionStore& sections,
                                             const std::string& module_id) {
    std::vector<std::string> hosts;
    std::string content;

    // Los documentos JSON de las secciones del panel viven en NVS. La copia en
    // LittleFS solo se consulta si la migracion aun no ha pasado por esta
    // seccion (o si la seccion no existe y nunca se guardo nada).
    const std::optional<std::string> stored = sections.read(module_id, "allowed_hosts.json");
    if (stored.has_value()) {
        content = *stored;
    } else {
        const std::string path =
            ModuleCatalog::data_directory(module_id) + "/allowed_hosts.json";
        const auto storage_guard = storage.lock();

        FILE* file = nullptr;
        std::size_t size = 0;
        if (storage.open_file(path, file, size) != ESP_OK || file == nullptr) {
            return hosts;
        }
        if (size == 0 || size > 4096) {
            std::fclose(file);
            return hosts;
        }
        content.assign(size, '\0');
        const std::size_t read = std::fread(content.data(), 1, size, file);
        std::fclose(file);
        content.resize(read);
    }

    JsonPointer root(cJSON_ParseWithLength(content.data(), content.size()), &cJSON_Delete);
    if (!root || !cJSON_IsArray(root.get())) {
        return hosts;
    }
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, root.get()) {
        if (!cJSON_IsString(item) || item->valuestring == nullptr) {
            continue;
        }
        hosts.emplace_back(item->valuestring);
    }
    return hosts;
}

bool host_is_allowed(const FileSystemService& storage, const SectionStore& sections,
                     const InstalledModule& module, const std::string& host) {
    for (const std::string& candidate : module.allowed_hosts) {
        if (to_lower(candidate) == host) {
            return true;
        }
    }
    if (!module.builtin) {
        return false;
    }
    for (const std::string& candidate : read_allowed_hosts(storage, sections, module.id)) {
        if (to_lower(candidate) == host) {
            return true;
        }
    }
    return false;
}

// Suma los bytes usados por los datos privados del modulo.
std::size_t storage_used_bytes(const FileSystemService& storage, const std::string& directory) {
    std::vector<FileInfo> entries;
    if (storage.list_directory(directory, entries) != ESP_OK) {
        return 0;
    }
    std::size_t total = 0;
    for (const FileInfo& entry : entries) {
        if (entry.directory) {
            total += storage_used_bytes(storage, entry.path);
        } else {
            total += entry.size;
        }
    }
    return total;
}

}  // namespace

ModuleRuntime::ModuleRuntime(ModuleCatalog& catalog, ModuleService& modules,
                             FileSystemService& storage, SystemMetrics& metrics,
                             scheduler::SchedulerService& scheduler,
                             bluetooth::BluetoothService& bluetooth,
                             camera::CameraService& camera, SectionStore& sections,
                             scripting::QuickJsService& scripting)
    : catalog_(catalog),
      modules_(modules),
      storage_(storage),
      metrics_(metrics),
      scheduler_(scheduler),
      bluetooth_(bluetooth),
      camera_(camera),
      sections_(sections),
      scripting_(scripting) {}

const char* const* ModuleRuntime::actions(std::size_t& count) {
    count = sizeof(supported_actions) / sizeof(supported_actions[0]);
    return supported_actions;
}

InvokeResult ModuleRuntime::invoke(const std::string& module_id, const std::string& action,
                                   const std::string& params_json) {
    if (!ModuleCatalog::is_valid_id(module_id)) {
        return failure(InvokeStatus::ModuleNotFound, "unknown_module",
                       "El módulo indicado no existe");
    }

    const std::optional<InstalledModule> module = catalog_.module(module_id);
    if (!module.has_value()) {
        return failure(InvokeStatus::ModuleNotFound, "unknown_module",
                       "El módulo indicado no está instalado");
    }
    // El estado de las secciones del panel lo guarda el registro de modulos
    // del panel (no son paquetes instalados).
    const bool enabled =
        module->builtin ? modules_.enabled(module_id) : module->enabled;
    if (!enabled) {
        return failure(InvokeStatus::ModuleDisabled, "module_disabled",
                       "El módulo está desactivado");
    }

    if (params_json.size() > maximum_parameters_bytes) {
        return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                       "Los parámetros de la acción son demasiado grandes");
    }

    JsonPointer params(cJSON_ParseWithLength(params_json.data(), params_json.size()), &cJSON_Delete);
    if (!params) {
        params = JsonPointer(cJSON_CreateObject(), &cJSON_Delete);
    }
    if (!cJSON_IsObject(params.get())) {
        return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                       "Los parámetros de la acción deben ser un objeto JSON");
    }

    // El permiso se comprueba antes de ejecutar nada.
    const bool needs_storage = action.rfind("storage.", 0) == 0;
    const bool needs_http = action.rfind("http.", 0) == 0;
    const bool needs_metrics = action.rfind("metrics.", 0) == 0;
    const bool needs_schedule = action.rfind("schedule.", 0) == 0;
    const bool needs_log = action.rfind("log.", 0) == 0;
    const bool needs_bluetooth = action.rfind("bluetooth.", 0) == 0;
    const bool needs_camera = action.rfind("camera.", 0) == 0;
    // Un script no necesita permiso propio: el puente solo deja pedir las
    // acciones que el manifiesto ya permite, y cada una se comprueba alli.
    const bool needs_script = action == "script.run";

    // La accion tiene que existir: si no, se informa antes de mirar los
    // permisos o los parametros.
    bool known_action = false;
    for (const char* candidate : supported_actions) {
        if (action == candidate) {
            known_action = true;
            break;
        }
    }
    if (!known_action) {
        return failure(InvokeStatus::InvalidAction, "unknown_action",
                       "La acción no existe");
    }

    const bool permitted = (needs_storage && module->permissions.storage) ||
                           (needs_http && module->permissions.http) ||
                           (needs_metrics && module->permissions.metrics) ||
                           (needs_schedule && module->permissions.schedule) ||
                           (needs_log && module->permissions.log) ||
                           (needs_bluetooth && module->permissions.bluetooth) ||
                           (needs_camera && module->permissions.camera) || needs_script;
    if (!permitted) {
        return failure(InvokeStatus::PermissionDenied, "module_permission_denied",
                       "El módulo no declara el permiso necesario para esta acción");
    }

    if (needs_storage) {
        return invoke_storage(*module, action, params.get());
    }
    if (needs_http) {
        return invoke_http(*module, action, params.get());
    }
    if (needs_metrics) {
        return invoke_metrics(*module, action, params.get());
    }
    if (needs_schedule) {
        return invoke_schedule(*module, action, params.get());
    }
    if (needs_bluetooth) {
        return invoke_bluetooth(*module, action, params.get());
    }
    if (needs_camera) {
        return invoke_camera(*module, action, params.get());
    }
    if (needs_script) {
        return invoke_script(*module, params.get());
    }
    return invoke_log(*module, action, params.get());
}

InvokeResult ModuleRuntime::invoke_storage(const InstalledModule& module, const std::string& action,
                                           const cJSON* params) {
    const std::string directory = ModuleCatalog::data_directory(module.id);
    // Las secciones del panel (cameras, bluetooth) guardan sus documentos
    // (JSON) en NVS; los ficheros binarios (instantaneas, buzon de Bluetooth)
    // siguen en el area privada del firmware.
    const bool builtin = ModuleCatalog::is_builtin(module.id);

    if (action == "storage.list") {
        // La ruta es opcional: sin ella se lista la raiz del directorio
        // privado del modulo (donde viven sus documentos).
        std::string target = directory;
        const std::optional<std::string> relative = json_string(params, "path");
        if (relative.has_value() && !relative->empty()) {
            const std::optional<std::string> full =
                ModuleCatalog::resolve_data_path(module.id, *relative);
            if (!full.has_value()) {
                return failure(InvokeStatus::InvalidParameters, "invalid_path",
                               "La ruta no es válida o sale del directorio del módulo");
            }
            target = *full;
        }

        std::vector<FileInfo> entries;
        const esp_err_t result = storage_.list_directory(target, entries);
        if (result != ESP_OK && result != ESP_ERR_NOT_FOUND) {
            return failure(InvokeStatus::Failed, "storage_error",
                           "No se pudo listar el almacenamiento del módulo");
        }

        JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
        cJSON* array = cJSON_AddArrayToObject(root.get(), "files");
        // Los documentos de la seccion viven en la raiz de su almacenamiento.
        if (builtin && target == directory) {
            for (const SectionStore::Document& document : sections_.documents(module.id)) {
                cJSON* item = cJSON_CreateObject();
                cJSON_AddStringToObject(item, "name", document.name.c_str());
                cJSON_AddStringToObject(
                    item, "path", FileSystemService::join_path(directory, document.name).c_str());
                cJSON_AddNumberToObject(item, "size", static_cast<double>(document.size));
                cJSON_AddBoolToObject(item, "directory", false);
                cJSON_AddItemToArray(array, item);
            }
        }
        for (const FileInfo& entry : entries) {
            // Los documentos JSON ya estan en NVS: la copia antigua de
            // LittleFS no se lista.
            if (builtin && target == directory && !entry.directory &&
                SectionStore::is_document_name(entry.name)) {
                continue;
            }
            cJSON* item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "name", entry.name.c_str());
            cJSON_AddStringToObject(item, "path", entry.path.c_str());
            cJSON_AddNumberToObject(item, "size", static_cast<double>(entry.size));
            cJSON_AddBoolToObject(item, "directory", entry.directory);
            cJSON_AddItemToArray(array, item);
        }
        return success_with(serialize(root.get()));
    }

    const std::optional<std::string> relative = json_string(params, "path");
    if (!relative.has_value()) {
        return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                       "Falta el parámetro 'path'");
    }

    // Los documentos de las secciones del panel van a NVS.
    if (builtin && SectionStore::is_document_name(*relative)) {
        return invoke_section_document(module, action, params, *relative);
    }

    const std::optional<std::string> full = ModuleCatalog::resolve_data_path(module.id, *relative);
    if (!full.has_value()) {
        return failure(InvokeStatus::InvalidParameters, "invalid_path",
                       "La ruta no es válida o sale del directorio del módulo");
    }

    if (action == "storage.read") {
        const auto storage_guard = storage_.lock();

        FILE* file = nullptr;
        std::size_t size = 0;
        const esp_err_t open_result = storage_.open_file(*full, file, size);
        if (open_result == ESP_ERR_NOT_FOUND) {
            // El documento aun no existe: es un 404, no un fallo del servidor.
            return failure(InvokeStatus::NotFound, "not_found", "El fichero no existe");
        }
        if (open_result != ESP_OK || file == nullptr) {
            return failure(InvokeStatus::Failed, "storage_error",
                           "No se pudo abrir el fichero");
        }
        if (size > maximum_storage_file_bytes) {
            std::fclose(file);
            return failure(InvokeStatus::Failed, "file_too_large",
                           "El fichero es demasiado grande para leerlo de una vez");
        }
        std::string content(size, '\0');
        const std::size_t read = std::fread(content.data(), 1, size, file);
        std::fclose(file);
        content.resize(read);

        JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
        const cJSON* binary = cJSON_GetObjectItemCaseSensitive(params, "base64");
        if (cJSON_IsTrue(binary)) {
            cJSON_AddStringToObject(root.get(), "content_base64", base64_encode(content).c_str());
        } else {
            cJSON_AddStringToObject(root.get(), "content", content.c_str());
        }
        cJSON_AddNumberToObject(root.get(), "size", static_cast<double>(read));
        return success_with(serialize(root.get()));
    }

    if (action == "storage.write") {
        const auto storage_guard = storage_.lock();

        // El contenido puede llegar como texto o como base64 (ficheros
        // binarios, como las instantáneas de una cámara).
        std::string payload;
        const std::optional<std::string> encoded = json_string(params, "content_base64");
        if (encoded.has_value()) {
            if (!base64_decode(*encoded, payload)) {
                return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                               "El contenido en base64 no es válido");
            }
        } else {
            const std::optional<std::string> content = json_string(params, "content");
            if (!content.has_value()) {
                return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                               "Falta el parámetro 'content'");
            }
            payload = *content;
        }
        if (payload.size() > maximum_storage_file_bytes) {
            return failure(InvokeStatus::InvalidParameters, "file_too_large",
                           "El contenido es demasiado grande");
        }

        const cJSON* append_item = cJSON_GetObjectItemCaseSensitive(params, "append");
        const bool append = cJSON_IsTrue(append_item);

        if (append) {
            FILE* file = nullptr;
            std::size_t size = 0;
            if (storage_.open_file(*full, file, size) == ESP_OK && file != nullptr) {
                if (size + payload.size() > maximum_storage_file_bytes) {
                    std::fclose(file);
                    return failure(InvokeStatus::InvalidParameters, "file_too_large",
                                   "El fichero superaría el tamaño máximo");
                }
                std::string previous(size, '\0');
                const std::size_t read = std::fread(previous.data(), 1, size, file);
                std::fclose(file);
                previous.resize(read);
                payload = previous + payload;
            }
        }

        // Cuota de almacenamiento declarada en el manifiesto. Si el fichero
        // ya existe, su tamaño anterior no cuenta: se va a replacing.
        const std::size_t used = storage_used_bytes(storage_, directory);
        std::size_t previous_size = 0;
        FILE* previous_file = nullptr;
        std::size_t previous_length = 0;
        if (storage_.open_file(*full, previous_file, previous_length) == ESP_OK &&
            previous_file != nullptr) {
            previous_size = previous_length;
            std::fclose(previous_file);
        }
        if (used - previous_size + payload.size() > module.max_storage_bytes) {
            return failure(InvokeStatus::Failed, "storage_quota_exceeded",
                           "El módulo ha superado la cuota de almacenamiento del manifiesto");
        }

        TemporaryUpload upload;
        esp_err_t result = storage_.begin_upload(*full, upload);
        if (result != ESP_OK) {
            return failure(InvokeStatus::Failed, "storage_error",
                           "No se pudo preparar la escritura del fichero");
        }
        if (!payload.empty()) {
            result = upload.write(payload.data(), payload.size());
            if (result != ESP_OK) {
                return failure(InvokeStatus::Failed, "storage_error",
                               "No se pudo escribir el fichero");
            }
        }
        result = upload.commit();
        if (result != ESP_OK) {
            return failure(InvokeStatus::Failed, "storage_error",
                           "No se pudo guardar el fichero");
        }

        JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
        cJSON_AddNumberToObject(root.get(), "size", static_cast<double>(payload.size()));
        cJSON_AddStringToObject(root.get(), "path", relative->c_str());
        return success_with(serialize(root.get()));
    }

    if (action == "storage.delete") {
        // La carpeta "modules/" esta protegida para el gestor de archivos del
        // panel (los paquetes se borran desde el catalogo), pero el propio
        // modulo si puede borrar sus datos privados. La ruta ya ha sido
        // resuelta dentro de "modules/<id>/data/".
        const esp_err_t result = storage_.delete_entry(*full, true);
        if (result == ESP_ERR_NOT_FOUND) {
            return failure(InvokeStatus::NotFound, "not_found", "El fichero no existe");
        }
        if (result != ESP_OK) {
            return failure(InvokeStatus::Failed, "storage_error",
                           "No se pudo borrar el fichero");
        }
        JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
        cJSON_AddBoolToObject(root.get(), "deleted", true);
        return success_with(serialize(root.get()));
    }

    return failure(InvokeStatus::InvalidAction, "unknown_action", "La acción no existe");
}

InvokeResult ModuleRuntime::invoke_section_document(const InstalledModule& module,
                                                    const std::string& action, const cJSON* params,
                                                    const std::string& name) {
    if (action == "storage.read") {
        const std::optional<std::string> content = sections_.read(module.id, name);
        if (!content.has_value()) {
            // El documento aun no existe: es un 404, no un fallo del servidor.
            return failure(InvokeStatus::NotFound, "not_found", "El documento no existe");
        }

        JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
        const cJSON* binary = cJSON_GetObjectItemCaseSensitive(params, "base64");
        if (cJSON_IsTrue(binary)) {
            cJSON_AddStringToObject(root.get(), "content_base64",
                                    base64_encode(*content).c_str());
        } else {
            cJSON_AddStringToObject(root.get(), "content", content->c_str());
        }
        cJSON_AddNumberToObject(root.get(), "size", static_cast<double>(content->size()));
        return success_with(serialize(root.get()));
    }

    if (action == "storage.write") {
        std::string payload;
        const std::optional<std::string> encoded = json_string(params, "content_base64");
        if (encoded.has_value()) {
            if (!base64_decode(*encoded, payload)) {
                return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                               "El contenido en base64 no es válido");
            }
        } else {
            const std::optional<std::string> content = json_string(params, "content");
            if (!content.has_value()) {
                return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                               "Falta el parámetro 'content'");
            }
            payload = *content;
        }

        // Cuota de la seccion: los documentos de NVS mas los ficheros binarios
        // del area privada.
        const std::string directory = ModuleCatalog::data_directory(module.id);
        const std::size_t used = sections_.used_bytes(module.id) +
                                 storage_used_bytes(storage_, directory);
        std::size_t previous_size = 0;
        const std::optional<std::string> previous = sections_.read(module.id, name);
        if (previous.has_value()) {
            previous_size = previous->size();
        }
        if (used - previous_size + payload.size() > module.max_storage_bytes) {
            return failure(InvokeStatus::InvalidParameters, "storage_quota_exceeded",
                           "La sección ha superado su cuota de almacenamiento");
        }

        const esp_err_t result = sections_.write(module.id, name, payload);
        if (result == ESP_ERR_INVALID_SIZE) {
            return failure(InvokeStatus::InvalidParameters, "storage_quota_exceeded",
                           "El documento no cabe en el almacenamiento de la sección");
        }
        if (result != ESP_OK) {
            return failure(InvokeStatus::Failed, "storage_error",
                           "No se pudo guardar el documento");
        }

        JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
        cJSON_AddNumberToObject(root.get(), "size", static_cast<double>(payload.size()));
        cJSON_AddStringToObject(root.get(), "path", name.c_str());
        return success_with(serialize(root.get()));
    }

    if (action == "storage.delete") {
        const esp_err_t result = sections_.erase(module.id, name);
        if (result == ESP_ERR_NOT_FOUND) {
            return failure(InvokeStatus::NotFound, "not_found", "El documento no existe");
        }
        if (result != ESP_OK) {
            return failure(InvokeStatus::Failed, "storage_error",
                           "No se pudo borrar el documento");
        }
        JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
        cJSON_AddBoolToObject(root.get(), "deleted", true);
        return success_with(serialize(root.get()));
    }

    return failure(InvokeStatus::InvalidAction, "unknown_action", "La acción no existe");
}

InvokeResult ModuleRuntime::invoke_http(const InstalledModule& module, const std::string& action,
                                        const cJSON* params) {
    if (action != "http.request") {
        return failure(InvokeStatus::InvalidAction, "unknown_action", "La acción no existe");
    }

    const std::optional<std::string> url = json_string(params, "url");
    if (!url.has_value()) {
        return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                       "Falta el parámetro 'url'");
    }
    const std::optional<ParsedUrl> parsed = parse_url(*url);
    if (!parsed.has_value()) {
        return failure(InvokeStatus::InvalidParameters, "invalid_url",
                       "La URL no es válida o no usa http/https");
    }
    if (!host_is_allowed(storage_, sections_, module, parsed->host)) {
        return failure(InvokeStatus::PermissionDenied, "host_not_allowed",
                       "El módulo no puede acceder a ese host");
    }

    const std::optional<std::string> method_name = json_string(params, "method");
    const std::string method = method_name.value_or("GET");
    esp_http_client_method_t http_method = HTTP_METHOD_GET;
    if (method == "GET") {
        http_method = HTTP_METHOD_GET;
    } else if (method == "POST") {
        http_method = HTTP_METHOD_POST;
    } else if (method == "PUT") {
        http_method = HTTP_METHOD_PUT;
    } else if (method == "DELETE") {
        http_method = HTTP_METHOD_DELETE;
    } else if (method == "HEAD") {
        http_method = HTTP_METHOD_HEAD;
    } else {
        return failure(InvokeStatus::InvalidParameters, "invalid_method",
                       "El método HTTP no está permitido");
    }

    const std::optional<std::string> body = json_string(params, "body");
    if (body.has_value() && body->size() > maximum_request_body_bytes) {
        return failure(InvokeStatus::InvalidParameters, "body_too_large",
                       "El cuerpo de la petición es demasiado grande");
    }

    const std::optional<std::string> save_as = json_string(params, "save_as");
    std::optional<std::string> save_path;
    TemporaryUpload upload;
    // Al salir del ambito, el temporal se cierra y, si no se ha publicado, se
    // borra con el bloqueo del almacenamiento tomado: su limpieza tambien es
    // una operacion sobre LittleFS.
    struct UploadCleanup {
        FileSystemService& storage;
        TemporaryUpload& upload;
        ~UploadCleanup() {
            const auto storage_guard = storage.lock();
            upload = TemporaryUpload{};
        }
    } upload_cleanup{storage_, upload};
    if (save_as.has_value() && !save_as->empty()) {
        const std::optional<std::string> full =
            ModuleCatalog::resolve_data_path(module.id, *save_as);
        if (!full.has_value()) {
            return failure(InvokeStatus::InvalidParameters, "invalid_path",
                           "La ruta de guardado no es válida");
        }
        save_path = full;
        const auto storage_guard = storage_.lock();
        const esp_err_t upload_result = storage_.begin_upload(*full, upload);
        if (upload_result != ESP_OK) {
            return failure(InvokeStatus::Failed, "storage_error",
                           "No se pudo preparar el fichero de destino");
        }
    }

    esp_http_client_config_t configuration{};
    configuration.url = url->c_str();
    configuration.timeout_ms = request_timeout_ms;
    configuration.disable_auto_redirect = true;
    configuration.keep_alive_enable = false;
    configuration.method = http_method;
    // Buffer de recepcion mas pequeno: el cuerpo se lee en bloques de 1 KB y
    // cada KB cuenta en el heap cuando la respuesta se devuelve en memoria.
    configuration.buffer_size = 2048;

    esp_http_client_handle_t client = esp_http_client_init(&configuration);
    if (client == nullptr) {
        return failure(InvokeStatus::Failed, "http_error", "No se pudo crear el cliente HTTP");
    }

    struct ClientGuard {
        esp_http_client_handle_t handle;
        ~ClientGuard() { esp_http_client_cleanup(handle); }
    } guard{client};

    // Cabeceras adicionales (como la autenticacion de una camara).
    const cJSON* headers = cJSON_GetObjectItemCaseSensitive(params, "headers");
    if (headers != nullptr) {
        if (!cJSON_IsObject(headers)) {
            return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                           "Las cabeceras deben ser un objeto JSON");
        }
        std::size_t count = 0;
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, headers) {
            if (item->string == nullptr || count >= maximum_request_headers) {
                continue;
            }
            ++count;
            if (!cJSON_IsString(item) || item->valuestring == nullptr) {
                continue;
            }
            if (std::strlen(item->string) > maximum_header_length ||
                std::strlen(item->valuestring) > maximum_header_length) {
                continue;
            }
            esp_http_client_set_header(client, item->string, item->valuestring);
        }
    }

    // Se usa la API nativa del cliente (open -> write -> fetch_headers ->
    // read) y no esp_http_client_perform(): en modo bloqueante el cliente
    // consume el cuerpo de la respuesta y solo lo entrega en el evento
    // HTTP_EVENT_ON_DATA, de modo que esp_http_client_read() no devolveria
    // nada. La API nativa ademas permite volcar la respuesta a fichero sin
    // guardarla antes en memoria.
    const int body_length = body.has_value() ? static_cast<int>(body->size()) : 0;
    if (body_length > 0) {
        // Si el modulo no indica el tipo de contenido, se usa el de un
        // formulario, que es lo que hacia esp_http_client_set_post_field().
        char* request_content_type = nullptr;
        if (esp_http_client_get_header(client, "Content-Type", &request_content_type) != ESP_OK ||
            request_content_type == nullptr) {
            esp_http_client_set_header(client, "Content-Type",
                                       "application/x-www-form-urlencoded");
        }
    }

    const esp_err_t open_result = esp_http_client_open(client, body_length);
    if (open_result != ESP_OK) {
        ESP_LOGW(tag, "Module %s: cannot send the request to %s: %s", module.id.c_str(),
                 url->c_str(), esp_err_to_name(open_result));
        // El nombre del error de ESP-IDF distingue un host inalcanzable
        // (ESP_ERR_HTTP_CONNECT) de un fallo de memoria o de TLS.
        return failure(InvokeStatus::Failed, "http_error",
                       std::string("No se pudo completar la petición HTTP (") +
                           esp_err_to_name(open_result) + ")");
    }

    if (body_length > 0) {
        int written = 0;
        while (written < body_length) {
            const int chunk =
                esp_http_client_write(client, body->data() + written, body_length - written);
            if (chunk <= 0) {
                ESP_LOGW(tag, "Module %s: cannot send the body to %s", module.id.c_str(),
                         url->c_str());
                return failure(InvokeStatus::Failed, "http_error",
                               "No se pudo enviar el cuerpo de la petición");
            }
            written += chunk;
        }
    }

    const int64_t header_result = esp_http_client_fetch_headers(client);
    if (header_result < 0) {
        ESP_LOGW(tag, "Module %s: no response headers from %s", module.id.c_str(),
                 url->c_str());
        return failure(
            InvokeStatus::Failed, "http_error",
            std::string("No se pudo completar la petición HTTP (") +
                esp_err_to_name(static_cast<esp_err_t>(header_result)) + ")");
    }

    const int status_code = esp_http_client_get_status_code(client);
    const std::int64_t content_length = esp_http_client_get_content_length(client);
    if (content_length > static_cast<std::int64_t>(module.max_response_bytes)) {
        return failure(InvokeStatus::Failed, "response_too_large",
                       "La respuesta supera el límite del manifiesto");
    }

    const cJSON* binary = cJSON_GetObjectItemCaseSensitive(params, "binary");
    const bool wants_binary = cJSON_IsTrue(binary);
    // El texto se escapa directamente al JSON final: una sola reserva grande
    // en vez de dos (cuerpo y resultado), que es lo que fallaba cuando el
    // heap quedaba fragmentado. El binario y save_as guardan el cuerpo tal
    // cual.
    const bool text_stream = !save_path.has_value() && !wants_binary;

    std::string payload;
    std::string result;
    // Bloque de texto ya validado, reutilizado en cada lectura (su reserva
    // se hace una sola vez).
    std::string chunk;
    Utf8Stream utf8;
    bool text_valid = true;
    std::size_t text_capacity = 0;
    std::size_t total = 0;
    bool truncated = false;
    char buffer[1024];
    // Limite real de la respuesta que se devuelve en memoria: ademas del
    // limite fijo, nunca se reserva mas de lo que el heap puede dar. ESP-IDF
    // compila sin excepciones: un std::bad_alloc aborta el proceso, asi que
    // hay que quedarse corto antes.
    std::size_t inline_limit = maximum_in_memory_response_bytes;
    if (!save_path.has_value()) {
        const std::size_t available = heap_caps_get_free_size(MALLOC_CAP_8BIT);
        const std::size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
        constexpr std::size_t allocation_margin = 4096;
        inline_limit = available > allocation_margin
                           ? std::min<std::size_t>(inline_limit, available - allocation_margin)
                           : 0;
        if (text_stream) {
            // Una sola reserva para todo el cuerpo escapado. Se limita al
            // mayor bloque contiguo con margen: si luego hay que crecer,
            // puede no haber sitio y el proceso abortaria. Lo que no quepa se
            // corta y se marca truncated.
            constexpr std::size_t text_margin = 1024;
            text_capacity = largest > text_margin ? largest - text_margin : 0;
            text_capacity = std::min(text_capacity, inline_limit);
            if (text_capacity < 2048) {
                return failure(InvokeStatus::Failed, "response_too_large",
                               "La respuesta no cabe en memoria para devolverla en línea; use "
                               "'save_as'");
            }
            result.reserve(text_capacity);
            chunk.reserve(sizeof buffer);
            result += "{\"body\":\"";
        } else {
            std::size_t reserve_size = 1024;
            if (content_length > 0) {
                reserve_size = static_cast<std::size_t>(content_length) + 1;
            }
            payload.reserve(std::min(reserve_size, inline_limit));
        }
    }
    // Una respuesta HEAD no tiene cuerpo: leerlo bloquearia hasta el tiempo
    // de espera de la conexion.
    while (http_method != HTTP_METHOD_HEAD) {
        const int read = esp_http_client_read(client, buffer, sizeof(buffer));
        if (read <= 0) {
            break;
        }
        total += static_cast<std::size_t>(read);
        if (total > module.max_response_bytes) {
            truncated = true;
            break;
        }
        if (save_path.has_value()) {
            // Cada bloque se escribe con el almacenamiento bloqueado: LittleFS
            // no admite dos operaciones a la vez (el servicio Bluetooth tambien
            // escribe). El bloqueo no cubre la espera de la respuesta HTTP.
            const auto storage_guard = storage_.lock();
            const esp_err_t write_result =
                upload.write(buffer, static_cast<std::size_t>(read));
            if (write_result != ESP_OK) {
                return failure(InvokeStatus::Failed, "storage_error",
                               "No se pudo guardar la respuesta");
            }
        } else if (text_stream) {
            if (!utf8.feed(buffer, static_cast<std::size_t>(read), chunk)) {
                text_valid = false;
                break;
            }
            // Margen para el resto de campos del JSON (status, size...). El
            // tamano escapado se mide exacto antes de añadir: crecer por
            // encima de la reserva podria abortar el proceso.
            constexpr std::size_t tail_margin = 256;
            if (result.size() + json_escaped_size(chunk) + tail_margin > text_capacity) {
                truncated = true;
                break;
            }
            append_json_escaped(result, chunk);
            chunk.clear();
        } else {
            if (payload.size() + static_cast<std::size_t>(read) > inline_limit) {
                truncated = true;
                break;
            }
            payload.append(buffer, static_cast<std::size_t>(read));
        }
    }

    if (truncated && save_path.has_value()) {
        // Una respuesta cortada dejaria un fichero corrupto (una imagen a
        // medias) en la flash: se descarta y se informa igual que cuando el
        // limite ya viene en la cabecera.
        const auto storage_guard = storage_.lock();
        upload = TemporaryUpload{};
        return failure(InvokeStatus::Failed, "response_too_large",
                       "La respuesta supera el límite del manifiesto");
    }

    // Una respuesta de error o vacia no se guarda: el modulo ve el estado y
    // decide que hacer. Asi no se llenan los datos privados del modulo con
    // ficheros de cero bytes.
    const bool usable = status_code >= 200 && status_code < 400 && total > 0;
    if (save_path.has_value()) {
        // La publicacion (o el descarte) del temporal va con el almacenamiento
        // bloqueado.
        const auto storage_guard = storage_.lock();
        esp_err_t commit_result = ESP_OK;
        if (usable) {
            commit_result = upload.commit();
        }
        upload = TemporaryUpload{};
        if (commit_result != ESP_OK) {
            return failure(InvokeStatus::Failed, "storage_error",
                           "No se pudo guardar la respuesta");
        }
    }

    // El Content-Type de la respuesta se copia a una cadena propia. El
    // puntero que devuelve esp_http_client_get_header() (o su variante de
    // respuesta) apunta a memoria interna del cliente: si se libera aquí, el
    // cliente la libera otra vez al limpiarse y el heap aborta el proceso con
    // un "double free".
    std::string content_type;
#if CONFIG_ESP_HTTP_CLIENT_SAVE_RESPONSE_HEADERS
    char* raw_content_type = nullptr;
    if (esp_http_client_get_response_header(client, "Content-Type", &raw_content_type) == ESP_OK &&
        raw_content_type != nullptr) {
        content_type.assign(raw_content_type);
    }
#endif
    // El cliente HTTP ya no hace falta (conexion y buffers): se cierra antes
    // de componer el JSON para que ese heap este disponible en el momento
    // critico. El guard lo limpia igualmente al salir.
    esp_http_client_close(client);

    if (text_stream) {
        // El cuerpo ya esta escapado dentro de `result`; se cierran los
        // campos. Una secuencia UTF-8 partida por el corte no se ha metido
        // en el JSON (Utf8Stream solo entrega secuencias completas).
        if (!text_valid || (utf8.pending() && !truncated)) {
            return failure(InvokeStatus::Failed, "invalid_text_response",
                           "La respuesta no es texto UTF-8; use 'binary' o 'save_as'");
        }
        result += "\",\"status\":";
        result += std::to_string(status_code);
        result += ",\"size\":";
        result += std::to_string(total);
        result += ",\"truncated\":";
        result += truncated ? "true" : "false";
        if (!content_type.empty()) {
            result += ",\"content_type\":\"";
            append_json_escaped(result, content_type);
            result += '"';
        }
        result += '}';
        return success_with(std::move(result));
    }

    // Binario (o guardado en un fichero): el cuerpo esta tal cual en
    // `payload`. En linea se codifica en base64, que crece un tercio: la
    // reserva se compara con el mayor bloque contiguo, no con el total libre.
    const std::size_t body_size = base64_size(payload.size());
    constexpr std::size_t allocation_margin = 512;
    if (192 + body_size + allocation_margin >
        heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)) {
        return failure(InvokeStatus::Failed, "response_too_large",
                       "La respuesta no cabe en memoria para devolverla en línea; use "
                       "'save_as'");
    }

    result.reserve(192 + body_size);
    result += "{\"status\":";
    result += std::to_string(status_code);
    result += ",\"size\":";
    result += std::to_string(total);
    result += ",\"truncated\":";
    result += truncated ? "true" : "false";
    if (!content_type.empty()) {
        result += ",\"content_type\":\"";
        append_json_escaped(result, content_type);
        result += '"';
    }
    if (save_path.has_value()) {
        // Si la respuesta no se pudo guardar, no se anuncia la ruta: el
        // modulo ve el estado HTTP y decide que hacer.
        if (usable) {
            result += ",\"saved_path\":\"";
            append_json_escaped(result, *save_path);
            result += '"';
        }
    } else {
        result += ",\"body_base64\":\"";
        const std::size_t offset = result.size();
        result.resize(offset + body_size);
        std::size_t written = 0;
        if (mbedtls_base64_encode(reinterpret_cast<unsigned char*>(result.data() + offset),
                                 body_size, &written,
                                 reinterpret_cast<const unsigned char*>(payload.data()),
                                 payload.size()) != 0) {
            return failure(InvokeStatus::Failed, "http_error",
                           "No se pudo codificar la respuesta");
        }
        result.resize(offset + written);
        result += '"';
    }
    result += '}';
    return success_with(std::move(result));
}

InvokeResult ModuleRuntime::invoke_metrics(const InstalledModule& module, const std::string& action,
                                            const cJSON* params) {
    (void)params;
    if (action != "metrics.read") {
        return failure(InvokeStatus::InvalidAction, "unknown_action", "La acción no existe");
    }

    StorageUsage usage;
    storage_.get_usage(usage);
    const SystemSnapshot snapshot = metrics_.collect(usage);

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    cJSON_AddNumberToObject(root.get(), "uptime_ms", static_cast<double>(snapshot.uptime_ms));
    cJSON_AddNumberToObject(root.get(), "heap_free", static_cast<double>(snapshot.heap_free));
    cJSON_AddNumberToObject(root.get(), "heap_total", static_cast<double>(snapshot.heap_total));
    cJSON_AddNumberToObject(root.get(), "heap_minimum_free",
                            static_cast<double>(snapshot.heap_minimum_free));
    cJSON_AddStringToObject(root.get(), "chip_model", snapshot.chip_model.c_str());
    cJSON* cpu = cJSON_AddArrayToObject(root.get(), "cpu_load_percent");
    for (const float value : snapshot.cpu_load_percent) {
        cJSON_AddItemToArray(cpu, cJSON_CreateNumber(static_cast<double>(value)));
    }
    cJSON_AddNumberToObject(root.get(), "littlefs_free_bytes",
                            static_cast<double>(snapshot.littlefs.free_bytes));
    cJSON_AddNumberToObject(root.get(), "littlefs_used_bytes",
                            static_cast<double>(snapshot.littlefs.used_bytes));
    cJSON_AddNumberToObject(root.get(), "flash_used_bytes",
                            static_cast<double>(snapshot.flash_total));
    return success_with(serialize(root.get()));
}

InvokeResult ModuleRuntime::invoke_schedule(const InstalledModule& module, const std::string& action,
                                            const cJSON* params) {
    (void)params;
    if (action != "schedule.list") {
        return failure(InvokeStatus::InvalidAction, "unknown_action", "La acción no existe");
    }

    const std::vector<scheduler::ScheduledTask> tasks = scheduler_.tasks();
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    cJSON* array = cJSON_AddArrayToObject(root.get(), "tasks");
    for (const scheduler::ScheduledTask& task : tasks) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "id", task.id);
        cJSON_AddStringToObject(item, "name", task.name.c_str());
        cJSON_AddStringToObject(item, "url", task.url.c_str());
        cJSON_AddStringToObject(item, "cron_expression", task.cron_expression.c_str());
        cJSON_AddBoolToObject(item, "enabled", task.enabled);
        cJSON_AddNumberToObject(item, "last_status_code", task.last_status_code);
        cJSON_AddItemToArray(array, item);
    }
    return success_with(serialize(root.get()));
}

InvokeResult ModuleRuntime::invoke_bluetooth(const InstalledModule& module,
                                              const std::string& action, const cJSON* params) {
    (void)params;
    if (action != "bluetooth.status") {
        return failure(InvokeStatus::InvalidAction, "unknown_action", "La acción no existe");
    }

    const std::string status = bluetooth_.status_json();
    if (status.empty()) {
        return failure(InvokeStatus::Failed, "bluetooth_error",
                       "No se pudo consultar el estado del Bluetooth");
    }
    return success_with(status);
}

// Nombre del fichero de una captura: solo letras, digitos y guiones.
std::string sanitize_capture_name(const std::string& name) {
    std::string result;
    for (const char character : name) {
        const unsigned char value = static_cast<unsigned char>(character);
        if (std::isalnum(value) != 0) {
            result.push_back(static_cast<char>(value));
        } else if (character == ' ' || character == '.' || character == '_' || character == '-') {
            result.push_back('-');
        }
        if (result.size() >= 48) {
            break;
        }
    }
    if (result.empty()) {
        result = "camara";
    }
    return result;
}

InvokeResult ModuleRuntime::invoke_camera(const InstalledModule& module, const std::string& action,
                                          const cJSON* params) {
    if (action == "camera.discover") {
        std::uint32_t timeout_ms = 2500;
        const cJSON* timeout_item = cJSON_GetObjectItemCaseSensitive(params, "timeout_ms");
        if (cJSON_IsNumber(timeout_item)) {
            const double value = timeout_item->valuedouble;
            if (value >= 500.0 && value <= 8000.0) {
                timeout_ms = static_cast<std::uint32_t>(value);
            }
        }

        std::vector<camera::OnvifDevice> devices;
        const esp_err_t result = camera_.discover(devices, timeout_ms);
        if (result == ESP_ERR_NOT_FOUND) {
            // No hay camaras en la red: no es un fallo, la lista va vacia.
            return success_with("{\"devices\":[]}");
        }
        if (result != ESP_OK) {
            return failure(InvokeStatus::Failed, "camera_error",
                           "No se pudo buscar camaras ONVIF en la red");
        }

        JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
        cJSON* array = cJSON_AddArrayToObject(root.get(), "devices");
        for (const camera::OnvifDevice& device : devices) {
            cJSON* item = cJSON_CreateObject();
            if (item == nullptr) {
                continue;
            }
            cJSON_AddStringToObject(item, "address", device.address.c_str());
            cJSON_AddStringToObject(item, "xaddrs", device.xaddrs.c_str());
            cJSON_AddStringToObject(item, "scopes", device.scopes.c_str());
            cJSON_AddItemToArray(array, item);
        }
        return success_with(serialize(root.get()));
    }

    if (action == "camera.rtsp_probe") {
        const std::optional<std::string> url = json_string(params, "url");
        if (!url.has_value()) {
            return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                           "Falta el parámetro 'url'");
        }
        const std::optional<std::string> user = json_string(params, "user");
        const std::optional<std::string> password = json_string(params, "password");

        camera::RtspInfo info;
        const esp_err_t result =
            camera_.probe_rtsp(*url, user.value_or(""), password.value_or(""), info);
        if (result == ESP_ERR_INVALID_ARG) {
            return failure(InvokeStatus::InvalidParameters, "invalid_url",
                           "La URL RTSP no es válida");
        }
        if (result == ESP_ERR_TIMEOUT) {
            return failure(InvokeStatus::Failed, "camera_timeout",
                           "El servidor RTSP no respondió a tiempo");
        }
        if (result != ESP_OK) {
            return failure(InvokeStatus::Failed, "camera_error",
                           "El servidor RTSP no devolvió una descripción del stream");
        }

        JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
        cJSON_AddStringToObject(root.get(), "url", info.url.c_str());
        cJSON_AddStringToObject(root.get(), "transport", info.transport.c_str());
        cJSON_AddStringToObject(root.get(), "codec", info.codec.c_str());
        cJSON_AddStringToObject(root.get(), "profile", info.profile.c_str());
        cJSON_AddNumberToObject(root.get(), "width", info.width);
        cJSON_AddNumberToObject(root.get(), "height", info.height);
        cJSON_AddNumberToObject(root.get(), "framerate", info.framerate);
        cJSON_AddStringToObject(root.get(), "server", info.server.c_str());
        cJSON_AddStringToObject(root.get(), "public_methods", info.public_methods.c_str());
        cJSON_AddStringToObject(root.get(), "control_url", info.control_url.c_str());
        return success_with(serialize(root.get()));
    }

    if (action == "camera.capture") {
        const std::optional<std::string> url = json_string(params, "url");
        if (!url.has_value() || url->empty()) {
            return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                           "Falta el parámetro 'url'");
        }
        const std::optional<std::string> user = json_string(params, "user");
        const std::optional<std::string> password = json_string(params, "password");
        const std::optional<std::string> name = json_string(params, "name");

        const std::string relative =
            "capturas/" + sanitize_capture_name(name.value_or("camara")) + ".h264";
        const std::optional<std::string> full = ModuleCatalog::resolve_data_path(module.id, relative);
        if (!full.has_value()) {
            return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                           "El nombre de la captura no es válido");
        }

        // Las capturas H.264 son grandes (hasta 160 KiB) y solo se necesita la
        // ultima: se borran las anteriores para no llenar la flash. Las
        // instantaneas (".jpg") no se tocan.
        const std::string directory = ModuleCatalog::data_directory(module.id);
        const std::string folder = FileSystemService::join_path(directory, "capturas");
        std::vector<FileInfo> entries;
        if (storage_.list_directory(folder, entries) == ESP_OK) {
            for (const FileInfo& entry : entries) {
                if (entry.directory || entry.name.size() < 5) {
                    continue;
                }
                if (entry.name.compare(entry.name.size() - 5, 5, ".h264") != 0) {
                    continue;
                }
                storage_.delete_entry(entry.path, true);
            }
        }

        // La captura tiene que caber en la cuota de la seccion: si no, se
        // avisa en vez de dejar la flash a medias.
        const std::size_t used = storage_used_bytes(storage_, directory);
        if (used + camera::maximum_capture_bytes > module.max_storage_bytes) {
            return failure(InvokeStatus::Failed, "storage_quota_exceeded",
                           "La sección no tiene espacio libre para el fotograma");
        }

        camera::KeyframeCapture capture;
        const esp_err_t result = camera_.capture_keyframe(*url, user.value_or(""),
                                                          password.value_or(""), *full, capture);
        if (result == ESP_ERR_INVALID_ARG) {
            return failure(InvokeStatus::InvalidParameters, "invalid_stream",
                           "La URL RTSP no es válida o el stream no es H.264");
        }
        if (result == ESP_ERR_TIMEOUT) {
            return failure(InvokeStatus::Failed, "camera_timeout",
                           "La cámara no entregó un fotograma a tiempo");
        }
        if (result == ESP_ERR_INVALID_SIZE) {
            return failure(InvokeStatus::Failed, "capture_too_large",
                           "El fotograma es demasiado grande");
        }
        if (result == ESP_ERR_NO_MEM) {
            return failure(InvokeStatus::Failed, "no_memory",
                           "No hay memoria libre para capturar el fotograma");
        }
        if (result != ESP_OK) {
            return failure(InvokeStatus::Failed, "camera_error",
                           "No se pudo capturar el fotograma de la cámara");
        }

        JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
        cJSON_AddStringToObject(root.get(), "path", capture.path.c_str());
        cJSON_AddNumberToObject(root.get(), "bytes", static_cast<double>(capture.bytes));
        cJSON_AddStringToObject(root.get(), "codec", capture.codec.c_str());
        cJSON_AddStringToObject(root.get(), "profile", capture.profile.c_str());
        cJSON_AddStringToObject(root.get(), "profile_level_id",
                                capture.profile_level_id.c_str());
        cJSON_AddNumberToObject(root.get(), "width", capture.width);
        cJSON_AddNumberToObject(root.get(), "height", capture.height);
        cJSON_AddNumberToObject(root.get(), "framerate", capture.framerate);
        return success_with(serialize(root.get()));
    }

    return failure(InvokeStatus::InvalidAction, "unknown_action", "La acción no existe");
}

InvokeResult ModuleRuntime::invoke_log(const InstalledModule& module, const std::string& action,
                                       const cJSON* params) {
    if (action != "log.write") {
        return failure(InvokeStatus::InvalidAction, "unknown_action", "La acción no existe");
    }
    const std::optional<std::string> message = json_string(params, "message");
    if (!message.has_value() || message->empty()) {
        return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                       "Falta el parámetro 'message'");
    }
    if (message->size() > 512) {
        return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                       "El mensaje es demasiado largo");
    }

    const std::optional<std::string> level = json_string(params, "level");
    const std::string selected = level.value_or("info");
    if (selected == "warn") {
        ESP_LOGW(tag, "[%s] %s", module.id.c_str(), message->c_str());
    } else if (selected == "error") {
        ESP_LOGE(tag, "[%s] %s", module.id.c_str(), message->c_str());
    } else {
        ESP_LOGI(tag, "[%s] %s", module.id.c_str(), message->c_str());
    }

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    cJSON_AddBoolToObject(root.get(), "written", true);
    return success_with(serialize(root.get()));
}

InvokeResult ModuleRuntime::invoke_script(const InstalledModule& module, const cJSON* params) {
    if (!config::quickjs_enabled) {
        return failure(InvokeStatus::Failed, "script_disabled",
                       "Este firmware no incluye el runtime de scripts (QUICKJS_ENABLED)");
    }
    const std::optional<std::string> source = json_string(params, "source");
    if (!source.has_value() || source->empty()) {
        return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                       "Falta el parámetro 'source' con el código del script");
    }
    if (source->size() > maximum_script_bytes) {
        return failure(InvokeStatus::InvalidParameters, "invalid_parameters",
                       "El script es demasiado largo");
    }

    scripting::QuickJsService::Quota quota;
    const cJSON* timeout = cJSON_GetObjectItemCaseSensitive(params, "timeout_ms");
    if (cJSON_IsNumber(timeout) && timeout->valuedouble > 0) {
        const double requested = timeout->valuedouble;
        quota.timeout_ms = static_cast<std::uint32_t>(
            requested > maximum_script_timeout_ms ? maximum_script_timeout_ms : requested);
    }

    // Puente del script al firmware: solo las acciones que un modulo puede
    // pedir, cada una con los permisos de su manifiesto (invoke las vuelve a
    // comprobar) y nunca script.run (no se anidan scripts).
    static const char* const bridged_actions[] = {
        "storage.list", "storage.read",   "storage.write", "storage.delete",
        "http.request", "metrics.read",   "schedule.list", "log.write",
        "bluetooth.status", "camera.discover", "camera.rtsp_probe", "camera.capture",
    };
    const std::string module_id = module.id;
    const auto host = [this, module_id](const std::string& action,
                                        const std::string& params_json) -> std::string {
        bool known = false;
        for (const char* candidate : bridged_actions) {
            if (action == candidate) {
                known = true;
                break;
            }
        }
        if (!known) {
            return "{\"error\":\"unknown_action\"}";
        }
        const InvokeResult result = invoke(module_id, action, params_json);
        if (result.status != InvokeStatus::Ok) {
            JsonPointer error(cJSON_CreateObject(), &cJSON_Delete);
            cJSON_AddStringToObject(error.get(), "error", result.error_code.c_str());
            cJSON_AddStringToObject(error.get(), "message", result.error_message.c_str());
            return serialize(error.get());
        }
        return result.data.empty() ? "null" : result.data;
    };

    const scripting::QuickJsService::Result result = scripting_.eval(*source, quota, host);
    if (!result.ok) {
        return failure(InvokeStatus::Failed, "script_error", result.error);
    }
    return success_with(result.value);
}

}  // namespace esp_admin::modules
