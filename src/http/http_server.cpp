#include "http/http_server.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <unistd.h>

#include <lwip/sockets.h>

#include "app_config.h"
#include "cJSON.h"
#include "embedded_assets.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/task.h"

namespace esp_admin {
namespace {

constexpr char tag[] = "http";
constexpr std::size_t static_chunk_size = 2048;
constexpr std::size_t maximum_json_body_size = 8192;
constexpr std::size_t maximum_query_value_size = 256;
// Una copia de seguridad nunca es mas grande que la particion de la base de
// datos (512 KiB), asi que ese es el limite de la subida.
constexpr std::size_t maximum_backup_bytes = 512 * 1024;
// Espacio que se reserva en la particion para el diario de SQLite y para los
// ficheros auxiliares mientras se restaura una copia.
constexpr std::size_t backup_space_reserve = 16 * 1024;
constexpr std::string_view files_route_prefix = "/api/files/";
constexpr std::string_view schedules_route_prefix = "/api/schedules/";
constexpr std::string_view record_tables_route_prefix = "/api/record-tables/";

using JsonPointer = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

bool constant_time_equal(const char* left, std::size_t left_size, const char* right,
                         std::size_t right_size) noexcept {
    const std::size_t maximum_size = std::max(left_size, right_size);
    unsigned difference = static_cast<unsigned>(left_size ^ right_size);
    for (std::size_t index = 0; index < maximum_size; ++index) {
        const unsigned left_byte = index < left_size ? static_cast<unsigned char>(left[index]) : 0;
        const unsigned right_byte =
            index < right_size ? static_cast<unsigned char>(right[index]) : 0;
        difference |= left_byte ^ right_byte;
    }
    return difference == 0;
}

cJSON* add_object(cJSON* parent, const char* key) {
    if (parent == nullptr) {
        return nullptr;
    }
    cJSON* object = cJSON_CreateObject();
    if (object == nullptr) {
        return nullptr;
    }
    cJSON_AddItemToObject(parent, key, object);
    return object;
}

cJSON* add_array(cJSON* parent, const char* key) {
    if (parent == nullptr) {
        return nullptr;
    }
    cJSON* array = cJSON_CreateArray();
    if (array == nullptr) {
        return nullptr;
    }
    cJSON_AddItemToObject(parent, key, array);
    return array;
}

bool add_string(cJSON* parent, const char* key, const char* value) {
    return parent != nullptr && value != nullptr &&
           cJSON_AddStringToObject(parent, key, value) != nullptr;
}

bool add_number(cJSON* parent, const char* key, double value) {
    return parent != nullptr && cJSON_AddNumberToObject(parent, key, value) != nullptr;
}

bool add_bool(cJSON* parent, const char* key, bool value) {
    return parent != nullptr && cJSON_AddBoolToObject(parent, key, value) != nullptr;
}

// Anade los datos de un modulo instalado a un objeto JSON.
void add_installed_module(cJSON* object, const modules::InstalledModule& module,
                          bool required = false) {
    add_string(object, "id", module.id.c_str());
    add_string(object, "label", module.label.c_str());
    add_string(object, "version", module.version.c_str());
    add_string(object, "description", module.description.c_str());
    add_string(object, "type", module.type.c_str());
    add_string(object, "entry", module.entry.c_str());
    add_bool(object, "required", required);
    add_bool(object, "enabled", module.enabled);
    add_string(object, "origin", module.builtin ? "builtin" : "installed");

    cJSON* permissions = cJSON_AddObjectToObject(object, "permissions");
    if (permissions != nullptr) {
        cJSON_AddBoolToObject(permissions, "storage", module.permissions.storage);
        cJSON_AddBoolToObject(permissions, "http", module.permissions.http);
        cJSON_AddBoolToObject(permissions, "metrics", module.permissions.metrics);
        cJSON_AddBoolToObject(permissions, "schedule", module.permissions.schedule);
        cJSON_AddBoolToObject(permissions, "log", module.permissions.log);
        cJSON_AddBoolToObject(permissions, "bluetooth", module.permissions.bluetooth);
        cJSON_AddBoolToObject(permissions, "camera", module.permissions.camera);
    }

    cJSON* hosts = cJSON_AddArrayToObject(object, "allowed_hosts");
    for (const std::string& host : module.allowed_hosts) {
        cJSON_AddItemToArray(hosts, cJSON_CreateString(host.c_str()));
    }
    add_number(object, "max_response_bytes", static_cast<double>(module.max_response_bytes));
    add_number(object, "max_storage_bytes", static_cast<double>(module.max_storage_bytes));
    // El marco del modulo se ejecuta siempre con un origen opaco: el campo
    // "same_origin" se conserva por compatibilidad, pero ya no se concede.
    add_bool(object, "same_origin", module.same_origin);
}

bool read_json_body(httpd_req_t* request, std::string& body) {
    if (request == nullptr ||
        static_cast<std::size_t>(request->content_len) > maximum_json_body_size) {
        return false;
    }

    body.assign(static_cast<std::size_t>(request->content_len), '\0');
    std::size_t received_total = 0;
    while (received_total < body.size()) {
        const int received = httpd_req_recv(
            request, body.data() + received_total, body.size() - received_total);
        if (received <= 0) {
            return false;
        }
        received_total += static_cast<std::size_t>(received);
    }
    return true;
}

// La ruta que se enruta no incluye la query string, pero "request->uri" si:
// cualquier parser de URI propio tiene que cortarla antes de comparar.
std::string_view path_without_query(const char* uri) noexcept {
    if (uri == nullptr) {
        return {};
    }
    const std::string_view view(uri);
    const std::size_t question = view.find('?');
    return question == std::string_view::npos ? view : view.substr(0, question);
}

struct ScheduleUri {
    std::uint32_t id{};
    bool run_requested{false};
};

std::optional<ScheduleUri> schedule_uri_from_request(const char* uri, bool allow_run) {
    const std::string_view view = path_without_query(uri);
    if (view.size() <= schedules_route_prefix.size() ||
        view.compare(0, schedules_route_prefix.size(), schedules_route_prefix) != 0) {
        return std::nullopt;
    }

    std::string_view suffix = view.substr(schedules_route_prefix.size());
    bool run_requested = false;
    if (suffix.ends_with("/run")) {
        if (!allow_run) {
            return std::nullopt;
        }
        run_requested = true;
        suffix = suffix.substr(0, suffix.size() - 4);
    }
    if (suffix.empty() || suffix.find('/') != std::string_view::npos ||
        suffix.find_first_not_of("0123456789") != std::string_view::npos) {
        return std::nullopt;
    }

    const std::string owned(suffix);
    const unsigned long parsed = std::strtoul(owned.c_str(), nullptr, 10);
    if (parsed == 0 || parsed > 0xffffffffUL) {
        return std::nullopt;
    }
    return ScheduleUri{static_cast<std::uint32_t>(parsed), run_requested};
}

std::optional<std::string> json_string_value(const cJSON* object, const char* key) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsString(item) || item->valuestring == nullptr) {
        return std::nullopt;
    }
    return std::string(item->valuestring);
}

bool parse_scheduled_task(const cJSON* document, scheduler::ScheduledTask& task,
                          std::string& error_message) {
    if (!cJSON_IsObject(document)) {
        error_message = "El cuerpo debe ser un objeto JSON";
        return false;
    }

    const std::optional<std::string> name = json_string_value(document, "name");
    const std::optional<std::string> url = json_string_value(document, "url");
    const std::optional<std::string> cron_expression =
        json_string_value(document, "cron_expression");
    if (!name.has_value() || !url.has_value() || !cron_expression.has_value()) {
        error_message = "name, url y cron_expression son obligatorios";
        return false;
    }

    task.name = *name;
    task.url = *url;
    task.cron_expression = *cron_expression;
    task.body = json_string_value(document, "body").value_or("");
    task.enabled = true;

    const cJSON* enabled = cJSON_GetObjectItemCaseSensitive(document, "enabled");
    if (cJSON_IsBool(enabled)) {
        task.enabled = cJSON_IsTrue(enabled);
    }

    const std::string method_name = json_string_value(document, "method")
                                        .value_or("GET");
    const std::optional<scheduler::ScheduledHttpMethod> method =
        scheduler::scheduled_method_from_name(method_name);
    if (!method.has_value()) {
        error_message = "El método HTTP no está permitido";
        return false;
    }
    task.method = *method;

    const cJSON* headers = cJSON_GetObjectItemCaseSensitive(document, "headers");
    if (headers != nullptr && !cJSON_IsArray(headers) && !cJSON_IsObject(headers)) {
        error_message = "headers debe ser una lista o un objeto JSON";
        return false;
    }

    if (cJSON_IsArray(headers)) {
        const cJSON* header = nullptr;
        cJSON_ArrayForEach(header, headers) {
            if (!cJSON_IsObject(header)) {
                error_message = "Cada cabecera debe ser un objeto con name y value";
                return false;
            }
            const std::optional<std::string> name_value = json_string_value(header, "name");
            const std::optional<std::string> value_value = json_string_value(header, "value");
            if (!name_value.has_value() || !value_value.has_value()) {
                error_message = "Cada cabecera debe contener name y value";
                return false;
            }
            task.headers.push_back(
                scheduler::ScheduledHttpHeader{*name_value, *value_value});
        }
    } else if (cJSON_IsObject(headers)) {
        const cJSON* header = nullptr;
        cJSON_ArrayForEach(header, headers) {
            if (header->string == nullptr) {
                error_message = "Cada cabecera debe tener un nombre";
                return false;
            }

            std::string value;
            if (cJSON_IsString(header) && header->valuestring != nullptr) {
                value = header->valuestring;
            } else if (cJSON_IsNumber(header)) {
                value = std::to_string(header->valuedouble);
            } else {
                error_message = "Los valores de cabecera deben ser texto o números";
                return false;
            }
            task.headers.push_back(
                scheduler::ScheduledHttpHeader{std::string(header->string), value});
        }
    }

    return true;
}

// Politica de seguridad de la respuesta. El panel es una aplicacion de una
// sola pagina que carga sus recursos del mismo origen: una politica estricta
// evita que un recurso inyectado en el DOM pueda ejecutar codigo o enviar
// datos a otro sitio. Los paquetes instalados por el usuario pueden llevar
// scripts en linea, asi que su politica es la misma pero sin esa restriccion.
constexpr std::string_view content_security_policy =
    "default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; "
    "img-src 'self' data: blob:; media-src 'self' blob:; font-src 'self' data:; "
    "connect-src 'self'; frame-src 'self'; frame-ancestors 'self'; object-src 'none'; "
    "base-uri 'none'; form-action 'self'";
constexpr std::string_view module_content_security_policy =
    "default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; "
    "img-src 'self' data: blob:; media-src 'self' blob:; font-src 'self' data:; "
    "connect-src 'self'; frame-src 'self'; frame-ancestors 'self'; object-src 'none'; "
    "base-uri 'none'; form-action 'self'";

void set_security_headers(httpd_req_t* request, bool module_document) {
    httpd_resp_set_hdr(request, "Content-Security-Policy",
                       module_document ? module_content_security_policy.data()
                                       : content_security_policy.data());
    if (!module_document) {
        // "X-Frame-Options" solo se envia en los recursos del panel: los
        // paquetes se montan en un marco con sandbox (origen opaco) y la
        // cabecera heredada puede impedir que se carguen. La proteccion
        // contra el clickjacking la da "frame-ancestors" de la politica de
        // seguridad, que todos los navegadores actuales respetan.
        httpd_resp_set_hdr(request, "X-Frame-Options", "SAMEORIGIN");
    }
    httpd_resp_set_hdr(request, "Referrer-Policy", "no-referrer");
    // "bluetooth" no es una feature reconocida por la Permissions-Policy (el
    // navegador avisaba en consola y la ignoraba): Web Bluetooth no se limita
    // desde esta cabecera. Solo se listan las que el navegador entiende.
    httpd_resp_set_hdr(request, "Permissions-Policy",
                       "geolocation=(), microphone=()");
}

esp_err_t send_json(httpd_req_t* request, const char* status, const cJSON* document) {
    if (request == nullptr || document == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    char* serialized = cJSON_PrintUnformatted(document);
    if (serialized == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    set_security_headers(request, false);
    const esp_err_t result = httpd_resp_send(request, serialized, strlen(serialized));
    cJSON_free(serialized);
    return result;
}

esp_err_t send_error(httpd_req_t* request, const char* status, const char* code,
                     const char* message) {
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (root == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    add_string(root.get(), "error", code);
    add_string(root.get(), "message", message);
    return send_json(request, status, root.get());
}

// Envia una respuesta JSON por partes (Transfer-Encoding: chunked). Las
// listas pueden tener cientos de elementos y construir el arbol cJSON
// completo agota el heap del ESP32: el servidor llega a fallar la peticion
// sin responder. Con el envio por partes solo se mantiene en memoria un
// elemento a la vez.
class JsonStream {
public:
    explicit JsonStream(httpd_req_t* request) noexcept : request_(request) {}

    // Prepara la respuesta. Las cabeceras HTTP se envian con el primer
    // fragmento, asi que aqui no se escribe nada: un httpd_resp_send_chunk
    // con tamano cero cerraria la respuesta antes de tiempo.
    bool begin() {
        httpd_resp_set_status(request_, "200 OK");
        httpd_resp_set_type(request_, "application/json; charset=utf-8");
        httpd_resp_set_hdr(request_, "Cache-Control", "no-store");
        httpd_resp_set_hdr(request_, "X-Content-Type-Options", "nosniff");
        set_security_headers(request_, false);
        return true;
    }

    bool write(const char* text) {
        if (failed_ || text == nullptr) {
            return false;
        }
        if (httpd_resp_send_chunk(request_, text, strlen(text)) != ESP_OK) {
            failed_ = true;
            return false;
        }
        return true;
    }

    bool write(const std::string& text) {
        if (failed_) {
            return false;
        }
        if (httpd_resp_send_chunk(request_, text.c_str(), text.size()) != ESP_OK) {
            failed_ = true;
            return false;
        }
        return true;
    }

    bool write_number(std::int64_t value) {
        return write(std::to_string(value));
    }

    // Envia un elemento JSON ya serializado y lo libera.
    bool write_item(char* serialized) {
        if (serialized == nullptr) {
            failed_ = true;
            return false;
        }
        const bool sent = write(serialized);
        cJSON_free(serialized);
        return sent;
    }

    bool end() {
        if (failed_) {
            return false;
        }
        if (httpd_resp_send_chunk(request_, nullptr, 0) != ESP_OK) {
            failed_ = true;
            return false;
        }
        return true;
    }

private:
    httpd_req_t* request_;
    bool failed_{false};
};

int hex_value(char character) noexcept {
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

// The HTTP server of ESP-IDF keeps the URI percent-encoded, so every path that
// reaches the storage layer is decoded once here.
std::optional<std::string> decode_uri_component(std::string_view raw) {
    std::string decoded;
    decoded.reserve(raw.size());

    for (std::size_t index = 0; index < raw.size(); ++index) {
        const char character = raw[index];
        if (character != '%') {
            decoded.push_back(character);
            continue;
        }
        if (index + 2 >= raw.size()) {
            return std::nullopt;
        }
        const int high = hex_value(raw[index + 1]);
        const int low = hex_value(raw[index + 2]);
        if (high < 0 || low < 0) {
            return std::nullopt;
        }
        decoded.push_back(static_cast<char>((high << 4) | low));
        index += 2;
    }

    return decoded;
}

std::optional<std::string> file_path_from_uri(const char* uri) {
    const std::string_view view = path_without_query(uri);
    if (view.size() <= files_route_prefix.size() ||
        view.compare(0, files_route_prefix.size(), files_route_prefix) != 0) {
        return std::nullopt;
    }

    return decode_uri_component(view.substr(files_route_prefix.size()));
}

// URI de un modulo instalado: "/api/modules/<id>" o
// "/api/modules/<id>/<accion>". La query string no forma parte de la ruta.
struct InstalledModuleUri {
    std::string id;
    std::string action;
};

std::optional<InstalledModuleUri> installed_module_uri(const char* uri) {
    const std::string_view raw = path_without_query(uri);

    constexpr std::string_view prefix = "/api/modules/";
    if (raw.size() <= prefix.size() || raw.compare(0, prefix.size(), prefix) != 0) {
        return std::nullopt;
    }

    const std::string_view rest(raw);
    const std::string_view tail = rest.substr(prefix.size());
    const std::size_t slash = tail.find('/');
    const std::string_view id = slash == std::string_view::npos ? tail : tail.substr(0, slash);
    const std::string_view action =
        slash == std::string_view::npos ? std::string_view() : tail.substr(slash + 1);

    if (!modules::ModuleCatalog::is_valid_id(std::string(id))) {
        return std::nullopt;
    }
    if (action.find('/') != std::string_view::npos) {
        return std::nullopt;
    }

    return InstalledModuleUri{std::string(id), std::string(action)};
}

// Reads the optional "path" query parameter. An empty value means the web root.
std::optional<std::string> query_path_parameter(httpd_req_t* request) {
    const std::size_t query_length = httpd_req_get_url_query_len(request);
    if (query_length == 0) {
        return std::string();
    }

    std::string query(query_length + 1, '\0');
    if (httpd_req_get_url_query_str(request, query.data(), query.size()) != ESP_OK) {
        return std::nullopt;
    }
    query.resize(query_length);

    std::string value(maximum_query_value_size, '\0');
    const esp_err_t result =
        httpd_query_key_value(query.c_str(), "path", value.data(), value.size());
    if (result == ESP_ERR_NOT_FOUND) {
        return std::string();
    }
    if (result != ESP_OK) {
        return std::nullopt;
    }
    value.resize(std::strlen(value.c_str()));

    return decode_uri_component(value);
}

// Reads an optional numeric query parameter ("limit", "offset"). Values that
// are missing, malformed or negative fall back to the default.
std::size_t query_size_parameter(httpd_req_t* request, const char* name,
                                 std::size_t default_value, std::size_t maximum_value) {
    const std::size_t query_length = httpd_req_get_url_query_len(request);
    if (query_length == 0) {
        return default_value;
    }

    std::string query(query_length + 1, '\0');
    if (httpd_req_get_url_query_str(request, query.data(), query.size()) != ESP_OK) {
        return default_value;
    }
    query.resize(query_length);

    std::string value(32, '\0');
    if (httpd_query_key_value(query.c_str(), name, value.data(), value.size()) != ESP_OK) {
        return default_value;
    }
    value.resize(std::strlen(value.c_str()));

    if (value.empty()) {
        return default_value;
    }
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(value.c_str(), &end, 10);
    if (end == value.c_str() || *end != '\0') {
        return default_value;
    }
    if (parsed > maximum_value) {
        return maximum_value;
    }
    return static_cast<std::size_t>(parsed);
}

const char* content_type_for(const std::string& name) noexcept {
    const std::size_t dot = name.rfind('.');
    std::string extension = dot == std::string::npos ? "" : name.substr(dot + 1);
    for (char& character : extension) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    if (extension == "html" || extension == "htm") {
        return "text/html; charset=utf-8";
    }
    if (extension == "css") {
        return "text/css; charset=utf-8";
    }
    if (extension == "js" || extension == "mjs") {
        return "application/javascript; charset=utf-8";
    }
    if (extension == "json" || extension == "map") {
        return "application/json; charset=utf-8";
    }
    if (extension == "svg") {
        return "image/svg+xml";
    }
    if (extension == "png") {
        return "image/png";
    }
    if (extension == "jpg" || extension == "jpeg") {
        return "image/jpeg";
    }
    if (extension == "gif") {
        return "image/gif";
    }
    if (extension == "webp") {
        return "image/webp";
    }
    if (extension == "ico") {
        return "image/x-icon";
    }
    if (extension == "txt") {
        return "text/plain; charset=utf-8";
    }
    if (extension == "woff2") {
        return "font/woff2";
    }
    return "application/octet-stream";
}

// Comprueba si el cliente acepta una codificacion ("gzip") en su
// "Accept-Encoding". Se descarta el caso explicito "gzip;q=0".
bool encoding_accepted(httpd_req_t* request, std::string_view encoding) {
    char header[160];
    if (httpd_req_get_hdr_value_str(request, "Accept-Encoding", header, sizeof(header)) !=
        ESP_OK) {
        return false;
    }
    std::string value(header);
    for (char& character : value) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    std::size_t position = value.find(encoding);
    while (position != std::string::npos) {
        std::size_t cursor = position + encoding.size();
        while (cursor < value.size() && value[cursor] == ' ') {
            ++cursor;
        }
        bool accepted = true;
        if (cursor < value.size() && value[cursor] == ';') {
            ++cursor;
            while (cursor < value.size() && value[cursor] == ' ') {
                ++cursor;
            }
            accepted = value.compare(cursor, 3, "q=0") != 0;
        }
        if (accepted) {
            return true;
        }
        position = value.find(encoding, position + encoding.size());
    }
    return false;
}

// Cabecera "Content-Disposition" para descargar un fichero. El nombre se
// escapa para que no rompa la cabecera.
std::string attachment_header(const std::string& name) {
    std::string escaped;
    escaped.reserve(name.size());
    for (const char character : name) {
        if (character == '"' || character == '\\') {
            escaped.push_back('\\');
        }
        escaped.push_back(character);
    }
    return "attachment; filename=\"" + escaped + "\"";
}

// Nombre del fichero de la copia de seguridad: "records-AAAAMMDD-HHMMSS.db".
// Se usa la hora local del dispositivo (la del programador con su huso
// horario) para que el nombre sea reconocible.
std::string backup_file_name(std::int64_t unix_time, int timezone_offset_minutes) {
    const std::int64_t local_time =
        unix_time + static_cast<std::int64_t>(timezone_offset_minutes) * 60;
    const std::time_t raw_time = static_cast<std::time_t>(local_time);

    std::tm parts{};
    if (gmtime_r(&raw_time, &parts) == nullptr) {
        return "records.db";
    }

    char buffer[40];
    if (std::strftime(buffer, sizeof(buffer), "records-%Y%m%d-%H%M%S.db", &parts) == 0) {
        return "records.db";
    }
    return std::string(buffer);
}

struct EmbeddedAsset {
    const char* name;
    const char* data;
    std::size_t size;
};

std::optional<EmbeddedAsset> embedded_asset_for(const std::string& name) noexcept {
    constexpr EmbeddedAsset available_assets[] = {
        {"index.html", assets::index_html, assets::index_html_size},
        {"css/app.css", assets::app_css, assets::app_css_size},
        {"js/app.js", assets::app_js, assets::app_js_size},
        {"js/sweetalert2.all.min.js", assets::sweetalert2_js, assets::sweetalert2_js_size},
    };

    for (const EmbeddedAsset& asset : available_assets) {
        if (name == asset.name) {
            return asset;
        }
    }
    return std::nullopt;
}

std::optional<std::int64_t> record_id_from_request(const char* uri) {
    constexpr std::string_view prefix = "/api/records/";
    const std::string_view view = path_without_query(uri);
    if (view.size() <= prefix.size() || view.compare(0, prefix.size(), prefix) != 0) {
        return std::nullopt;
    }

    const std::string_view suffix = view.substr(prefix.size());
    if (suffix.find('/') != std::string_view::npos ||
        suffix.find_first_not_of("0123456789") != std::string_view::npos) {
        return std::nullopt;
    }

    const std::string owned(suffix);
    const long long parsed = std::strtoll(owned.c_str(), nullptr, 10);
    if (parsed <= 0) {
        return std::nullopt;
    }
    return static_cast<std::int64_t>(parsed);
}

bool parse_record_input(const cJSON* document, database::RecordInput& input,
                        std::string& error_message) {
    if (!cJSON_IsObject(document)) {
        error_message = "El cuerpo debe ser un objeto JSON";
        return false;
    }

    const std::optional<std::string> name = json_string_value(document, "name");
    if (!name.has_value()) {
        error_message = "name es obligatorio";
        return false;
    }

    const cJSON* quantity = cJSON_GetObjectItemCaseSensitive(document, "quantity");
    if (quantity != nullptr && !cJSON_IsNumber(quantity)) {
        error_message = "quantity debe ser un numero";
        return false;
    }

    input.name = *name;
    input.category = json_string_value(document, "category").value_or("");
    input.notes = json_string_value(document, "notes").value_or("");
    input.quantity =
        cJSON_IsNumber(quantity) ? static_cast<std::int64_t>(quantity->valuedouble) : 0;
    return true;
}

// Parte de la ruta que identifica una tabla personalizada o una de sus filas:
// "/api/record-tables/{id}", "/api/record-tables/{id}/rows" o
// "/api/record-tables/{id}/rows/{rowId}".
struct RecordTableUri {
    std::int64_t table_id{};
    std::int64_t row_id{};
    bool rows_collection{false};
    bool has_row{false};
};

std::optional<RecordTableUri> record_table_uri_from_request(const char* uri) {
    if (uri == nullptr) {
        return std::nullopt;
    }

    // La ruta no incluye los parametros de la query ("?limit=...").
    const std::string_view path = path_without_query(uri);
    if (path.size() <= record_tables_route_prefix.size() ||
        path.compare(0, record_tables_route_prefix.size(), record_tables_route_prefix) != 0) {
        return std::nullopt;
    }

    const std::string_view suffix = path.substr(record_tables_route_prefix.size());
    const std::size_t separator = suffix.find('/');
    const std::string_view table_part =
        separator == std::string_view::npos ? suffix : suffix.substr(0, separator);
    if (table_part.empty() ||
        table_part.find_first_not_of("0123456789") != std::string_view::npos) {
        return std::nullopt;
    }

    const long long table_id = std::strtoll(std::string(table_part).c_str(), nullptr, 10);
    if (table_id <= 0) {
        return std::nullopt;
    }

    RecordTableUri result;
    result.table_id = static_cast<std::int64_t>(table_id);
    if (separator == std::string_view::npos) {
        return result;
    }

    const std::string_view rest = suffix.substr(separator + 1);
    if (rest == "rows") {
        result.rows_collection = true;
        return result;
    }
    if (rest.starts_with("rows/")) {
        const std::string_view row_part = rest.substr(5);
        if (row_part.empty() ||
            row_part.find_first_not_of("0123456789") != std::string_view::npos) {
            return std::nullopt;
        }
        const long long row_id = std::strtoll(std::string(row_part).c_str(), nullptr, 10);
        if (row_id <= 0) {
            return std::nullopt;
        }
        result.row_id = static_cast<std::int64_t>(row_id);
        result.has_row = true;
        return result;
    }
    return std::nullopt;
}

// Lee la definicion de una tabla personalizada del cuerpo JSON.
bool parse_table_definition(const cJSON* document, database::TableDefinition& definition,
                             std::string& error_message) {
    if (!cJSON_IsObject(document)) {
        error_message = "El cuerpo debe ser un objeto JSON";
        return false;
    }

    const std::optional<std::string> name = json_string_value(document, "name");
    if (!name.has_value()) {
        error_message = "name es obligatorio";
        return false;
    }
    definition.name = *name;
    definition.description = json_string_value(document, "description").value_or("");

    const cJSON* fields = cJSON_GetObjectItemCaseSensitive(document, "fields");
    if (!cJSON_IsArray(fields)) {
        error_message = "fields debe ser una lista de campos";
        return false;
    }

    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, fields) {
        if (!cJSON_IsObject(item)) {
            error_message = "Cada campo debe ser un objeto JSON";
            return false;
        }
        const std::optional<std::string> field_name = json_string_value(item, "name");
        if (!field_name.has_value()) {
            error_message = "Cada campo necesita un name";
            return false;
        }

        database::TableField field;
        field.name = *field_name;
        const std::string type_name = json_string_value(item, "type").value_or("text");
        if (!database::DatabaseService::field_type_from_name(type_name, field.type)) {
            error_message = "El tipo del campo «" + field.name + "» no es valido";
            return false;
        }
        const cJSON* required = cJSON_GetObjectItemCaseSensitive(item, "required");
        field.required = cJSON_IsTrue(required);
        definition.fields.push_back(std::move(field));
    }

    if (definition.fields.empty()) {
        error_message = "La tabla necesita al menos un campo";
        return false;
    }
    return true;
}

// Lee los valores de una fila del cuerpo JSON: {"values": ["a", 2, true]}.
bool parse_row_values(const cJSON* document, std::vector<std::string>& values,
                      std::string& error_message) {
    if (!cJSON_IsObject(document)) {
        error_message = "El cuerpo debe ser un objeto JSON";
        return false;
    }

    const cJSON* items = cJSON_GetObjectItemCaseSensitive(document, "values");
    if (!cJSON_IsArray(items)) {
        error_message = "values debe ser una lista";
        return false;
    }

    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, items) {
        if (cJSON_IsString(item) && item->valuestring != nullptr) {
            values.emplace_back(item->valuestring);
        } else if (cJSON_IsNumber(item)) {
            values.push_back(std::to_string(item->valuedouble));
        } else if (cJSON_IsBool(item)) {
            values.emplace_back(cJSON_IsTrue(item) ? "true" : "false");
        } else if (cJSON_IsNull(item)) {
            values.emplace_back();
        } else {
            error_message = "Los valores deben ser texto, numeros o booleanos";
            return false;
        }
    }
    return true;
}

// Construye el objeto JSON con la definicion de una tabla personalizada.
cJSON* create_table_definition(const database::TableDefinition& definition) {
    cJSON* item = cJSON_CreateObject();
    if (item == nullptr) {
        return nullptr;
    }
    add_number(item, "id", static_cast<double>(definition.id));
    add_string(item, "name", definition.name.c_str());
    add_string(item, "description", definition.description.c_str());
    add_number(item, "version", static_cast<double>(definition.version));
    add_number(item, "row_count", static_cast<double>(definition.row_count));
    add_number(item, "created_at", static_cast<double>(definition.created_at));
    add_number(item, "updated_at", static_cast<double>(definition.updated_at));

    cJSON* fields = cJSON_CreateArray();
    if (fields == nullptr) {
        cJSON_Delete(item);
        return nullptr;
    }
    for (const database::TableField& field : definition.fields) {
        cJSON* field_item = cJSON_CreateObject();
        if (field_item == nullptr) {
            continue;
        }
        add_string(field_item, "key", field.key.c_str());
        add_string(field_item, "name", field.name.c_str());
        add_string(field_item, "type", database::DatabaseService::field_type_name(field.type));
        add_bool(field_item, "required", field.required);
        cJSON_AddItemToArray(fields, field_item);
    }
    cJSON_AddItemToObject(item, "fields", fields);
    return item;
}

// Construye el objeto JSON con una fila de una tabla personalizada.
cJSON* create_table_row(const database::TableRow& row) {
    cJSON* item = cJSON_CreateObject();
    if (item == nullptr) {
        return nullptr;
    }
    add_number(item, "id", static_cast<double>(row.id));

    cJSON* values = cJSON_CreateArray();
    if (values != nullptr) {
        for (const std::string& value : row.values) {
            cJSON* value_item = cJSON_CreateString(value.c_str());
            if (value_item == nullptr) {
                continue;
            }
            cJSON_AddItemToArray(values, value_item);
        }
        cJSON_AddItemToObject(item, "values", values);
    }

    add_number(item, "created_at", static_cast<double>(row.created_at));
    add_number(item, "updated_at", static_cast<double>(row.updated_at));
    return item;
}

}  // namespace

HttpServer::HttpServer(WifiService& wifi, FileSystemService& storage, SystemMetrics& metrics,
                       scheduler::SchedulerService& scheduler, modules::ModuleService& modules,
                       settings::SettingsService& settings, terminal::TerminalService& terminal,
                       database::DatabaseService& database, network::TunnelService& tunnel,
                       modules::ModuleCatalog& catalog, modules::ModuleRuntime& module_runtime,
                       camera::CameraService& camera)
    : wifi_(wifi),
      storage_(storage),
      metrics_(metrics),
      scheduler_(scheduler),
      modules_(modules),
      catalog_(catalog),
      module_runtime_(module_runtime),
      camera_(camera),
      settings_(settings),
      terminal_(terminal),
      database_(database),
      tunnel_(tunnel) {}

HttpServer::~HttpServer() {
    stop();
}

esp_err_t HttpServer::start(std::uint16_t port) {
    if (server_ != nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    httpd_config_t configuration = HTTPD_DEFAULT_CONFIG();
    configuration.server_port = port;
    // La pila del servidor HTTP tiene que soportar las consultas a SQLite
    // que ejecuta el modulo "Registros" (parser + VDBE).
    configuration.stack_size = 10240;
    configuration.max_uri_handlers = 48;
    configuration.max_open_sockets = 5;
    configuration.recv_wait_timeout = 10;
    // El tunel SSH puede pasar segundos sin aceptar datos (su conexion TCP con
    // pinggy es lenta e irregular): con 10 s el servidor abandonaba a mitad de
    // respuesta y el navegador recibia el fichero truncado.
    configuration.send_wait_timeout = 30;
    configuration.lru_purge_enable = true;
    configuration.keep_alive_enable = true;
    configuration.keep_alive_idle = 5;
    configuration.keep_alive_interval = 5;
    configuration.keep_alive_count = 3;
    configuration.uri_match_fn = httpd_uri_match_wildcard;

    esp_err_t result = httpd_start(&server_, &configuration);
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to start the HTTP server: %s", esp_err_to_name(result));
        server_ = nullptr;
        return result;
    }

    if (!register_handlers()) {
        ESP_LOGE(tag, "Unable to register all HTTP handlers");
        httpd_stop(server_);
        server_ = nullptr;
        return ESP_FAIL;
    }

    ESP_LOGI(tag, "HTTP server listening on port %u", static_cast<unsigned>(port));
    return ESP_OK;
}

esp_err_t HttpServer::stop() {
    if (server_ == nullptr) {
        return ESP_OK;
    }

    const esp_err_t result = httpd_stop(server_);
    server_ = nullptr;
    return result;
}

bool HttpServer::register_handlers() {
    const httpd_uri_t handlers[] = {
        {"/api/health", HTTP_GET, &HttpServer::health_handler, nullptr},
        {"/api/system", HTTP_GET, &HttpServer::system_handler, nullptr},
        {"/api/system/memory/free", HTTP_POST, &HttpServer::memory_free_handler, nullptr},
        {"/api/system/restart", HTTP_POST, &HttpServer::restart_handler, nullptr},
        {"/api/files", HTTP_GET, &HttpServer::list_files_handler, nullptr},
        {"/api/files/download", HTTP_GET, &HttpServer::download_file_handler, nullptr},
        {"/api/files/*", HTTP_PUT, &HttpServer::upload_file_handler, nullptr},
        {"/api/files/*", HTTP_DELETE, &HttpServer::delete_file_handler, nullptr},
        {"/api/directories", HTTP_POST, &HttpServer::create_directory_handler, nullptr},
        {"/api/schedules", HTTP_GET, &HttpServer::list_schedules_handler, nullptr},
        {"/api/schedules", HTTP_POST, &HttpServer::create_schedule_handler, nullptr},
        {"/api/schedules/*", HTTP_PUT, &HttpServer::update_schedule_handler, nullptr},
        {"/api/schedules/*", HTTP_DELETE, &HttpServer::delete_schedule_handler, nullptr},
        {"/api/schedules/*", HTTP_POST, &HttpServer::run_schedule_handler, nullptr},
        {"/api/scheduler/settings", HTTP_GET, &HttpServer::get_scheduler_settings_handler,
         nullptr},
        {"/api/scheduler/settings", HTTP_PUT, &HttpServer::update_scheduler_settings_handler,
         nullptr},
        {"/api/modules", HTTP_GET, &HttpServer::list_modules_handler, nullptr},
        {"/api/modules", HTTP_PUT, &HttpServer::update_modules_handler, nullptr},
        // Las rutas exactas se registran antes que la comodin: el servidor
        // HTTP usa la primera coincidencia y "/api/modules/*" tambien
        // encajaria con "/api/modules/catalog".
        {"/api/modules/catalog", HTTP_GET, &HttpServer::module_catalog_handler, nullptr},
        {"/api/modules/install", HTTP_POST, &HttpServer::install_module_handler, nullptr},
        {"/api/modules/cameras/live", HTTP_GET, &HttpServer::camera_live_handler, nullptr},
        {"/api/modules/*", HTTP_GET, &HttpServer::module_handler, nullptr},
        {"/api/modules/*", HTTP_PUT, &HttpServer::module_handler, nullptr},
        {"/api/modules/*", HTTP_DELETE, &HttpServer::module_handler, nullptr},
        {"/api/modules/*", HTTP_POST, &HttpServer::module_action_handler, nullptr},
        {"/api/settings/locale", HTTP_GET, &HttpServer::get_locale_handler, nullptr},
        {"/api/settings/locale", HTTP_PUT, &HttpServer::update_locale_handler, nullptr},
        {"/api/settings/site", HTTP_GET, &HttpServer::get_site_handler, nullptr},
        {"/api/terminal", HTTP_GET, &HttpServer::terminal_commands_handler, nullptr},
        {"/api/terminal", HTTP_POST, &HttpServer::terminal_handler, nullptr},
        {"/api/records", HTTP_GET, &HttpServer::list_records_handler, nullptr},
        {"/api/records", HTTP_POST, &HttpServer::create_record_handler, nullptr},
        {"/api/records/*", HTTP_GET, &HttpServer::get_record_handler, nullptr},
        {"/api/records/*", HTTP_PUT, &HttpServer::update_record_handler, nullptr},
        {"/api/records/*", HTTP_DELETE, &HttpServer::delete_record_handler, nullptr},
        {"/api/record-tables", HTTP_GET, &HttpServer::list_record_tables_handler, nullptr},
        {"/api/record-tables", HTTP_POST, &HttpServer::create_record_table_handler, nullptr},
        {"/api/record-tables/*", HTTP_GET, &HttpServer::record_table_handler, nullptr},
        {"/api/record-tables/*", HTTP_PUT, &HttpServer::record_table_handler, nullptr},
        {"/api/record-tables/*", HTTP_DELETE, &HttpServer::record_table_handler, nullptr},
        {"/api/record-tables/*", HTTP_POST, &HttpServer::record_row_handler, nullptr},
        {"/api/database", HTTP_GET, &HttpServer::database_status_handler, nullptr},
        {"/api/database/backup", HTTP_GET, &HttpServer::download_database_handler, nullptr},
        {"/api/database/restore", HTTP_POST, &HttpServer::restore_database_handler, nullptr},
        {"/api/tunnel", HTTP_GET, &HttpServer::tunnel_status_handler, nullptr},
        {"/", HTTP_GET, &HttpServer::root_handler, nullptr},
        {"/*", HTTP_GET, &HttpServer::static_file_handler, nullptr},
    };

    for (httpd_uri_t handler : handlers) {
        handler.user_ctx = this;
        const esp_err_t result = httpd_register_uri_handler(server_, &handler);
        if (result != ESP_OK) {
            ESP_LOGE(tag, "Unable to register %s: %s", handler.uri, esp_err_to_name(result));
            return false;
        }
    }
    return true;
}

bool HttpServer::is_authorized(httpd_req_t* request) const {
    if (!config::authentication_enabled()) {
        return true;
    }

    const std::size_t expected_length = strlen(config::admin_token);

    // Cabecera propia del panel: "X-Admin-Token". Es la que se usa cuando la
    // peticion atraviesa el tunel de pinggy, porque alli la cabecera
    // "Authorization" la consume el proxy para su propia autenticacion basica
    // y el navegador no puede enviar las dos a la vez.
    constexpr const char* token_header = "X-Admin-Token";
    const std::size_t token_header_length = httpd_req_get_hdr_value_len(request, token_header);
    if (token_header_length > 0) {
        std::vector<char> supplied(token_header_length + 1, '\0');
        if (httpd_req_get_hdr_value_str(request, token_header, supplied.data(),
                                        supplied.size()) == ESP_OK) {
            if (constant_time_equal(supplied.data(), token_header_length,
                                    config::admin_token, expected_length)) {
                return true;
            }
        }
    }

    const std::size_t header_length = httpd_req_get_hdr_value_len(request, "Authorization");
    if (header_length == 0) {
        return false;
    }

    std::vector<char> header(header_length + 1, '\0');
    if (httpd_req_get_hdr_value_str(request, "Authorization", header.data(), header.size()) != ESP_OK) {
        return false;
    }

    constexpr std::string_view bearer_prefix = "Bearer ";
    if (header.size() <= bearer_prefix.size() ||
        memcmp(header.data(), bearer_prefix.data(), bearer_prefix.size()) != 0) {
        return false;
    }

    const char* supplied_token = header.data() + bearer_prefix.size();
    const std::size_t supplied_length = header.size() - bearer_prefix.size() - 1;
    return constant_time_equal(supplied_token, supplied_length, config::admin_token,
                               expected_length);
}

bool HttpServer::is_cron_module_available() const {
    return modules_.enabled("cron");
}

bool HttpServer::is_files_module_available() const {
    return modules_.enabled("files");
}

bool HttpServer::is_terminal_module_available() const {
    return modules_.enabled("terminal");
}

bool HttpServer::is_records_module_available() const {
    return modules_.enabled("records");
}

bool HttpServer::is_cameras_module_available() const {
    return modules_.enabled("cameras");
}

esp_err_t HttpServer::health_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    return server != nullptr ? server->send_health(request) : ESP_FAIL;
}

esp_err_t HttpServer::system_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "A valid administration token is required");
    }
    return server->send_system(request);
}

esp_err_t HttpServer::memory_free_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "A valid administration token is required");
    }

    const MemoryRelease release = server->metrics_.release_memory();

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (root == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_number(root.get(), "free_before", static_cast<double>(release.free_before));
    add_number(root.get(), "free_after", static_cast<double>(release.free_after));
    add_number(root.get(), "released", static_cast<double>(release.released));
    add_number(root.get(), "largest_free_block",
               static_cast<double>(release.largest_free_block));
    add_number(root.get(), "minimum_free", static_cast<double>(release.minimum_free));
    add_bool(root.get(), "restart_advised", release.restart_advised);
    return send_json(request, "200 OK", root.get());
}

namespace {

// Reinicia el dispositivo cuando la respuesta HTTP ya ha salido por la red.
void restart_task(void* argument) {
    (void)argument;
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

}  // namespace

esp_err_t HttpServer::restart_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "A valid administration token is required");
    }

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (root == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_bool(root.get(), "restarting", true);
    const esp_err_t result = send_json(request, "200 OK", root.get());

    // El reinicio se agenda en otra tarea: si se hiciera aqui, la respuesta
    // se cortaria a mitad.
    if (xTaskCreate(restart_task, "restart", 3072, nullptr, 5, nullptr) != pdPASS) {
        ESP_LOGW("http", "Unable to schedule the restart");
    }
    return result;
}

esp_err_t HttpServer::list_files_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "A valid administration token is required");
    }
    if (!server->is_files_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Archivos está desactivado");
    }
    return server->send_file_list(request);
}

esp_err_t HttpServer::upload_file_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "A valid administration token is required");
    }
    if (!server->is_files_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Archivos está desactivado");
    }

    const std::optional<std::string> path = file_path_from_uri(request->uri);
    if (!path.has_value() || !FileSystemService::is_valid_path(*path)) {
        return send_error(request, "400 Bad Request", "invalid_path",
                          "The file path is missing or invalid");
    }

    const std::string name = FileSystemService::base_name(*path);
    if (!FileSystemService::is_valid_filename(name)) {
        return send_error(request, "400 Bad Request", "invalid_name",
                          "The file name is missing or invalid");
    }
    // La carpeta "modules/" esta reservada a los paquetes del usuario: un
    // paquete no puede suplantar una seccion del panel (cameras, bluetooth).
    if (modules::ModuleCatalog::is_reserved_package_path(*path)) {
        return send_error(request, "409 Conflict", "protected_file",
                          "Ese identificador pertenece a una sección del panel");
    }
    // El area privada del firmware (los datos de las secciones del panel) no
    // se puede modificar desde el gestor de archivos.
    if (FileSystemService::is_private_path(*path)) {
        return send_error(request, "409 Conflict", "protected_file",
                          "That folder belongs to the panel");
    }
    if (request->content_len > 0 &&
        static_cast<std::uint32_t>(request->content_len) > config::max_upload_bytes) {
        return send_error(request, "413 Content Too Large", "file_too_large",
                          "The uploaded file exceeds the configured size limit");
    }

    // La subida completa (fichero temporal, escritura y publicacion) se hace
    // con el almacenamiento bloqueado: LittleFS no admite dos operaciones a
    // la vez y el servicio Bluetooth tambien escribe en el.
    const auto storage_guard = server->storage_.lock();

    const bool replacing = server->storage_.file_exists(*path);
    TemporaryUpload upload;
    esp_err_t result = server->storage_.begin_upload(*path, upload);
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "Unable to create the temporary upload file");
    }

    char buffer[static_chunk_size];
    std::size_t remaining = request->content_len;
    while (remaining > 0) {
        const std::size_t requested = std::min(remaining, sizeof(buffer));
        const int received = httpd_req_recv(request, buffer, requested);
        if (received <= 0) {
            return send_error(request, "400 Bad Request", "incomplete_upload",
                              "The request body was not received completely");
        }

        result = upload.write(buffer, static_cast<std::size_t>(received));
        if (result != ESP_OK) {
            return send_error(request, "500 Internal Server Error", "write_error",
                              "Unable to write the uploaded file");
        }
        remaining -= static_cast<std::size_t>(received);
    }

    result = upload.commit();
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "commit_error",
                          "Unable to publish the uploaded file");
    }

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (root == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_string(root.get(), "name", name.c_str());
    add_string(root.get(), "path", path->c_str());
    add_number(root.get(), "size", static_cast<double>(request->content_len));
    add_bool(root.get(), "replaced", replacing);
    return send_json(request, replacing ? "200 OK" : "201 Created", root.get());
}

esp_err_t HttpServer::delete_file_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "A valid administration token is required");
    }
    if (!server->is_files_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Archivos está desactivado");
    }

    const std::optional<std::string> path = file_path_from_uri(request->uri);
    if (!path.has_value() || !FileSystemService::is_valid_path(*path)) {
        return send_error(request, "400 Bad Request", "invalid_path",
                          "The file path is missing or invalid");
    }

    const esp_err_t result = server->storage_.delete_entry(*path);
    if (result == ESP_ERR_NOT_FOUND) {
        return send_error(request, "404 Not Found", "not_found",
                          "The requested file does not exist");
    }
    if (result == ESP_ERR_NOT_SUPPORTED) {
        return send_error(request, "409 Conflict", "protected_file",
                          "Default web files cannot be deleted");
    }
    if (result == ESP_ERR_INVALID_ARG) {
        return send_error(request, "400 Bad Request", "invalid_path",
                          "The requested path cannot be deleted");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "delete_error",
                          "Unable to delete the requested file");
    }

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (root == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_string(root.get(), "path", path->c_str());
    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::download_file_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "A valid administration token is required");
    }
    if (!server->is_files_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Archivos está desactivado");
    }

    const std::optional<std::string> path = query_path_parameter(request);
    if (!path.has_value() || path->empty() || !FileSystemService::is_valid_path(*path)) {
        return send_error(request, "400 Bad Request", "invalid_path",
                          "The requested path is not valid");
    }

    return server->send_file_download(request, *path);
}

esp_err_t HttpServer::create_directory_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "A valid administration token is required");
    }
    if (!server->is_files_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Archivos está desactivado");
    }
    if (request->content_len > static_cast<int>(maximum_json_body_size)) {
        return send_error(request, "413 Content Too Large", "body_too_large",
                          "El cuerpo JSON supera el límite permitido");
    }

    std::string body;
    if (!read_json_body(request, body)) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "No se pudo leer el cuerpo JSON completo");
    }

    JsonPointer root(cJSON_ParseWithLength(body.data(), body.size()), &cJSON_Delete);
    if (!root) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "El cuerpo JSON no es válido");
    }

    std::string path;
    const std::optional<std::string> direct_path = json_string_value(root.get(), "path");
    if (direct_path.has_value()) {
        path = *direct_path;
    } else {
        const std::optional<std::string> name = json_string_value(root.get(), "name");
        if (!name.has_value()) {
            return send_error(request, "400 Bad Request", "invalid_directory",
                              "Se esperaba la ruta o el nombre de la carpeta");
        }
        const std::optional<std::string> parent = json_string_value(root.get(), "parent");
        path = FileSystemService::join_path(parent.value_or(""), *name);
    }

    if (!FileSystemService::is_valid_path(path) || path.empty()) {
        return send_error(request, "400 Bad Request", "invalid_path",
                          "La ruta de la carpeta no es válida");
    }
    // El area privada del firmware (los datos de las secciones del panel) no
    // se puede modificar desde el gestor de archivos.
    if (FileSystemService::is_private_path(path)) {
        return send_error(request, "409 Conflict", "protected_file",
                          "That folder belongs to the panel");
    }

    const esp_err_t result = server->storage_.create_directory(path);
    if (result == ESP_ERR_INVALID_STATE) {
        return send_error(request, "409 Conflict", "already_exists",
                          "Ya existe una entrada con ese nombre");
    }
    if (result == ESP_ERR_INVALID_ARG) {
        return send_error(request, "400 Bad Request", "invalid_path",
                          "La ruta de la carpeta no es válida");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "No se pudo crear la carpeta");
    }

    JsonPointer response(cJSON_CreateObject(), &cJSON_Delete);
    if (!response) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(response.get(), "ok", true);
    add_bool(response.get(), "created", true);
    add_string(response.get(), "path", path.c_str());
    add_string(response.get(), "parent", FileSystemService::parent_of(path).c_str());
    return send_json(request, "201 Created", response.get());
}

esp_err_t HttpServer::list_schedules_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_cron_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Tareas programadas está desactivado");
    }
    return server->send_schedule_list(request);
}

esp_err_t HttpServer::create_schedule_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_cron_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Tareas programadas está desactivado");
    }
    if (request->content_len > static_cast<int>(maximum_json_body_size)) {
        return send_error(request, "413 Content Too Large", "body_too_large",
                          "El cuerpo JSON supera el límite permitido");
    }

    std::string body;
    if (!read_json_body(request, body)) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "No se pudo leer el cuerpo JSON completo");
    }

    JsonPointer root(cJSON_ParseWithLength(body.data(), body.size()), &cJSON_Delete);
    if (!root) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "El cuerpo JSON no es válido");
    }

    scheduler::ScheduledTask task;
    std::string error_message;
    if (!parse_scheduled_task(root.get(), task, error_message)) {
        return send_error(request, "400 Bad Request", "invalid_task", error_message.c_str());
    }
    if (server->scheduler_.validate_task(task, error_message) != ESP_OK) {
        return send_error(request, "400 Bad Request", "invalid_task", error_message.c_str());
    }

    scheduler::ScheduledTask created;
    const esp_err_t result = server->scheduler_.create_task(task, created);
    if (result == ESP_ERR_NO_MEM) {
        return send_error(request, "409 Conflict", "too_many_tasks",
                          "Se alcanzó el límite de tareas programadas");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "No se pudo guardar la tarea programada");
    }
    return server->send_schedule(request, created);
}

esp_err_t HttpServer::update_schedule_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }

    if (!server->is_cron_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Tareas programadas está desactivado");
    }

    const std::optional<ScheduleUri> route = schedule_uri_from_request(request->uri, false);
    if (!route.has_value() || route->run_requested) {
        return send_error(request, "404 Not Found", "not_found",
                          "La tarea programada no existe");
    }
    if (request->content_len > static_cast<int>(maximum_json_body_size)) {
        return send_error(request, "413 Content Too Large", "body_too_large",
                          "El cuerpo JSON supera el límite permitido");
    }

    std::string body;
    if (!read_json_body(request, body)) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "No se pudo leer el cuerpo JSON completo");
    }
    JsonPointer root(cJSON_ParseWithLength(body.data(), body.size()), &cJSON_Delete);
    if (!root) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "El cuerpo JSON no es válido");
    }

    scheduler::ScheduledTask task;
    std::string error_message;
    if (!parse_scheduled_task(root.get(), task, error_message)) {
        return send_error(request, "400 Bad Request", "invalid_task", error_message.c_str());
    }
    if (server->scheduler_.validate_task(task, error_message) != ESP_OK) {
        return send_error(request, "400 Bad Request", "invalid_task", error_message.c_str());
    }

    const esp_err_t result = server->scheduler_.update_task(route->id, task);
    if (result == ESP_ERR_NOT_FOUND) {
        return send_error(request, "404 Not Found", "not_found",
                          "La tarea programada no existe");
    }
    if (result == ESP_ERR_INVALID_ARG) {
        return send_error(request, "400 Bad Request", "invalid_task", error_message.c_str());
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "No se pudo actualizar la tarea programada");
    }

    const std::optional<scheduler::ScheduledTask> updated =
        server->scheduler_.task(route->id);
    if (!updated.has_value()) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "No se pudo leer la tarea actualizada");
    }
    return server->send_schedule(request, *updated);
}

esp_err_t HttpServer::delete_schedule_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }

    if (!server->is_cron_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Tareas programadas está desactivado");
    }

    const std::optional<ScheduleUri> route = schedule_uri_from_request(request->uri, false);
    if (!route.has_value() || route->run_requested) {
        return send_error(request, "404 Not Found", "not_found",
                          "La tarea programada no existe");
    }

    const esp_err_t result = server->scheduler_.delete_task(route->id);
    if (result == ESP_ERR_NOT_FOUND) {
        return send_error(request, "404 Not Found", "not_found",
                          "La tarea programada no existe");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "No se pudo eliminar la tarea programada");
    }

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_number(root.get(), "id", route->id);
    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::run_schedule_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }

    if (!server->is_cron_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Tareas programadas está desactivado");
    }

    const std::optional<ScheduleUri> route = schedule_uri_from_request(request->uri, true);
    if (!route.has_value() || !route->run_requested) {
        return send_error(request, "404 Not Found", "not_found",
                          "La tarea programada no existe");
    }

    const esp_err_t result = server->scheduler_.enqueue_run(route->id);
    if (result == ESP_ERR_NOT_FOUND) {
        return send_error(request, "404 Not Found", "not_found",
                          "La tarea programada no existe");
    }
    if (result == ESP_ERR_INVALID_STATE) {
        return send_error(request, "409 Conflict", "already_running",
                          "La tarea ya está en cola de ejecución");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "execution_error",
                          "No se pudo encolar la ejecución de la tarea");
    }

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_bool(root.get(), "queued", true);
    add_number(root.get(), "id", route->id);
    add_string(root.get(), "message", "La tarea se encoló para ejecución");
    return send_json(request, "202 Accepted", root.get());
}

esp_err_t HttpServer::get_scheduler_settings_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_cron_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Tareas programadas está desactivado");
    }
    return server->send_scheduler_settings(request);
}

esp_err_t HttpServer::update_scheduler_settings_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_cron_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Tareas programadas está desactivado");
    }
    if (request->content_len > static_cast<int>(maximum_json_body_size)) {
        return send_error(request, "413 Content Too Large", "body_too_large",
                          "El cuerpo JSON supera el límite permitido");
    }

    std::string body;
    if (!read_json_body(request, body)) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "No se pudo leer el cuerpo JSON completo");
    }
    JsonPointer root(cJSON_ParseWithLength(body.data(), body.size()), &cJSON_Delete);
    if (!root) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "El cuerpo JSON no es válido");
    }

    const cJSON* offset = cJSON_GetObjectItemCaseSensitive(root.get(), "timezone_offset_minutes");
    if (!cJSON_IsNumber(offset)) {
        return send_error(request, "400 Bad Request", "invalid_settings",
                          "timezone_offset_minutes debe ser un número");
    }

    scheduler::SchedulerSettings settings = server->scheduler_.settings();
    settings.timezone_offset_minutes = static_cast<int>(offset->valuedouble);
    const esp_err_t result = server->scheduler_.update_settings(settings);
    if (result == ESP_ERR_INVALID_ARG) {
        return send_error(request, "400 Bad Request", "invalid_settings",
                          "El desfase horario debe estar entre -720 y 840 minutos");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "No se pudo guardar la configuración del programador");
    }
    return server->send_scheduler_settings(request);
}

esp_err_t HttpServer::list_modules_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    return server->send_module_list(request);
}

esp_err_t HttpServer::update_modules_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (request->content_len > static_cast<int>(maximum_json_body_size)) {
        return send_error(request, "413 Content Too Large", "body_too_large",
                          "El cuerpo JSON supera el límite permitido");
    }

    std::string body;
    if (!read_json_body(request, body)) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "No se pudo leer el cuerpo JSON completo");
    }
    JsonPointer root(cJSON_ParseWithLength(body.data(), body.size()), &cJSON_Delete);
    if (!root) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "El cuerpo JSON no es válido");
    }

    const cJSON* states = cJSON_GetObjectItemCaseSensitive(root.get(), "modules");
    if (states == nullptr || !cJSON_IsObject(states)) {
        return send_error(request, "400 Bad Request", "invalid_modules",
                          "Se esperaba un objeto JSON con la clave modules");
    }

    std::vector<std::pair<std::string, bool>> updates;
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, states) {
        if (item->string == nullptr || !cJSON_IsBool(item)) {
            return send_error(request, "400 Bad Request", "invalid_modules",
                              "Cada módulo debe estar activo o inactivo");
        }
        updates.emplace_back(item->string, cJSON_IsTrue(item));
    }
    if (updates.empty()) {
        return send_error(request, "400 Bad Request", "invalid_modules",
                          "No se recibió ningún cambio de estado");
    }

    const esp_err_t result = server->modules_.set_enabled(updates);
    if (result == ESP_ERR_NOT_FOUND) {
        return send_error(request, "404 Not Found", "unknown_module",
                          "El módulo indicado no existe");
    }
    if (result == ESP_ERR_INVALID_ARG) {
        return send_error(request, "400 Bad Request", "required_module",
                          "El módulo Configuración no se puede desactivar");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "No se pudo guardar el estado de los módulos");
    }

    return server->send_module_list(request);
}

esp_err_t HttpServer::module_catalog_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    return server->send_module_catalog(request);
}

esp_err_t HttpServer::install_module_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (request->content_len > static_cast<int>(maximum_json_body_size)) {
        return send_error(request, "413 Content Too Large", "body_too_large",
                          "El cuerpo JSON supera el límite permitido");
    }

    std::string body;
    if (!read_json_body(request, body)) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "No se pudo leer el cuerpo JSON completo");
    }
    JsonPointer root(cJSON_ParseWithLength(body.data(), body.size()), &cJSON_Delete);
    if (!root) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "El cuerpo JSON no es válido");
    }

    const std::optional<std::string> id = json_string_value(root.get(), "id");
    if (!id.has_value() || !modules::ModuleCatalog::is_valid_id(*id)) {
        return send_error(request, "400 Bad Request", "invalid_module",
                          "El identificador del módulo no es válido");
    }

    if (modules::ModuleCatalog::is_builtin(*id)) {
        return send_error(request, "409 Conflict", "already_installed",
                          "El módulo forma parte del firmware: no se puede instalar");
    }

    if (server->catalog_.module(*id).has_value()) {
        return send_error(request, "409 Conflict", "already_installed",
                          "El módulo ya está instalado: actualiza sus archivos y usa PUT");
    }

    std::string error_message;
    const esp_err_t result = server->catalog_.install(*id, error_message);
    if (result != ESP_OK) {
        // El paquete no ha quedado registrado: se borra lo que se habia
        // subido para que no queden ficheros huerfanos. La carpeta "modules/"
        // esta protegida, asi que el gestor de archivos no los podria quitar.
        server->storage_.delete_entry(modules::ModuleCatalog::package_directory(*id), true);
    }
    if (result == ESP_ERR_NOT_FOUND) {
        return send_error(request, "404 Not Found", "package_not_found",
                          "No se encuentra el paquete del módulo: sube antes sus archivos");
    }
    if (result == ESP_ERR_INVALID_ARG || result == ESP_ERR_INVALID_SIZE) {
        return send_error(request, "400 Bad Request", "invalid_manifest",
                          error_message.c_str());
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "No se pudo registrar el módulo");
    }

    const std::optional<modules::InstalledModule> installed = server->catalog_.module(*id);
    if (!installed.has_value()) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "El módulo se registró pero no se puede leer");
    }
    return server->send_installed_module(request, *installed, "201 Created");
}

esp_err_t HttpServer::module_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }

    const std::optional<InstalledModuleUri> parsed = installed_module_uri(request->uri);
    if (!parsed.has_value()) {
        return send_error(request, "404 Not Found", "not_found",
                          "El módulo indicado no existe");
    }

    const std::optional<modules::InstalledModule> module = server->catalog_.module(parsed->id);
    if (!module.has_value()) {
        return send_error(request, "404 Not Found", "unknown_module",
                          "El módulo indicado no está instalado");
    }

    if (request->method == HTTP_GET) {
        // "GET /api/modules/<id>/asset?path=..." sirve un fichero del
        // directorio privado del modulo. La ruta se resuelve en el firmware:
        // el modulo solo puede leer sus propios datos.
        if (parsed->action == "asset") {
            return server->send_module_asset(request, *module);
        }
        return server->send_installed_module(request, *module);
    }

    if (request->method == HTTP_PUT) {
        // Los archivos se suben con el API de ficheros; al actualizar el
        // paquete se vuelve a validar el manifiesto.
        std::string error_message;
        const esp_err_t result = server->catalog_.install(parsed->id, error_message);
        if (result == ESP_ERR_NOT_FOUND) {
            return send_error(request, "404 Not Found", "package_not_found",
                              "No se encuentra el paquete del módulo");
        }
        if (result != ESP_OK) {
            return send_error(request, "400 Bad Request", "invalid_manifest",
                              error_message.c_str());
        }
        const std::optional<modules::InstalledModule> updated =
            server->catalog_.module(parsed->id);
        if (!updated.has_value()) {
            return send_error(request, "500 Internal Server Error", "storage_error",
                              "No se pudo leer el módulo actualizado");
        }
        return server->send_installed_module(request, *updated);
    }

    const esp_err_t result = server->catalog_.uninstall(parsed->id);
    if (result == ESP_ERR_NOT_FOUND) {
        return send_error(request, "404 Not Found", "unknown_module",
                          "El módulo indicado no está instalado");
    }
    if (result == ESP_ERR_INVALID_STATE) {
        return send_error(request, "403 Forbidden", "builtin_module",
                          "Las secciones del panel no se pueden desinstalar");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "No se pudo desinstalar el módulo");
    }

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    add_bool(root.get(), "ok", true);
    add_string(root.get(), "id", parsed->id.c_str());
    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::module_action_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }

    const std::optional<InstalledModuleUri> parsed = installed_module_uri(request->uri);
    if (!parsed.has_value() || parsed->action.empty()) {
        return send_error(request, "404 Not Found", "not_found",
                          "La acción indicada no existe");
    }

    if (parsed->action == "enable" || parsed->action == "disable") {
        const bool enabled = parsed->action == "enable";
        const esp_err_t result = server->catalog_.set_enabled(parsed->id, enabled);
        if (result == ESP_ERR_NOT_FOUND) {
            return send_error(request, "404 Not Found", "unknown_module",
                              "El módulo indicado no está instalado");
        }
        if (result == ESP_ERR_INVALID_STATE) {
            return send_error(request, "403 Forbidden", "builtin_module",
                              "Las secciones del panel se activan desde Configuración");
        }
        if (result != ESP_OK) {
            return send_error(request, "500 Internal Server Error", "storage_error",
                              "No se pudo guardar el estado del módulo");
        }
        const std::optional<modules::InstalledModule> module =
            server->catalog_.module(parsed->id);
        if (!module.has_value()) {
            return send_error(request, "500 Internal Server Error", "storage_error",
                              "No se pudo leer el módulo");
        }
        return server->send_installed_module(request, *module);
    }

    if (parsed->action != "invoke") {
        return send_error(request, "404 Not Found", "not_found",
                          "La acción indicada no existe");
    }

    if (request->content_len > static_cast<int>(maximum_json_body_size)) {
        return send_error(request, "413 Content Too Large", "body_too_large",
                          "El cuerpo JSON supera el límite permitido");
    }
    std::string body;
    if (!read_json_body(request, body)) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "No se pudo leer el cuerpo JSON completo");
    }
    JsonPointer root(cJSON_ParseWithLength(body.data(), body.size()), &cJSON_Delete);
    if (!root) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "El cuerpo JSON no es válido");
    }

    const std::optional<std::string> action = json_string_value(root.get(), "action");
    if (!action.has_value() || action->empty()) {
        return send_error(request, "400 Bad Request", "invalid_action",
                          "Falta el nombre de la acción");
    }

    std::string params = "{}";
    const cJSON* params_item = cJSON_GetObjectItemCaseSensitive(root.get(), "params");
    if (params_item != nullptr && !cJSON_IsNull(params_item)) {
        char* serialized = cJSON_PrintUnformatted(params_item);
        if (serialized == nullptr) {
            return send_error(request, "500 Internal Server Error", "storage_error",
                              "No se pudo preparar la acción");
        }
        params = serialized;
        cJSON_free(serialized);
    }

    const modules::InvokeResult result =
        server->module_runtime_.invoke(parsed->id, *action, params);

    const char* status = "200 OK";
    switch (result.status) {
        case modules::InvokeStatus::Ok:
            break;
        case modules::InvokeStatus::ModuleNotFound:
            status = "404 Not Found";
            break;
        case modules::InvokeStatus::ModuleDisabled:
            status = "403 Forbidden";
            break;
        case modules::InvokeStatus::PermissionDenied:
            status = "403 Forbidden";
            break;
        case modules::InvokeStatus::InvalidAction:
            status = "400 Bad Request";
            break;
        case modules::InvokeStatus::InvalidParameters:
            status = "400 Bad Request";
            break;
        case modules::InvokeStatus::NotFound:
            status = "404 Not Found";
            break;
        case modules::InvokeStatus::Failed:
            status = "500 Internal Server Error";
            break;
    }

    if (result.status != modules::InvokeStatus::Ok) {
        JsonPointer response(cJSON_CreateObject(), &cJSON_Delete);
        add_bool(response.get(), "ok", false);
        add_string(response.get(), "error", result.error_code.c_str());
        add_string(response.get(), "message", result.error_message.c_str());
        return send_json(request, status, response.get());
    }

    // La respuesta correcta se envia por trozos: el resultado puede ser grande
    // y copiarlo al arbol cJSON (mas su impresion) agotaba el heap con una
    // simple respuesta ONVIF de 8 KB.
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    set_security_headers(request, false);
    const char* data = result.data.empty() ? "null" : result.data.c_str();
    const std::size_t data_size = result.data.empty() ? 4 : result.data.size();
    constexpr char prefix[] = "{\"ok\":true,\"result\":";
    esp_err_t sent = httpd_resp_send_chunk(request, prefix, sizeof prefix - 1);
    if (sent == ESP_OK) {
        sent = httpd_resp_send_chunk(request, data, data_size);
    }
    if (sent == ESP_OK) {
        sent = httpd_resp_send_chunk(request, "}", 1);
    }
    if (sent != ESP_OK) {
        return sent;
    }
    return httpd_resp_send_chunk(request, nullptr, 0);
}

namespace {

// Contexto del directo de una camara: la peticion ya esta desacoplada de la
// tarea del servidor HTTP y la escribe la tarea del stream.
struct CameraLiveContext {
    httpd_req_t* request;
    std::string url;
    std::string user;
    std::string password;
    camera::CameraService* camera;
};

// Reenvia los paquetes RTP al navegador con un marco simple: 1 byte de tipo
// (0 = SPS/PPS del SDP, 1 = paquete RTP), 2 bytes de longitud (big endian) y el
// paquete tal cual. El navegador reensambla el H.264 y lo reproduce con Media
// Source Extensions; el ESP32 no decodifica nada y usa memoria fija.
//
// La respuesta se escribe a mano sobre el socket de la peticion asincrona, en
// vez de con httpd_resp_send_chunk: ese envia cada trozo en tres escrituras
// (longitud, datos y CRLF) que pueden bloquearse. Cuando el envio bloqueaba, la
// tarea dejaba de leer la camara, la cola de recepcion de lwIP retenia pbufs y
// el envio no progresaba (medido: un solo trozo de 4 KB tardo 13,5 s). Aqui el
// envio es no bloqueante: si el cliente no drena en unos segundos se corta el
// directo en vez de dejar la camara sin leer.
void camera_live_task(void* argument) {
    CameraLiveContext* context = static_cast<CameraLiveContext*>(argument);
    httpd_req_t* request = context->request;
    const int fd = httpd_req_to_sockfd(request);

    // Los paquetes se agrupan antes de enviarlos: un envio por paquete RTP
    // genera decenas de segmentos TCP pequenos por segundo. El buffer es fijo
    // y se reserva una sola vez: crecer un std::string a mitad de la captura
    // abortaba el proceso (ESP-IDF compila sin excepciones) cuando el heap
    // estaba fragmentado.
    constexpr std::size_t batch_limit = 4096;
    // Al principio se reservan 8 bytes para la linea hexadecimal de longitud
    // del trozo ("1000\r\n") y al final van 2 bytes de CRLF.
    constexpr std::size_t frame_prefix = 8;
    constexpr std::size_t frame_suffix = 2;
    constexpr std::size_t batch_capacity = frame_prefix + batch_limit + frame_suffix;
    char* buffer = static_cast<char*>(heap_caps_malloc(batch_capacity, MALLOC_CAP_8BIT));
    if (buffer == nullptr || fd < 0) {
        httpd_resp_set_status(request, "500 Internal Server Error");
        httpd_resp_send(request, "no_memory", HTTPD_RESP_USE_STRLEN);
        httpd_req_async_handler_complete(request);
        context->~CameraLiveContext();
        heap_caps_free(context);
        vTaskDelete(nullptr);
        return;
    }
    {
        const int nodelay = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
    }

    std::size_t used = 0;
    std::size_t sent_bytes = 0;
    std::int64_t stalled_since = 0;
    const std::int64_t stream_started = esp_timer_get_time();

    // Envia todo, sin bloquear la tarea: si el socket no admite mas, espera
    // como mucho 20 ms por hueco y como mucho 3 s seguidos de atasco.
    const auto send_raw = [&](const char* data, std::size_t size) -> bool {
        std::size_t sent = 0;
        while (sent < size) {
            const ssize_t written = send(fd, data + sent, size - sent, MSG_DONTWAIT);
            if (written > 0) {
                sent += static_cast<std::size_t>(written);
                stalled_since = 0;
                continue;
            }
            if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                if (stalled_since == 0) {
                    stalled_since = esp_timer_get_time();
                }
                if (esp_timer_get_time() - stalled_since > 3000000) {
                    return false;
                }
                fd_set writable;
                FD_ZERO(&writable);
                FD_SET(fd, &writable);
                timeval timeout{};
                timeout.tv_usec = 20000;
                select(fd + 1, nullptr, &writable, nullptr, &timeout);
                continue;
            }
            return false;
        }
        return true;
    };

    // Envia el trozo acumulado: linea hexadecimal, datos y CRLF en una sola
    // escritura.
    const auto flush = [&]() -> bool {
        if (used == 0) {
            return true;
        }
        char* cursor = buffer + frame_prefix;
        *--cursor = '\n';
        *--cursor = '\r';
        std::size_t value = used;
        do {
            const unsigned digit = value & 0x0f;
            *--cursor = static_cast<char>(digit < 10 ? '0' + digit : 'a' + digit - 10);
            value >>= 4;
        } while (value != 0);
        buffer[frame_prefix + used] = '\r';
        buffer[frame_prefix + used + 1] = '\n';
        sent_bytes += used;
        const std::size_t total =
            static_cast<std::size_t>(buffer + frame_prefix + used + frame_suffix - cursor);
        used = 0;
        return send_raw(cursor, total);
    };

    static const char response_header[] = "HTTP/1.1 200 OK\r\n"
                                          "Content-Type: application/octet-stream\r\n"
                                          "Cache-Control: no-store\r\n"
                                          "X-Content-Type-Options: nosniff\r\n"
                                          "Transfer-Encoding: chunked\r\n"
                                          "Connection: close\r\n"
                                          "\r\n";

    const esp_err_t stream_result =
        send_raw(response_header, sizeof(response_header) - 1)
            ? context->camera->stream_rtsp(
                  context->url, context->user, context->password,
                  [&](bool parameter_sets, const char* data, std::size_t size) {
                      if (3 + size > batch_limit) {
                          // No cabe en el marco: se descarta el paquete.
                          return true;
                      }
                      if (used + 3 + size > batch_limit && !flush()) {
                          return false;
                      }
                      buffer[frame_prefix + used++] = parameter_sets ? 0 : 1;
                      buffer[frame_prefix + used++] = static_cast<char>((size >> 8) & 0xFF);
                      buffer[frame_prefix + used++] = static_cast<char>(size & 0xFF);
                      std::memcpy(buffer + frame_prefix + used, data, size);
                      used += size;
                      return used < batch_limit || flush();
                  })
            : ESP_FAIL;
    flush();
    send_raw("0\r\n\r\n", 5);
    ESP_LOGI("http", "Camera live stream ended: %s (%u sent in %u ms)",
             esp_err_to_name(stream_result), static_cast<unsigned>(sent_bytes),
             static_cast<unsigned>((esp_timer_get_time() - stream_started) / 1000));
    heap_caps_free(buffer);

    httpd_req_async_handler_complete(request);
    context->~CameraLiveContext();
    heap_caps_free(context);
    vTaskDelete(nullptr);
}

}  // namespace

esp_err_t HttpServer::camera_live_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_cameras_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "La sección Cámaras está desactivada");
    }

    char query[320];
    char raw_url[200];
    if (httpd_req_get_url_query_str(request, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "url", raw_url, sizeof(raw_url)) != ESP_OK) {
        return send_error(request, "400 Bad Request", "invalid_parameters",
                          "Falta la URL RTSP");
    }
    const std::optional<std::string> url = decode_uri_component(raw_url);
    if (!url.has_value() || url->rfind("rtsp://", 0) != 0) {
        return send_error(request, "400 Bad Request", "invalid_parameters",
                          "La URL debe empezar por rtsp://");
    }
    std::string user;
    std::string password;
    char value[160];
    if (httpd_query_key_value(query, "user", value, sizeof(value)) == ESP_OK) {
        user = decode_uri_component(value).value_or("");
    }
    if (httpd_query_key_value(query, "password", value, sizeof(value)) == ESP_OK) {
        password = decode_uri_component(value).value_or("");
    }

    // La conexion se desacopla de la tarea del servidor HTTP (que sigue
    // atendiendo al panel) y el stream lo escribe una tarea propia.
    httpd_req_t* async = nullptr;
    if (httpd_req_async_handler_begin(request, &async) != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "stream_error",
                          "No se pudo abrir el directo");
    }
    auto* context = static_cast<CameraLiveContext*>(
        heap_caps_malloc(sizeof(CameraLiveContext), MALLOC_CAP_8BIT));
    if (context == nullptr) {
        httpd_resp_set_status(async, "500 Internal Server Error");
        httpd_resp_send(async, "no_memory", HTTPD_RESP_USE_STRLEN);
        httpd_req_async_handler_complete(async);
        return ESP_OK;
    }
    new (context) CameraLiveContext{async, url.value(), user, password, &server->camera_};
    // 5 KB de pila: la sesion RTSP guarda sus buffers en el heap.
    if (xTaskCreate(camera_live_task, "camera-live", 5120, context, 5, nullptr) != pdPASS) {
        context->~CameraLiveContext();
        heap_caps_free(context);
        httpd_resp_set_status(async, "500 Internal Server Error");
        httpd_resp_send(async, "no_memory", HTTPD_RESP_USE_STRLEN);
        httpd_req_async_handler_complete(async);
        return ESP_OK;
    }
    return ESP_OK;
}

esp_err_t HttpServer::get_locale_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    // The language is not sensitive information: the interface has to be able
    // to pick it up before the administrator token is entered.
    return server->send_locale(request);
}

esp_err_t HttpServer::get_site_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    // The name of the site is not sensitive information either: the title of
    // the page has to be shown before the administrator token is entered.
    return server->send_site(request);
}

esp_err_t HttpServer::update_locale_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (request->content_len > static_cast<int>(maximum_json_body_size)) {
        return send_error(request, "413 Content Too Large", "body_too_large",
                          "El cuerpo JSON supera el límite permitido");
    }

    std::string body;
    if (!read_json_body(request, body)) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "No se pudo leer el cuerpo JSON completo");
    }
    JsonPointer root(cJSON_ParseWithLength(body.data(), body.size()), &cJSON_Delete);
    if (!root) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "El cuerpo JSON no es válido");
    }

    const cJSON* locale = cJSON_GetObjectItemCaseSensitive(root.get(), "locale");
    if (!cJSON_IsString(locale) || locale->valuestring == nullptr) {
        return send_error(request, "400 Bad Request", "invalid_locale",
                          "Se esperaba el idioma en la clave locale");
    }

    const esp_err_t result = server->settings_.set_locale(locale->valuestring);
    if (result == ESP_ERR_INVALID_ARG) {
        return send_error(request, "400 Bad Request", "invalid_locale",
                          "El idioma indicado no está disponible");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "No se pudo guardar el idioma de la interfaz");
    }

    return server->send_locale(request);
}

esp_err_t HttpServer::terminal_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_terminal_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Terminal está desactivado");
    }
    if (request->content_len > static_cast<int>(maximum_json_body_size)) {
        return send_error(request, "413 Content Too Large", "body_too_large",
                          "El cuerpo JSON supera el límite permitido");
    }

    std::string body;
    if (!read_json_body(request, body)) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "No se pudo leer el cuerpo JSON completo");
    }
    JsonPointer root(cJSON_ParseWithLength(body.data(), body.size()), &cJSON_Delete);
    if (!root) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "El cuerpo JSON no es válido");
    }

    const cJSON* command = cJSON_GetObjectItemCaseSensitive(root.get(), "command");
    if (!cJSON_IsString(command) || command->valuestring == nullptr) {
        return send_error(request, "400 Bad Request", "invalid_command",
                          "Se esperaba el comando en la clave command");
    }

    const terminal::CommandResult result = server->terminal_.execute(command->valuestring);
    JsonPointer response(cJSON_CreateObject(), &cJSON_Delete);
    if (!response) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(response.get(), "ok", result.ok);
    add_number(response.get(), "exit_code", result.exit_code);
    add_string(response.get(), "output", result.output.c_str());
    add_bool(response.get(), "clear", result.clear_screen);
    return send_json(request, "200 OK", response.get());
}

esp_err_t HttpServer::terminal_commands_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_terminal_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Terminal está desactivado");
    }

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);

    cJSON* commands = cJSON_AddArrayToObject(root.get(), "commands");
    if (commands == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    for (const terminal::CommandSummary& summary : terminal::TerminalService::commands()) {
        cJSON* item = cJSON_CreateObject();
        if (item == nullptr) {
            return ESP_ERR_NO_MEM;
        }
        cJSON_AddStringToObject(item, "name", summary.name.c_str());
        cJSON_AddStringToObject(item, "description_key", summary.description_key.c_str());
        cJSON_AddItemToArray(commands, item);
    }

    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_locale(httpd_req_t* request) {
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_string(root.get(), "locale", settings_.locale().c_str());

    cJSON* available = cJSON_AddArrayToObject(root.get(), "available");
    if (available == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    for (const std::string& locale : settings::SettingsService::available_locales()) {
        cJSON* item = cJSON_CreateString(locale.c_str());
        if (item == nullptr) {
            return ESP_ERR_NO_MEM;
        }
        cJSON_AddItemToArray(available, item);
    }

    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_site(httpd_req_t* request) {
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_string(root.get(), "site_name", config::site_name);

    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::root_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    return server != nullptr ? server->send_static_file(request, "index.html") : ESP_FAIL;
}

esp_err_t HttpServer::static_file_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }

    // La ruta no incluye la query string ("?v=2"), que no forma parte del
    // nombre del recurso.
    std::string raw_name(path_without_query(request->uri));
    if (!raw_name.empty() && raw_name.front() == '/') {
        raw_name.erase(raw_name.begin());
    }
    if (raw_name.empty()) {
        raw_name = "index.html";
    }

    const std::optional<std::string> name = decode_uri_component(raw_name);
    if (!name.has_value() || !FileSystemService::is_valid_path(*name)) {
        return send_error(request, "404 Not Found", "not_found",
                          "The requested resource does not exist");
    }

    // Los datos privados de un modulo no se sirven como recursos estaticos:
    // solo son accesibles a traves de las acciones del runtime, que comprueba
    // los permisos del manifiesto.
    if (modules::ModuleCatalog::is_private_data_path(*name)) {
        return send_error(request, "404 Not Found", "not_found",
                          "The requested resource does not exist");
    }

    return server->send_static_file(request, *name);
}

esp_err_t HttpServer::send_health(httpd_req_t* request) {
    const WifiSnapshot wifi = wifi_.snapshot();
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (root == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    add_string(root.get(), "status",
               wifi.state == WifiConnectionState::Connected ? "ok" : "degraded");
    add_number(root.get(), "uptime_ms",
               static_cast<double>(esp_timer_get_time() / 1000));
    add_bool(root.get(), "authentication_required", config::authentication_enabled());

    cJSON* connection = add_object(root.get(), "wifi");
    add_string(connection, "state", wifi_state_name(wifi.state));
    add_string(connection, "ip", wifi.ip_address);
    add_number(connection, "rssi", static_cast<double>(wifi.rssi));
    add_number(connection, "channel", static_cast<double>(wifi.channel));

    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_system(httpd_req_t* request) {
    StorageUsage storage_usage{};
    storage_.get_usage(storage_usage);
    const SystemSnapshot snapshot = metrics_.collect(storage_usage);

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (root == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    cJSON* device = add_object(root.get(), "device");
    add_string(device, "model", snapshot.chip_model.c_str());
    add_number(device, "revision", snapshot.chip_revision);
    add_number(device, "cores", snapshot.core_count);
    add_number(device, "cpu_mhz",
               static_cast<double>(snapshot.cpu_frequency_hz) / 1000000.0);
    add_string(device, "sdk_version", esp_get_idf_version());

    cJSON* cpu_load = add_array(device, "cpu_load_percent");
    for (const float load : snapshot.cpu_load_percent) {
        cJSON_AddItemToArray(cpu_load, cJSON_CreateNumber(load));
    }

    cJSON* memory = add_object(root.get(), "memory");
    add_number(memory, "heap_total", static_cast<double>(snapshot.heap_total));
    add_number(memory, "heap_free", static_cast<double>(snapshot.heap_free));
    add_number(memory, "heap_minimum_free",
               static_cast<double>(snapshot.heap_minimum_free));
    add_number(memory, "largest_free_block",
               static_cast<double>(snapshot.heap_largest_free_block));

    cJSON* psram = add_object(memory, "psram");
    add_bool(psram, "present", snapshot.psram_present);
    add_number(psram, "total", static_cast<double>(snapshot.psram_total));
    add_number(psram, "free", static_cast<double>(snapshot.psram_free));

    cJSON* storage = add_object(root.get(), "storage");
    add_number(storage, "flash_total", static_cast<double>(snapshot.flash_total));
    add_number(storage, "littlefs_total",
               static_cast<double>(snapshot.littlefs.total_bytes));
    add_number(storage, "littlefs_used",
               static_cast<double>(snapshot.littlefs.used_bytes));
    add_number(storage, "littlefs_free",
               static_cast<double>(snapshot.littlefs.free_bytes));

    cJSON* runtime = add_object(root.get(), "runtime");
    add_number(runtime, "uptime_ms", static_cast<double>(snapshot.uptime_ms));
    add_number(runtime, "task_count", snapshot.task_count);

    cJSON* partitions = add_array(root.get(), "partitions");
    for (const PartitionInfo& partition : snapshot.partitions) {
        cJSON* item = cJSON_CreateObject();
        if (item == nullptr) {
            continue;
        }
        add_string(item, "label", partition.label.c_str());
        add_number(item, "type", partition.type);
        add_number(item, "subtype", partition.subtype);
        add_number(item, "address", partition.address);
        add_number(item, "size", partition.size);
        cJSON_AddItemToArray(partitions, item);
    }

    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_file_list(httpd_req_t* request) {
    const std::optional<std::string> requested_path = query_path_parameter(request);
    if (!requested_path.has_value() || !FileSystemService::is_valid_path(*requested_path)) {
        return send_error(request, "400 Bad Request", "invalid_path",
                          "The requested path is not valid");
    }
    // El area privada del firmware (los datos de las secciones del panel) no
    // se lista: vive fuera de la raiz web y se gestiona desde cada seccion.
    if (FileSystemService::is_private_path(*requested_path)) {
        return send_error(request, "409 Conflict", "protected_file",
                          "That folder belongs to the panel");
    }

    std::vector<FileInfo> entries;
    const esp_err_t result = storage_.list_directory(*requested_path, entries);
    if (result == ESP_ERR_NOT_FOUND) {
        return send_error(request, "404 Not Found", "not_found",
                          "The requested directory does not exist");
    }
    if (result == ESP_ERR_INVALID_ARG) {
        return send_error(request, "400 Bad Request", "not_a_directory",
                          "The requested path is not a directory");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "Unable to read the LittleFS directory");
    }

    std::sort(entries.begin(), entries.end(), [](const FileInfo& left, const FileInfo& right) {
        if (left.directory != right.directory) {
            return left.directory;
        }
        return left.name < right.name;
    });

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (root == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_string(root.get(), "path", requested_path->c_str());
    add_string(root.get(), "parent", FileSystemService::parent_of(*requested_path).c_str());
    add_number(root.get(), "count", entries.size());

    // While the clock is not synchronized, LittleFS stores the uptime as the
    // modification time, so those timestamps are reported as unknown.
    const bool clock_synchronized = scheduler_.time_synchronized();

    cJSON* array = add_array(root.get(), "entries");
    for (const FileInfo& entry : entries) {
        cJSON* item = cJSON_CreateObject();
        if (item == nullptr) {
            continue;
        }
        std::int64_t modified_at = entry.modified_at;
        if (!clock_synchronized && modified_at > 0 && modified_at < 86400) {
            modified_at = 0;
        }
        add_string(item, "name", entry.name.c_str());
        add_string(item, "path", entry.path.c_str());
        add_string(item, "type", entry.directory ? "directory" : "file");
        add_number(item, "size", static_cast<double>(entry.size));
        add_number(item, "modified_at", static_cast<double>(modified_at));
        add_bool(item, "protected", entry.protected_file);
        cJSON_AddItemToArray(array, item);
    }

    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_schedule_list(httpd_req_t* request) {
    const std::vector<scheduler::ScheduledTask> tasks = scheduler_.tasks();
    const scheduler::SchedulerSettings settings = scheduler_.settings();

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_number(root.get(), "count", tasks.size());

    cJSON* time = add_object(root.get(), "time");
    add_bool(time, "synchronized", scheduler_.time_synchronized());
    add_number(time, "unix_time", static_cast<double>(scheduler_.unix_time()));
    add_number(time, "timezone_offset_minutes", settings.timezone_offset_minutes);

    cJSON* array = add_array(root.get(), "tasks");
    for (const scheduler::ScheduledTask& task : tasks) {
        cJSON* item = cJSON_CreateObject();
        if (item == nullptr) {
            continue;
        }
        add_number(item, "id", task.id);
        add_string(item, "name", task.name.c_str());
        add_string(item, "url", task.url.c_str());
        add_string(item, "method", scheduler::scheduled_method_name(task.method));
        add_string(item, "body", task.body.c_str());
        add_string(item, "cron_expression", task.cron_expression.c_str());
        add_bool(item, "enabled", task.enabled);
        add_bool(item, "pending_run", scheduler_.run_pending(task.id));
        add_number(item, "next_run_at", static_cast<double>(task.next_run_at));
        add_number(item, "last_run_at", static_cast<double>(task.last_run_at));
        add_number(item, "last_status_code", task.last_status_code);
        add_string(item, "last_error", task.last_error.c_str());

        cJSON* headers = add_array(item, "headers");
        for (const scheduler::ScheduledHttpHeader& header : task.headers) {
            cJSON* header_item = cJSON_CreateObject();
            if (header_item == nullptr) {
                continue;
            }
            add_string(header_item, "name", header.name.c_str());
            add_string(header_item, "value", header.value.c_str());
            cJSON_AddItemToArray(headers, header_item);
        }
        cJSON_AddItemToArray(array, item);
    }

    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_schedule(httpd_req_t* request,
                                    const scheduler::ScheduledTask& task) {
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_number(root.get(), "id", task.id);
    add_string(root.get(), "name", task.name.c_str());
    add_string(root.get(), "url", task.url.c_str());
    add_string(root.get(), "method", scheduler::scheduled_method_name(task.method));
    add_string(root.get(), "body", task.body.c_str());
    add_string(root.get(), "cron_expression", task.cron_expression.c_str());
    add_bool(root.get(), "enabled", task.enabled);
    add_bool(root.get(), "pending_run", scheduler_.run_pending(task.id));
    add_number(root.get(), "next_run_at", static_cast<double>(task.next_run_at));
    add_number(root.get(), "last_run_at", static_cast<double>(task.last_run_at));
    add_number(root.get(), "last_status_code", task.last_status_code);
    add_string(root.get(), "last_error", task.last_error.c_str());

    cJSON* headers = add_array(root.get(), "headers");
    for (const scheduler::ScheduledHttpHeader& header : task.headers) {
        cJSON* header_item = cJSON_CreateObject();
        if (header_item == nullptr) {
            continue;
        }
        add_string(header_item, "name", header.name.c_str());
        add_string(header_item, "value", header.value.c_str());
        cJSON_AddItemToArray(headers, header_item);
    }

    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_scheduler_settings(httpd_req_t* request) {
    const scheduler::SchedulerSettings settings = scheduler_.settings();
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_number(root.get(), "timezone_offset_minutes", settings.timezone_offset_minutes);
    add_string(root.get(), "ntp_server", "pool.ntp.org");
    add_bool(root.get(), "time_synchronized", scheduler_.time_synchronized());
    add_number(root.get(), "unix_time", static_cast<double>(scheduler_.unix_time()));
    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_module_list(httpd_req_t* request) {
    const std::vector<modules::ModuleDescriptor> available_modules = modules_.modules();
    // Los paquetes que ha instalado el usuario. Las secciones del firmware
    // (cameras, bluetooth) no son paquetes: viven en el panel.
    const std::vector<modules::InstalledModule> packages = catalog_.installed_modules();

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);

    cJSON* array = add_array(root.get(), "modules");
    std::size_t count = 0;
    for (const modules::ModuleDescriptor& descriptor : available_modules) {
        cJSON* item = cJSON_CreateObject();
        if (item == nullptr) {
            continue;
        }
        // Las secciones del firmware declaran sus permisos y sus limites en el
        // catalogo: el panel los necesita para ejecutar sus acciones.
        const std::optional<modules::InstalledModule> section =
            modules::ModuleCatalog::native_section(descriptor.id);
        if (section.has_value()) {
            modules::InstalledModule native = *section;
            native.label = descriptor.label;
            native.enabled = descriptor.enabled;
            add_installed_module(item, native, descriptor.required);
        } else {
            add_string(item, "id", descriptor.id.c_str());
            add_string(item, "label", descriptor.label.c_str());
            add_bool(item, "required", descriptor.required);
            add_bool(item, "enabled", descriptor.enabled);
            add_string(item, "origin", "builtin");
        }
        cJSON_AddItemToArray(array, item);
        ++count;
    }
    // Los paquetes instalados por el usuario aparecen en la misma lista, con
    // su origen.
    for (const modules::InstalledModule& module : packages) {
        cJSON* item = cJSON_CreateObject();
        if (item == nullptr) {
            continue;
        }
        add_installed_module(item, module);
        cJSON_AddItemToArray(array, item);
        ++count;
    }
    add_number(root.get(), "count", static_cast<double>(count));

    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_module_catalog(httpd_req_t* request) {
    // El catalogo solo lista los paquetes que puede instalar y quitar el
    // usuario: las secciones del panel no se desinstalan.
    const std::vector<modules::InstalledModule> installed_modules =
        catalog_.installed_modules();

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_number(root.get(), "count", installed_modules.size());

    cJSON* array = add_array(root.get(), "modules");
    for (const modules::InstalledModule& module : installed_modules) {
        cJSON* item = cJSON_CreateObject();
        if (item == nullptr) {
            continue;
        }
        add_installed_module(item, module);
        cJSON_AddItemToArray(array, item);
    }

    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_installed_module(httpd_req_t* request,
                                            const modules::InstalledModule& module,
                                            const char* status) {
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);

    cJSON* item = cJSON_CreateObject();
    if (item == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    add_installed_module(item, module);
    cJSON_AddItemToObject(root.get(), "module", item);

    return send_json(request, status, root.get());
}

esp_err_t HttpServer::send_module_asset(httpd_req_t* request,
                                        const modules::InstalledModule& module) {
    // Un modulo solo puede servir los ficheros de su propio directorio privado.
    // La ruta es relativa a ese directorio y el firmware la resuelve: no hay
    // forma de salir de el ("..", rutas absolutas o componentes ocultos se
    // rechazan). Asi un paquete no puede leer los datos de otro modulo ni los
    // del area privada del firmware.
    if (!module.permissions.storage) {
        return send_error(request, "403 Forbidden", "module_permission_denied",
                          "El módulo no tiene permiso de almacenamiento");
    }
    // Un modulo desactivado no sirve sus ficheros. El estado de las secciones
    // del panel lo guarda "ModuleService" y el de los paquetes, el catalogo.
    const bool enabled = module.builtin ? modules_.enabled(module.id) : module.enabled;
    if (!enabled) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo está desactivado");
    }

    const std::optional<std::string> requested = query_path_parameter(request);
    if (!requested.has_value() || requested->empty()) {
        return send_error(request, "400 Bad Request", "invalid_path",
                          "The requested path is not valid");
    }

    // Se admite la ruta relativa al directorio de datos del modulo y la
    // ruta absoluta (con el directorio delante): en los dos casos el
    // resultado queda dentro del directorio del modulo.
    std::string relative = *requested;
    const std::string directory = modules::ModuleCatalog::data_directory(module.id);
    if (relative.starts_with(directory + "/")) {
        relative = relative.substr(directory.size() + 1);
    }

    const std::optional<std::string> full =
        modules::ModuleCatalog::resolve_data_path(module.id, relative);
    if (!full.has_value()) {
        return send_error(request, "400 Bad Request", "invalid_path",
                          "The requested path is not valid");
    }

    return send_file_download(request, *full);
}

esp_err_t HttpServer::send_file_download(httpd_req_t* request, const std::string& path) {
    // El fichero se lee entero con el almacenamiento bloqueado.
    const auto storage_guard = storage_.lock();

    FILE* file = nullptr;
    std::size_t file_size = 0;
    const esp_err_t open_result = storage_.open_file(path, file, file_size);

    if (open_result == ESP_ERR_NOT_FOUND) {
        return send_error(request, "404 Not Found", "not_found",
                          "The requested file does not exist");
    }
    if (open_result == ESP_ERR_INVALID_ARG) {
        // La ruta existe, pero no es un fichero (una carpeta, por ejemplo).
        return send_error(request, "400 Bad Request", "not_a_file",
                          "The requested path is not a file");
    }
    if (open_result != ESP_OK || file == nullptr) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "Unable to read the requested file");
    }

    const std::string name = FileSystemService::base_name(path);
    const std::string disposition = attachment_header(name);

    httpd_resp_set_type(request, content_type_for(name));
    httpd_resp_set_hdr(request, "Content-Disposition", disposition.c_str());
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    set_security_headers(request, false);

    char buffer[static_chunk_size];
    while (true) {
        const std::size_t bytes_read = std::fread(buffer, 1, sizeof(buffer), file);
        if (bytes_read > 0) {
            const esp_err_t send_result = httpd_resp_send_chunk(request, buffer, bytes_read);
            if (send_result != ESP_OK) {
                std::fclose(file);
                return send_result;
            }
        }
        if (bytes_read < sizeof(buffer)) {
            break;
        }
    }
    std::fclose(file);
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t HttpServer::send_static_file(httpd_req_t* request, const std::string& name) {
    // El fichero se lee entero con el almacenamiento bloqueado.
    const auto storage_guard = storage_.lock();

    // Si el navegador admite gzip y existe la version comprimida, se sirve
    // esa: el texto del panel encoge unas cuatro veces, y por el tunel SSH
    // (unos pocos KB/s) eso decide si la pagina llega a cargar. La copia
    // incrustada en el firmware no esta comprimida.
    FILE* file = nullptr;
    std::size_t file_size = 0;
    bool compressed = false;
    esp_err_t open_result = ESP_ERR_NOT_FOUND;
    if (encoding_accepted(request, "gzip")) {
        open_result = storage_.open_file(name + ".gz", file, file_size);
        compressed = open_result == ESP_OK && file != nullptr;
    }
    if (!compressed) {
        file = nullptr;
        file_size = 0;
        open_result = storage_.open_file(name, file, file_size);
    }

    httpd_resp_set_type(request, content_type_for(name));
    httpd_resp_set_hdr(request, "Cache-Control", "no-cache");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    // La respuesta depende de "Accept-Encoding": las caches no pueden
    // reutilizarla para un cliente que no admite gzip.
    httpd_resp_set_hdr(request, "Vary", "Accept-Encoding");
    if (compressed) {
        httpd_resp_set_hdr(request, "Content-Encoding", "gzip");
    }
    // Los paquetes instalados por el usuario pueden llevar scripts en linea:
    // su politica de seguridad es la misma, pero sin esa restriccion.
    set_security_headers(request, name.starts_with("modules/"));

    if (open_result == ESP_OK && file != nullptr) {
        char buffer[static_chunk_size];
        while (true) {
            const std::size_t bytes_read = std::fread(buffer, 1, sizeof(buffer), file);
            if (bytes_read > 0) {
                const esp_err_t send_result =
                    httpd_resp_send_chunk(request, buffer, bytes_read);
                if (send_result != ESP_OK) {
                    std::fclose(file);
                    return send_result;
                }
            }
            if (bytes_read < sizeof(buffer)) {
                break;
            }
        }
        std::fclose(file);
        return httpd_resp_send_chunk(request, nullptr, 0);
    }

    const std::optional<EmbeddedAsset> embedded = embedded_asset_for(name);
    if (!embedded.has_value()) {
        return send_error(request, "404 Not Found", "not_found",
                          "The requested resource does not exist");
    }

    return httpd_resp_send(request, embedded->data, embedded->size);
}

/*
 * Modulo "Registros": ABM sobre la tabla generica de la base de datos SQLite.
 */

esp_err_t HttpServer::list_records_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_records_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Registros está desactivado");
    }
    if (!server->database_.ready()) {
        return send_error(request, "503 Service Unavailable", "database_unavailable",
                          "La base de datos no está disponible");
    }
    return server->send_record_list(request);
}

esp_err_t HttpServer::create_record_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_records_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Registros está desactivado");
    }
    if (!server->database_.ready()) {
        return send_error(request, "503 Service Unavailable", "database_unavailable",
                          "La base de datos no está disponible");
    }
    if (request->content_len > static_cast<int>(maximum_json_body_size)) {
        return send_error(request, "413 Content Too Large", "body_too_large",
                          "El cuerpo JSON supera el límite permitido");
    }

    std::string body;
    if (!read_json_body(request, body)) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "No se pudo leer el cuerpo JSON completo");
    }
    JsonPointer root(cJSON_ParseWithLength(body.data(), body.size()), &cJSON_Delete);
    if (!root) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "El cuerpo JSON no es válido");
    }

    database::RecordInput input;
    std::string error_message;
    if (!parse_record_input(root.get(), input, error_message)) {
        return send_error(request, "400 Bad Request", "invalid_record", error_message.c_str());
    }

    database::Record created;
    const esp_err_t result = server->database_.create(input, created);
    if (result == ESP_ERR_INVALID_ARG) {
        std::string validation_message;
        server->database_.validate(input, validation_message);
        return send_error(request, "400 Bad Request", "invalid_record",
                          validation_message.c_str());
    }
    if (result == ESP_ERR_NO_MEM) {
        return send_error(request, "409 Conflict", "too_many_records",
                          "Se alcanzó el límite de registros almacenados");
    }
    if (result == ESP_ERR_INVALID_SIZE) {
        return send_error(request, "507 Insufficient Storage", "database_full",
                          "La base de datos está llena; borra registros o tablas");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "database_error",
                          "No se pudo guardar el registro");
    }
    return server->send_record(request, created);
}

esp_err_t HttpServer::get_record_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_records_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Registros está desactivado");
    }
    if (!server->database_.ready()) {
        return send_error(request, "503 Service Unavailable", "database_unavailable",
                          "La base de datos no está disponible");
    }

    const std::optional<std::int64_t> id = record_id_from_request(request->uri);
    if (!id.has_value()) {
        return send_error(request, "404 Not Found", "not_found",
                          "El registro no existe");
    }

    const std::optional<database::Record> record = server->database_.find(*id);
    if (!record.has_value()) {
        return send_error(request, "404 Not Found", "not_found", "El registro no existe");
    }
    return server->send_record(request, *record);
}

esp_err_t HttpServer::update_record_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_records_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Registros está desactivado");
    }
    if (!server->database_.ready()) {
        return send_error(request, "503 Service Unavailable", "database_unavailable",
                          "La base de datos no está disponible");
    }

    const std::optional<std::int64_t> id = record_id_from_request(request->uri);
    if (!id.has_value()) {
        return send_error(request, "404 Not Found", "not_found", "El registro no existe");
    }
    if (request->content_len > static_cast<int>(maximum_json_body_size)) {
        return send_error(request, "413 Content Too Large", "body_too_large",
                          "El cuerpo JSON supera el límite permitido");
    }

    std::string body;
    if (!read_json_body(request, body)) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "No se pudo leer el cuerpo JSON completo");
    }
    JsonPointer root(cJSON_ParseWithLength(body.data(), body.size()), &cJSON_Delete);
    if (!root) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "El cuerpo JSON no es válido");
    }

    database::RecordInput input;
    std::string error_message;
    if (!parse_record_input(root.get(), input, error_message)) {
        return send_error(request, "400 Bad Request", "invalid_record", error_message.c_str());
    }

    database::Record updated;
    const esp_err_t result = server->database_.update(*id, input, updated);
    if (result == ESP_ERR_INVALID_ARG) {
        std::string validation_message;
        server->database_.validate(input, validation_message);
        return send_error(request, "400 Bad Request", "invalid_record",
                          validation_message.c_str());
    }
    if (result == ESP_ERR_NOT_FOUND) {
        return send_error(request, "404 Not Found", "not_found", "El registro no existe");
    }
    if (result == ESP_ERR_INVALID_SIZE) {
        return send_error(request, "507 Insufficient Storage", "database_full",
                          "La base de datos está llena; borra registros o tablas");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "database_error",
                          "No se pudo actualizar el registro");
    }
    return server->send_record(request, updated);
}

esp_err_t HttpServer::delete_record_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_records_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Registros está desactivado");
    }
    if (!server->database_.ready()) {
        return send_error(request, "503 Service Unavailable", "database_unavailable",
                          "La base de datos no está disponible");
    }

    const std::optional<std::int64_t> id = record_id_from_request(request->uri);
    if (!id.has_value()) {
        return send_error(request, "404 Not Found", "not_found", "El registro no existe");
    }

    const esp_err_t result = server->database_.remove(*id);
    if (result == ESP_ERR_NOT_FOUND) {
        return send_error(request, "404 Not Found", "not_found", "El registro no existe");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "database_error",
                          "No se pudo eliminar el registro");
    }

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_bool(root.get(), "deleted", true);
    add_number(root.get(), "id", static_cast<double>(*id));
    return send_json(request, "200 OK", root.get());
}

/*
 * Tablas personalizadas del modulo "Registros": el usuario define sus propias
 * tablas con los campos que necesita y guarda filas en ellas.
 */

esp_err_t HttpServer::list_record_tables_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_records_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Registros está desactivado");
    }
    if (!server->database_.ready()) {
        return send_error(request, "503 Service Unavailable", "database_unavailable",
                          "La base de datos no está disponible");
    }
    return server->send_record_table_list(request);
}

esp_err_t HttpServer::create_record_table_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_records_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Registros está desactivado");
    }
    if (!server->database_.ready()) {
        return send_error(request, "503 Service Unavailable", "database_unavailable",
                          "La base de datos no está disponible");
    }
    if (request->content_len > static_cast<int>(maximum_json_body_size)) {
        return send_error(request, "413 Content Too Large", "body_too_large",
                          "El cuerpo JSON supera el límite permitido");
    }

    std::string body;
    if (!read_json_body(request, body)) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "No se pudo leer el cuerpo JSON completo");
    }
    JsonPointer root(cJSON_ParseWithLength(body.data(), body.size()), &cJSON_Delete);
    if (!root) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "El cuerpo JSON no es válido");
    }

    database::TableDefinition definition;
    std::string error_message;
    if (!parse_table_definition(root.get(), definition, error_message)) {
        return send_error(request, "400 Bad Request", "invalid_table", error_message.c_str());
    }

    database::TableDefinition created;
    const esp_err_t result = server->database_.create_table(definition, created);
    if (result == ESP_ERR_INVALID_ARG) {
        std::string validation_message;
        server->database_.validate_table(definition, validation_message);
        if (validation_message.empty()) {
            validation_message = "Ya existe una tabla con ese nombre";
        }
        return send_error(request, "400 Bad Request", "invalid_table",
                          validation_message.c_str());
    }
    if (result == ESP_ERR_NO_MEM) {
        return send_error(request, "409 Conflict", "too_many_tables",
                          "Se alcanzó el límite de tablas propias");
    }
    if (result == ESP_ERR_INVALID_SIZE) {
        return send_error(request, "507 Insufficient Storage", "database_full",
                          "La base de datos está llena; borra registros o tablas");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "database_error",
                          "No se pudo crear la tabla");
    }
    return server->send_record_table(request, created);
}

esp_err_t HttpServer::record_table_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_records_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Registros está desactivado");
    }
    if (!server->database_.ready()) {
        return send_error(request, "503 Service Unavailable", "database_unavailable",
                          "La base de datos no está disponible");
    }

    const std::optional<RecordTableUri> target = record_table_uri_from_request(request->uri);
    if (!target.has_value()) {
        return send_error(request, "404 Not Found", "not_found", "La tabla no existe");
    }

    if (request->method == HTTP_GET) {
        if (target->rows_collection) {
            return server->send_record_row_list(request);
        }
        if (target->has_row) {
            const std::optional<database::TableRow> row =
                server->database_.get_row(target->table_id, target->row_id);
            if (!row.has_value()) {
                return send_error(request, "404 Not Found", "not_found", "La fila no existe");
            }
            return server->send_record_row(request, *row);
        }
        const std::optional<database::TableDefinition> definition =
            server->database_.find_table(target->table_id);
        if (!definition.has_value()) {
            return send_error(request, "404 Not Found", "not_found", "La tabla no existe");
        }
        return server->send_record_table(request, *definition);
    }

    if (request->method == HTTP_DELETE) {
        if (target->has_row) {
            const esp_err_t result =
                server->database_.remove_row(target->table_id, target->row_id);
            if (result == ESP_ERR_NOT_FOUND) {
                return send_error(request, "404 Not Found", "not_found", "La fila no existe");
            }
            if (result != ESP_OK) {
                return send_error(request, "500 Internal Server Error", "database_error",
                                  "No se pudo eliminar la fila");
            }
            JsonPointer response(cJSON_CreateObject(), &cJSON_Delete);
            if (!response) {
                return ESP_ERR_NO_MEM;
            }
            add_bool(response.get(), "ok", true);
            add_bool(response.get(), "deleted", true);
            add_number(response.get(), "id", static_cast<double>(target->row_id));
            return send_json(request, "200 OK", response.get());
        }

        const esp_err_t result = server->database_.remove_table(target->table_id);
        if (result == ESP_ERR_NOT_FOUND) {
            return send_error(request, "404 Not Found", "not_found", "La tabla no existe");
        }
        if (result != ESP_OK) {
            return send_error(request, "500 Internal Server Error", "database_error",
                              "No se pudo eliminar la tabla");
        }
        JsonPointer response(cJSON_CreateObject(), &cJSON_Delete);
        if (!response) {
            return ESP_ERR_NO_MEM;
        }
        add_bool(response.get(), "ok", true);
        add_bool(response.get(), "deleted", true);
        add_number(response.get(), "id", static_cast<double>(target->table_id));
        return send_json(request, "200 OK", response.get());
    }

    if (request->method == HTTP_PUT) {
        if (request->content_len > static_cast<int>(maximum_json_body_size)) {
            return send_error(request, "413 Content Too Large", "body_too_large",
                              "El cuerpo JSON supera el límite permitido");
        }
        std::string body;
        if (!read_json_body(request, body)) {
            return send_error(request, "400 Bad Request", "invalid_json",
                              "No se pudo leer el cuerpo JSON completo");
        }
        JsonPointer root(cJSON_ParseWithLength(body.data(), body.size()), &cJSON_Delete);
        if (!root) {
            return send_error(request, "400 Bad Request", "invalid_json",
                              "El cuerpo JSON no es válido");
        }

        if (target->has_row) {
            std::vector<std::string> values;
            std::string error_message;
            if (!parse_row_values(root.get(), values, error_message)) {
                return send_error(request, "400 Bad Request", "invalid_row",
                                  error_message.c_str());
            }

            const std::optional<database::TableDefinition> definition =
                server->database_.find_table(target->table_id);
            if (!definition.has_value()) {
                return send_error(request, "404 Not Found", "not_found", "La tabla no existe");
            }

            const esp_err_t result = server->database_.update_row(target->table_id,
                                                                  target->row_id, values);
            if (result == ESP_ERR_INVALID_ARG) {
                std::string validation_message;
                server->database_.validate_values(definition->fields, values,
                                                  validation_message);
                return send_error(request, "400 Bad Request", "invalid_row",
                                  validation_message.c_str());
            }
            if (result == ESP_ERR_NOT_FOUND) {
                return send_error(request, "404 Not Found", "not_found", "La fila no existe");
            }
            if (result == ESP_ERR_INVALID_SIZE) {
                return send_error(request, "507 Insufficient Storage", "database_full",
                                  "La base de datos está llena; borra filas o tablas");
            }
            if (result != ESP_OK) {
                return send_error(request, "500 Internal Server Error", "database_error",
                                  "No se pudo actualizar la fila");
            }

            const std::optional<database::TableRow> row =
                server->database_.get_row(target->table_id, target->row_id);
            if (row.has_value()) {
                return server->send_record_row(request, *row);
            }
            return send_error(request, "404 Not Found", "not_found", "La fila no existe");
        }

        database::TableDefinition definition;
        std::string error_message;
        if (!parse_table_definition(root.get(), definition, error_message)) {
            return send_error(request, "400 Bad Request", "invalid_table",
                              error_message.c_str());
        }

        const esp_err_t result = server->database_.update_table(target->table_id, definition);
        if (result == ESP_ERR_INVALID_ARG) {
            std::string validation_message;
            server->database_.validate_table(definition, validation_message);
            if (validation_message.empty()) {
                validation_message = "Ya existe una tabla con ese nombre";
            }
            return send_error(request, "400 Bad Request", "invalid_table",
                              validation_message.c_str());
        }
        if (result == ESP_ERR_NOT_FOUND) {
            return send_error(request, "404 Not Found", "not_found", "La tabla no existe");
        }
        if (result == ESP_ERR_INVALID_SIZE) {
            return send_error(request, "507 Insufficient Storage", "database_full",
                              "La base de datos está llena; borra registros o tablas");
        }
        if (result != ESP_OK) {
            return send_error(request, "500 Internal Server Error", "database_error",
                              "No se pudo actualizar la tabla");
        }

        const std::optional<database::TableDefinition> stored =
            server->database_.find_table(target->table_id);
        if (!stored.has_value()) {
            return send_error(request, "404 Not Found", "not_found", "La tabla no existe");
        }
        return server->send_record_table(request, *stored);
    }

    return send_error(request, "405 Method Not Allowed", "method_not_allowed",
                      "El método no está permitido en esta ruta");
}

esp_err_t HttpServer::record_row_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_records_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Registros está desactivado");
    }
    if (!server->database_.ready()) {
        return send_error(request, "503 Service Unavailable", "database_unavailable",
                          "La base de datos no está disponible");
    }

    const std::optional<RecordTableUri> target = record_table_uri_from_request(request->uri);
    if (!target.has_value() || !target->rows_collection) {
        return send_error(request, "404 Not Found", "not_found", "La tabla no existe");
    }
    if (request->content_len > static_cast<int>(maximum_json_body_size)) {
        return send_error(request, "413 Content Too Large", "body_too_large",
                          "El cuerpo JSON supera el límite permitido");
    }

    std::string body;
    if (!read_json_body(request, body)) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "No se pudo leer el cuerpo JSON completo");
    }
    JsonPointer root(cJSON_ParseWithLength(body.data(), body.size()), &cJSON_Delete);
    if (!root) {
        return send_error(request, "400 Bad Request", "invalid_json",
                          "El cuerpo JSON no es válido");
    }

    std::vector<std::string> values;
    std::string error_message;
    if (!parse_row_values(root.get(), values, error_message)) {
        return send_error(request, "400 Bad Request", "invalid_row", error_message.c_str());
    }

    const std::optional<database::TableDefinition> definition =
        server->database_.find_table(target->table_id);
    if (!definition.has_value()) {
        return send_error(request, "404 Not Found", "not_found", "La tabla no existe");
    }

    std::int64_t created_id = 0;
    const esp_err_t result = server->database_.create_row(target->table_id, values, created_id);
    if (result == ESP_ERR_INVALID_ARG) {
        std::string validation_message;
        server->database_.validate_values(definition->fields, values, validation_message);
        return send_error(request, "400 Bad Request", "invalid_row",
                          validation_message.c_str());
    }
    if (result == ESP_ERR_NOT_FOUND) {
        return send_error(request, "404 Not Found", "not_found", "La tabla no existe");
    }
    if (result == ESP_ERR_NO_MEM) {
        return send_error(request, "409 Conflict", "too_many_rows",
                          "Se alcanzó el límite de filas de la tabla");
    }
    if (result == ESP_ERR_INVALID_SIZE) {
        return send_error(request, "507 Insufficient Storage", "database_full",
                          "La base de datos está llena; borra filas o tablas");
    }
    if (result != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "database_error",
                          "No se pudo guardar la fila");
    }

    database::TableRow row;
    row.id = created_id;
    row.values = values;
    row.created_at = 0;
    row.updated_at = 0;
    const std::optional<database::TableRow> stored =
        server->database_.get_row(target->table_id, created_id);
    if (stored.has_value()) {
        row = *stored;
    }
    return server->send_record_row(request, row);
}

esp_err_t HttpServer::send_record(httpd_req_t* request, const database::Record& record) {
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);

    cJSON* item = add_object(root.get(), "record");
    if (item == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    add_number(item, "id", static_cast<double>(record.id));
    add_string(item, "name", record.name.c_str());
    add_string(item, "category", record.category.c_str());
    add_number(item, "quantity", static_cast<double>(record.quantity));
    add_string(item, "notes", record.notes.c_str());
    add_number(item, "created_at", static_cast<double>(record.created_at));
    add_number(item, "updated_at", static_cast<double>(record.updated_at));

    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_record_list(httpd_req_t* request) {
    const std::vector<database::Record> records =
        database_.list(database::DatabaseService::default_list_limit);

    JsonStream stream(request);
    if (!stream.begin()) {
        return ESP_FAIL;
    }

    stream.write("{\"ok\":true,\"count\":");
    stream.write_number(static_cast<std::int64_t>(records.size()));
    stream.write(",\"records\":[");

    bool first = true;
    for (const database::Record& record : records) {
        cJSON* item = cJSON_CreateObject();
        if (item == nullptr) {
            return ESP_ERR_NO_MEM;
        }
        add_number(item, "id", static_cast<double>(record.id));
        add_string(item, "name", record.name.c_str());
        add_string(item, "category", record.category.c_str());
        add_number(item, "quantity", static_cast<double>(record.quantity));
        add_string(item, "notes", record.notes.c_str());
        add_number(item, "created_at", static_cast<double>(record.created_at));
        add_number(item, "updated_at", static_cast<double>(record.updated_at));

        char* serialized = cJSON_PrintUnformatted(item);
        cJSON_Delete(item);
        if (!first) {
            stream.write(",");
        }
        if (!stream.write_item(serialized)) {
            return ESP_FAIL;
        }
        first = false;
    }

    stream.write("]}");
    if (!stream.end()) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t HttpServer::send_record_table(httpd_req_t* request,
                                        const database::TableDefinition& definition) {
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);

    cJSON* item = create_table_definition(definition);
    if (item == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddItemToObject(root.get(), "table", item);

    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_record_table_list(httpd_req_t* request) {
    const std::vector<database::TableDefinition> tables = database_.list_tables();

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_number(root.get(), "count", static_cast<double>(tables.size()));

    cJSON* array = add_array(root.get(), "tables");
    if (array == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    for (const database::TableDefinition& definition : tables) {
        cJSON* item = create_table_definition(definition);
        if (item == nullptr) {
            continue;
        }
        cJSON_AddItemToArray(array, item);
    }

    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_record_row(httpd_req_t* request, const database::TableRow& row) {
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);

    cJSON* item = create_table_row(row);
    if (item == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddItemToObject(root.get(), "row", item);

    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_record_row_list(httpd_req_t* request) {
    const std::optional<RecordTableUri> target = record_table_uri_from_request(request->uri);
    if (!target.has_value()) {
        return ESP_ERR_INVALID_ARG;
    }

    const std::size_t limit =
        query_size_parameter(request, "limit", database::DatabaseService::default_list_limit,
                             database::DatabaseService::maximum_list_limit);
    const std::size_t offset =
        query_size_parameter(request, "offset", 0, database::DatabaseService::maximum_row_count);

    const std::vector<database::TableRow> rows = database_.list_rows(target->table_id, limit, offset);
    const std::optional<database::TableDefinition> definition =
        database_.find_table(target->table_id);

    JsonStream stream(request);
    if (!stream.begin()) {
        return ESP_FAIL;
    }

    stream.write("{\"ok\":true,\"count\":");
    stream.write_number(static_cast<std::int64_t>(rows.size()));
    stream.write(",\"total\":");
    stream.write_number(static_cast<std::int64_t>(
        definition.has_value() ? definition->row_count : 0));
    stream.write(",\"limit\":");
    stream.write_number(static_cast<std::int64_t>(limit));
    stream.write(",\"offset\":");
    stream.write_number(static_cast<std::int64_t>(offset));
    stream.write(",\"rows\":[");

    bool first = true;
    for (const database::TableRow& row : rows) {
        cJSON* item = create_table_row(row);
        if (item == nullptr) {
            continue;
        }
        char* serialized = cJSON_PrintUnformatted(item);
        cJSON_Delete(item);
        if (!first) {
            stream.write(",");
        }
        if (!stream.write_item(serialized)) {
            return ESP_FAIL;
        }
        first = false;
    }

    stream.write("]}");
    if (!stream.end()) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

/*
 * Copias de seguridad de la base de datos.
 *
 * La base de datos vive en su propia particion, fuera de la raiz web, asi que
 * no se puede descargar como un fichero estatico: hace falta una ruta
 * propia que ademas compruebe el token de administracion.
 */

esp_err_t HttpServer::database_status_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_records_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Registros está desactivado");
    }
    if (!server->database_.ready()) {
        return send_error(request, "503 Service Unavailable", "database_unavailable",
                          "La base de datos no está disponible");
    }
    return server->send_database_status(request);
}

esp_err_t HttpServer::download_database_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_records_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Registros está desactivado");
    }
    if (!server->database_.ready()) {
        return send_error(request, "503 Service Unavailable", "database_unavailable",
                          "La base de datos no está disponible");
    }
    return server->send_database_backup(request);
}

esp_err_t HttpServer::restore_database_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    if (!server->is_records_module_available()) {
        return send_error(request, "403 Forbidden", "module_disabled",
                          "El módulo Registros está desactivado");
    }
    if (!server->database_.ready()) {
        return send_error(request, "503 Service Unavailable", "database_unavailable",
                          "La base de datos no está disponible");
    }
    return server->restore_database(request);
}

esp_err_t HttpServer::tunnel_status_handler(httpd_req_t* request) {
    auto* server = static_cast<HttpServer*>(request->user_ctx);
    if (server == nullptr) {
        return ESP_FAIL;
    }
    if (!server->is_authorized(request)) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer");
        return send_error(request, "401 Unauthorized", "unauthorized",
                          "Se requiere un token de administración válido");
    }
    return server->send_tunnel_status(request);
}

esp_err_t HttpServer::send_database_status(httpd_req_t* request) {
    std::size_t free_bytes = 0;
    database_.free_space(free_bytes);

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (root == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    add_bool(root.get(), "ok", true);
    add_number(root.get(), "size", static_cast<double>(database_.snapshot_size()));
    add_number(root.get(), "free_bytes", static_cast<double>(free_bytes));
    add_number(root.get(), "records", static_cast<double>(database_.count()));
    add_number(root.get(), "tables", static_cast<double>(database_.list_tables().size()));
    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_database_backup(httpd_req_t* request) {
    const scheduler::SchedulerSettings settings = scheduler_.settings();
    // Sin sincronizar el reloj no se puede poner una fecha fiable en el
    // nombre del fichero, asi que se usa uno generico.
    const std::string name =
        scheduler_.time_synchronized()
            ? backup_file_name(scheduler_.unix_time(), settings.timezone_offset_minutes)
            : std::string("records.db");
    const std::string disposition = attachment_header(name);

    httpd_resp_set_type(request, "application/octet-stream");
    httpd_resp_set_hdr(request, "Content-Disposition", disposition.c_str());
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    set_security_headers(request, false);

    bool client_gone = false;
    const esp_err_t result = database_.export_snapshot(
        [request, &client_gone](const char* data, std::size_t size) {
            if (httpd_resp_send_chunk(request, data, size) != ESP_OK) {
                client_gone = true;
                return false;
            }
            return true;
        });

    if (client_gone) {
        return ESP_FAIL;
    }
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to export the database: %s", esp_err_to_name(result));
        return ESP_FAIL;
    }
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t HttpServer::restore_database(httpd_req_t* request) {
    // El servidor HTTP de ESP-IDF no admite cuerpos "chunked" (solo los
    // envia), asi que el tamaño de la copia siempre viene en "Content-Length".
    if (request->content_len == 0) {
        return send_error(request, "400 Bad Request", "invalid_backup",
                          "El archivo de la copia de seguridad está vacío");
    }
    if (request->content_len > maximum_backup_bytes) {
        return send_error(request, "413 Content Too Large", "backup_too_large",
                          "El archivo de la copia de seguridad supera el límite permitido");
    }
    const std::size_t declared_size = request->content_len;

    // La copia se guarda junto a la base de datos, asi que hace falta sitio
    // para el fichero nuevo mientras la base actual sigue en su sitio.
    std::size_t free_bytes = 0;
    if (database_.free_space(free_bytes) != ESP_OK) {
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "No se pudo comprobar el espacio de la partición");
    }
    if (free_bytes < declared_size + backup_space_reserve) {
        return send_error(request, "507 Insufficient Storage", "database_full",
                          "No hay espacio suficiente en la partición para la copia");
    }

    // El fichero temporal de la particion es unico: el mutex serializa las
    // restauraciones para que dos copias simultaneas no se pisen.
    const auto restore_guard = database_.lock_restore();

    const char* temporary_path = database::DatabaseService::restore_temporary_path();
    FILE* file = std::fopen(temporary_path, "wb");
    if (file == nullptr) {
        ESP_LOGE(tag, "Unable to create the restore temporary file: errno=%d", errno);
        return send_error(request, "500 Internal Server Error", "storage_error",
                          "No se pudo preparar el archivo de la copia de seguridad");
    }

    char buffer[static_chunk_size];
    std::size_t remaining = declared_size;
    std::size_t received_total = 0;
    bool complete = true;
    while (remaining > 0) {
        const std::size_t requested = std::min(remaining, sizeof(buffer));
        const int received = httpd_req_recv(request, buffer, requested);
        if (received <= 0) {
            complete = false;
            break;
        }
        if (std::fwrite(buffer, 1, static_cast<std::size_t>(received), file) !=
            static_cast<std::size_t>(received)) {
            complete = false;
            break;
        }
        received_total += static_cast<std::size_t>(received);
        remaining -= static_cast<std::size_t>(received);
    }

    const bool flushed = std::fflush(file) == 0 && fsync(fileno(file)) == 0;
    const bool closed = std::fclose(file) == 0;
    if (!complete || !flushed || !closed || received_total != declared_size) {
        std::remove(temporary_path);
        return send_error(request, "400 Bad Request", "incomplete_upload",
                          "No se pudo recibir el archivo de la copia de seguridad");
    }

    const esp_err_t result = database_.restore_snapshot(temporary_path);
    if (result == ESP_ERR_INVALID_ARG) {
        std::remove(temporary_path);
        return send_error(request, "400 Bad Request", "invalid_backup",
                          "El archivo no es una copia válida de la base de datos");
    }
    if (result == ESP_ERR_INVALID_SIZE) {
        std::remove(temporary_path);
        return send_error(request, "507 Insufficient Storage", "database_full",
                          "La base de datos está llena; borra registros o tablas");
    }
    if (result != ESP_OK) {
        std::remove(temporary_path);
        return send_error(request, "500 Internal Server Error", "database_error",
                          "No se pudo restaurar la copia de seguridad");
    }

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (root == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    add_bool(root.get(), "ok", true);
    add_bool(root.get(), "restored", true);
    add_number(root.get(), "size", static_cast<double>(received_total));
    return send_json(request, "200 OK", root.get());
}

esp_err_t HttpServer::send_tunnel_status(httpd_req_t* request) {
    const network::TunnelSnapshot snapshot = tunnel_.snapshot();

    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (root == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    add_bool(root.get(), "ok", true);
    // El tunel solo se activa en tiempo de compilacion ("PINGGY_ENABLED").
    add_bool(root.get(), "enabled", config::pinggy_enabled);
    add_string(root.get(), "state", network::tunnel_state_name(snapshot.state));
    add_string(root.get(), "url", snapshot.url);
    add_number(root.get(), "attempts", static_cast<double>(snapshot.attempts));
    add_string(root.get(), "last_error", snapshot.last_error);
    // Canales reenviados: con max_active se ve cuantos conexiones simultaneas
    // usa el trafico real y si rejected crece (huecos insuficientes).
    add_number(root.get(), "channels_accepted",
               static_cast<double>(snapshot.channels_accepted));
    add_number(root.get(), "channels_rejected",
               static_cast<double>(snapshot.channels_rejected));
    add_number(root.get(), "channels_active",
               static_cast<double>(snapshot.channels_active));
    add_number(root.get(), "channels_max_active",
               static_cast<double>(snapshot.channels_maximum_active));
    // Desglose de los canales activos: remote_closed = el servidor cerro y
    // falta el socket local; local_closed = al reves; both_closed = EOF en los
    // dos sentidos; open = ninguno cerro.
    add_number(root.get(), "channels_remote_closed",
               static_cast<double>(snapshot.channels_remote_closed));
    add_number(root.get(), "channels_local_closed",
               static_cast<double>(snapshot.channels_local_closed));
    add_number(root.get(), "channels_both_closed",
               static_cast<double>(snapshot.channels_both_closed));
    add_number(root.get(), "channels_open", static_cast<double>(snapshot.channels_open));
    return send_json(request, "200 OK", root.get());
}

}  // namespace esp_admin
