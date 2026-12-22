#include "storage/filesystem_service.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <tuple>
#include <utility>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "embedded_assets.h"
#include "esp_littlefs.h"
#include "esp_log.h"

namespace esp_admin {
namespace {

constexpr char tag[] = "storage";
constexpr std::size_t max_component_length = 64;
constexpr std::size_t max_path_length = 192;

std::atomic<std::uint32_t> upload_sequence{0};

bool is_ascii_alphanumeric(char character) noexcept {
    return (character >= 'a' && character <= 'z') ||
           (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9');
}

// A single path component: no traversal, no hidden files and a restricted charset.
bool is_valid_component(std::string_view component) noexcept {
    if (component.empty() || component.size() > max_component_length) {
        return false;
    }
    if (component.front() == '.' || component.back() == '.') {
        return false;
    }

    bool has_letter_or_digit = false;
    for (const char character : component) {
        if (is_ascii_alphanumeric(character)) {
            has_letter_or_digit = true;
            continue;
        }
        if (character != '.' && character != '_' && character != '-' && character != ' ') {
            return false;
        }
    }
    return has_letter_or_digit;
}

esp_err_t ensure_parent_directories_at(const std::string& root,
                                       const std::string& relative_path) {
    // Crea las carpetas que faltan para poder escribir un fichero. Sin esto,
    // publicar el primer asset de un modulo nuevo falla al renombrar el
    // fichero temporal: la carpeta del modulo todavia no existe.
    const std::size_t slash = relative_path.rfind('/');
    if (slash == std::string::npos) {
        return ESP_OK;
    }

    std::string current = root;
    std::size_t start = 0;
    while (start <= slash) {
        const std::size_t next = relative_path.find('/', start);
        const std::size_t end =
            (next == std::string::npos || next > slash) ? slash : next;
        current += "/" + relative_path.substr(start, end - start);

        if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) {
            ESP_LOGE(tag, "Unable to create directory %s: errno=%d", current.c_str(), errno);
            return ESP_FAIL;
        }
        start = end + 1;
    }
    return ESP_OK;
}

esp_err_t write_embedded_file(const std::string& relative_path, const char* data,
                               std::size_t size) {
    const std::string final_path = std::string("/littlefs/www/") + relative_path;
    const std::string temporary_path =
        "/littlefs/www/.seed-" + std::to_string(static_cast<unsigned long>(getpid())) + "-" +
        std::to_string(upload_sequence.fetch_add(1));

    FILE* file = std::fopen(temporary_path.c_str(), "wb");
    if (file == nullptr) {
        ESP_LOGE(tag, "Unable to create seed file %s: errno=%d", temporary_path.c_str(), errno);
        return ESP_FAIL;
    }

    bool success = size == 0 || std::fwrite(data, 1, size, file) == size;
    if (success) {
        success = std::fflush(file) == 0 && fsync(fileno(file)) == 0;
    }
    const int close_result = std::fclose(file);
    success = success && close_result == 0;

    if (!success) {
        std::remove(temporary_path.c_str());
        ESP_LOGE(tag, "Unable to write seed file %s", relative_path.c_str());
        return ESP_FAIL;
    }

    // La carpeta del destino tiene que existir: si es un modulo nuevo, aun no
    // se ha creado.
    const esp_err_t directory_result =
        ensure_parent_directories_at("/littlefs/www", relative_path);
    if (directory_result != ESP_OK) {
        std::remove(temporary_path.c_str());
        return directory_result;
    }

    if (std::rename(temporary_path.c_str(), final_path.c_str()) != 0) {
        const int rename_errno = errno;
        std::remove(temporary_path.c_str());
        ESP_LOGE(tag, "Unable to commit seed file %s: errno=%d", relative_path.c_str(),
                 rename_errno);
        return ESP_FAIL;
    }

    return ESP_OK;
}

bool directory_exists_at(const std::string& full_path) {
    struct stat file_stat{};
    return stat(full_path.c_str(), &file_stat) == 0 && S_ISDIR(file_stat.st_mode);
}

esp_err_t remove_tree(const std::string& full_path) {
    DIR* directory = opendir(full_path.c_str());
    if (directory == nullptr) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }

    esp_err_t result = ESP_OK;
    while (const dirent* entry = readdir(directory)) {
        const std::string name(entry->d_name);
        if (name == "." || name == "..") {
            continue;
        }

        const std::string child_path = full_path + "/" + name;
        struct stat file_stat{};
        if (stat(child_path.c_str(), &file_stat) != 0) {
            continue;
        }

        if (S_ISDIR(file_stat.st_mode)) {
            result = remove_tree(child_path);
        } else if (unlink(child_path.c_str()) != 0 && errno != ENOENT) {
            result = ESP_FAIL;
        }

        if (result != ESP_OK) {
            break;
        }
    }
    closedir(directory);

    if (result != ESP_OK) {
        return result;
    }
    if (rmdir(full_path.c_str()) != 0) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    return ESP_OK;
}

// Copia un fichero de LittleFS a otra ruta. Se usa al mudar los datos
// privados de las secciones del panel fuera de la raiz web.
esp_err_t copy_file_at(const std::string& source, const std::string& target) {
    FILE* input = std::fopen(source.c_str(), "rb");
    if (input == nullptr) {
        return ESP_FAIL;
    }
    FILE* output = std::fopen(target.c_str(), "wb");
    if (output == nullptr) {
        std::fclose(input);
        return ESP_FAIL;
    }

    char buffer[512];
    bool success = true;
    std::size_t read = 0;
    while ((read = std::fread(buffer, 1, sizeof(buffer), input)) > 0) {
        if (std::fwrite(buffer, 1, read, output) != read) {
            success = false;
            break;
        }
    }
    if (success) {
        success = std::fflush(output) == 0;
    }
    std::fclose(input);
    if (std::fclose(output) != 0) {
        success = false;
    }
    return success ? ESP_OK : ESP_FAIL;
}

// Copia un arbol de directorios (la copia de seguridad de un dato que no se
// puede renombrar).
esp_err_t copy_tree_at(const std::string& source, const std::string& target) {
    DIR* directory = opendir(source.c_str());
    if (directory == nullptr) {
        return ESP_FAIL;
    }
    if (mkdir(target.c_str(), 0755) != 0 && errno != EEXIST) {
        closedir(directory);
        return ESP_FAIL;
    }

    esp_err_t result = ESP_OK;
    while (const dirent* entry = readdir(directory)) {
        const std::string name(entry->d_name);
        if (name == "." || name == "..") {
            continue;
        }
        struct stat file_stat{};
        if (stat((source + "/" + name).c_str(), &file_stat) != 0) {
            continue;
        }
        if (S_ISDIR(file_stat.st_mode)) {
            result = copy_tree_at(source + "/" + name, target + "/" + name);
        } else if (S_ISREG(file_stat.st_mode)) {
            result = copy_file_at(source + "/" + name, target + "/" + name);
        }
        if (result != ESP_OK) {
            break;
        }
    }
    closedir(directory);
    return result;
}

// Checks whether a directory tree contains one of the protected system files.
bool contains_protected_file(const std::string& full_path, const std::string& relative_path) {
    DIR* directory = opendir(full_path.c_str());
    if (directory == nullptr) {
        return false;
    }

    bool found = false;
    while (const dirent* entry = readdir(directory)) {
        const std::string name(entry->d_name);
        if (name == "." || name == "..") {
            continue;
        }

        const std::string child_path = full_path + "/" + name;
        const std::string child_relative =
            relative_path.empty() ? name : relative_path + "/" + name;

        struct stat file_stat{};
        if (stat(child_path.c_str(), &file_stat) != 0) {
            continue;
        }

        if (S_ISDIR(file_stat.st_mode)) {
            if (contains_protected_file(child_path, child_relative)) {
                found = true;
                break;
            }
        } else if (FileSystemService::is_protected_file(child_relative)) {
            found = true;
            break;
        }
    }

    closedir(directory);
    return found;
}

std::string read_seed_marker() {
    FILE* marker = std::fopen("/littlefs/www/.defaults-installed", "rb");
    if (marker == nullptr) {
        return {};
    }
    char buffer[16] = {0};
    const std::size_t read = std::fread(buffer, 1, sizeof(buffer) - 1, marker);
    std::fclose(marker);
    return std::string(buffer, read);
}

esp_err_t write_seed_marker(const char* version) {
    FILE* marker = std::fopen("/littlefs/www/.defaults-installed", "wb");
    if (marker == nullptr) {
        return ESP_FAIL;
    }
    const bool written = std::fputs(version, marker) >= 0;
    const bool flushed = std::fflush(marker) == 0;
    const int closed = std::fclose(marker);
    return (written && flushed && closed == 0) ? ESP_OK : ESP_FAIL;
}

}  // namespace

TemporaryUpload::~TemporaryUpload() {
    if (file_ != nullptr) {
        std::fclose(file_);
        file_ = nullptr;
    }
    if (!committed_ && !temporary_path_.empty()) {
        std::remove(temporary_path_.c_str());
    }
}

TemporaryUpload::TemporaryUpload(TemporaryUpload&& other) noexcept
    : file_(std::exchange(other.file_, nullptr)),
      temporary_path_(std::move(other.temporary_path_)),
      final_path_(std::move(other.final_path_)),
      committed_(std::exchange(other.committed_, false)) {}

TemporaryUpload& TemporaryUpload::operator=(TemporaryUpload&& other) noexcept {
    if (this != &other) {
        if (file_ != nullptr) {
            std::fclose(file_);
        }
        if (!committed_ && !temporary_path_.empty()) {
            std::remove(temporary_path_.c_str());
        }

        file_ = std::exchange(other.file_, nullptr);
        temporary_path_ = std::move(other.temporary_path_);
        final_path_ = std::move(other.final_path_);
        committed_ = std::exchange(other.committed_, false);
    }
    return *this;
}

esp_err_t TemporaryUpload::write(const char* data, std::size_t size) {
    if (file_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (size == 0) {
        return ESP_OK;
    }
    if (std::fwrite(data, 1, size, file_) != size) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t TemporaryUpload::commit() {
    if (file_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (std::fflush(file_) != 0 || fsync(fileno(file_)) != 0) {
        return ESP_FAIL;
    }
    if (std::fclose(file_) != 0) {
        file_ = nullptr;
        return ESP_FAIL;
    }
    file_ = nullptr;

    if (std::rename(temporary_path_.c_str(), final_path_.c_str()) != 0) {
        const int rename_errno = errno;
        std::remove(temporary_path_.c_str());
        ESP_LOGE(tag, "Unable to publish uploaded file: errno=%d", rename_errno);
        return ESP_FAIL;
    }

    committed_ = true;
    return ESP_OK;
}

bool TemporaryUpload::is_open() const noexcept {
    return file_ != nullptr;
}

const std::string& TemporaryUpload::temporary_path() const noexcept {
    return temporary_path_;
}

std::unique_lock<std::recursive_mutex> FileSystemService::lock() const {
    return std::unique_lock<std::recursive_mutex>(mutex_);
}

esp_err_t FileSystemService::mount() {
    const std::lock_guard<std::recursive_mutex> guard(mutex_);

    esp_vfs_littlefs_conf_t configuration = {
        .base_path = mount_point_,
        .partition_label = partition_label_,
        .partition = nullptr,
        .blockdev = nullptr,
        .format_if_mount_failed = true,
        .read_only = false,
        .dont_mount = false,
        .grow_on_mount = false,
    };

    const esp_err_t result = esp_vfs_littlefs_register(&configuration);
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to mount LittleFS: %s", esp_err_to_name(result));
        return result;
    }

    if (mkdir(web_root_, 0755) != 0 && errno != EEXIST) {
        ESP_LOGE(tag, "Unable to create web root: errno=%d", errno);
        return ESP_FAIL;
    }
    // El area privada vive fuera de la raiz web: los datos de las secciones
    // del panel (cameras, bluetooth) no aparecen en el gestor de archivos.
    if (mkdir(private_root_, 0755) != 0 && errno != EEXIST) {
        ESP_LOGE(tag, "Unable to create the private root: errno=%d", errno);
        return ESP_FAIL;
    }

    StorageUsage usage{};
    const esp_err_t usage_result = get_usage(usage);
    if (usage_result == ESP_OK) {
        ESP_LOGI(tag, "LittleFS mounted: total=%u used=%u free=%u bytes",
                 static_cast<unsigned>(usage.total_bytes),
                 static_cast<unsigned>(usage.used_bytes),
                 static_cast<unsigned>(usage.free_bytes));
    }
    return ESP_OK;
}

esp_err_t FileSystemService::migrate_native_data(const std::string& id) {
    // Los datos privados de una seccion del panel pasaron de
    // "www/native/<id>/data" a "private/<id>/data" (fuera de la raiz web).
    const std::string source = std::string(web_root_) + "/native/" + id + "/data";
    const std::string target_root = std::string(private_root_) + "/" + id;
    const std::string target = target_root + "/data";

    if (!directory_exists_at(source)) {
        return ESP_OK;
    }
    if (mkdir(target_root.c_str(), 0755) != 0 && errno != EEXIST) {
        ESP_LOGW(tag, "Unable to create %s: errno=%d", target_root.c_str(), errno);
        return ESP_FAIL;
    }
    if (directory_exists_at(target)) {
        // Ya habia datos en el area privada: no se pisan.
        ESP_LOGW(tag, "The private data of %s already exists: the legacy copy is kept",
                 id.c_str());
        return ESP_FAIL;
    }
    if (std::rename(source.c_str(), target.c_str()) == 0) {
        ESP_LOGI(tag, "Moved the private data of %s out of the web root", id.c_str());
        return ESP_OK;
    }
    // Si no se puede renombrar (la copia de seguridad), se copian los ficheros.
    if (copy_tree_at(source, target) == ESP_OK) {
        remove_tree(source);
        ESP_LOGI(tag, "Copied the private data of %s out of the web root", id.c_str());
        return ESP_OK;
    }
    ESP_LOGW(tag, "Unable to move the private data of %s", id.c_str());
    return ESP_FAIL;
}

esp_err_t FileSystemService::cleanup_native_assets() {
    // Las secciones del firmware (cameras, bluetooth) ya no son paquetes: su
    // interfaz esta en index.html, app.css y app.js. Los ficheros que una
    // version anterior publicaba en "native/<id>/" se borran y sus datos
    // privados ("native/<id>/data/") se mudan al area privada del firmware
    // ("private/<id>/data/").
    const std::lock_guard<std::recursive_mutex> guard(mutex_);
    std::vector<FileInfo> sections;
    if (list_directory("native", sections) != ESP_OK) {
        return ESP_OK;
    }

    bool legacy_data_kept = false;
    for (const FileInfo& section : sections) {
        if (!section.directory) {
            continue;
        }
        std::vector<FileInfo> entries;
        if (list_directory(section.path, entries) != ESP_OK) {
            continue;
        }
        for (const FileInfo& entry : entries) {
            if (entry.directory) {
                continue;
            }
            if (entry.name == "data") {
                if (migrate_native_data(section.name) != ESP_OK) {
                    // No se pudo mudar: la copia antigua se conserva.
                    legacy_data_kept = true;
                }
                continue;
            }
            const esp_err_t result = delete_entry(entry.path, true);
            if (result != ESP_OK) {
                ESP_LOGW(tag, "Unable to remove the legacy native asset %s: %s",
                         entry.path.c_str(), esp_err_to_name(result));
                continue;
            }
            ESP_LOGI(tag, "Removed the legacy native asset %s", entry.path.c_str());
        }
    }

    if (legacy_data_kept) {
        ESP_LOGW(tag, "The legacy native data was kept: it could not be moved");
        return ESP_OK;
    }

    // La carpeta "native/" ya no hace falta: sus datos privados se han mudado
    // al area privada y el resto eran ficheros publicados por una version
    // anterior.
    remove_tree(std::string(web_root_) + "/native");
    return ESP_OK;
}

esp_err_t FileSystemService::seed_default_files() {
    const std::lock_guard<std::recursive_mutex> guard(mutex_);
    constexpr char current_version[] = "2\n";
    const std::string marker = read_seed_marker();

    // Las secciones del firmware (cameras, bluetooth) ya no son paquetes: su
    // interfaz esta en el panel. Se borran los ficheros que una version
    // anterior publico en "native/<id>/"; sus datos privados no se tocan.
    const esp_err_t cleanup_result = cleanup_native_assets();
    if (cleanup_result != ESP_OK) {
        return cleanup_result;
    }

    if (marker.empty()) {
        // First boot: publish the system assets in their final location.
        mkdir("/littlefs/www/css", 0755);
        mkdir("/littlefs/www/js", 0755);

        const std::tuple<const char*, const char*, std::size_t> default_assets[] = {
            {"index.html", assets::index_html, assets::index_html_size},
            {"css/app.css", assets::app_css, assets::app_css_size},
            {"js/app.js", assets::app_js, assets::app_js_size},
        };

        for (const auto& [name, data, size] : default_assets) {
            if (file_exists(name)) {
                continue;
            }
            const esp_err_t result = write_embedded_file(name, data, size);
            if (result != ESP_OK) {
                return result;
            }
        }

        const esp_err_t marker_result = write_seed_marker(current_version);
        if (marker_result != ESP_OK) {
            return marker_result;
        }
        ESP_LOGI(tag, "Default web assets installed");
        return ESP_OK;
    }

    if (marker == current_version) {
        return ESP_OK;
    }

    // Legacy layout: the stylesheet and the script lived in the web root.
    ESP_LOGI(tag, "Migrating the legacy web asset layout to version 2");
    mkdir("/littlefs/www/css", 0755);
    mkdir("/littlefs/www/js", 0755);

    struct MigrationEntry {
        const char* legacy;
        const char* current;
        const char* data;
        std::size_t size;
    };
    const MigrationEntry migrations[] = {
        {"app.css", "css/app.css", assets::app_css, assets::app_css_size},
        {"app.js", "js/app.js", assets::app_js, assets::app_js_size},
    };

    for (const MigrationEntry& migration : migrations) {
        const std::string legacy_path = std::string(web_root_) + "/" + migration.legacy;
        const std::string current_path = std::string(web_root_) + "/" + migration.current;

        if (file_exists(migration.current)) {
            continue;
        }
        if (file_exists(migration.legacy)) {
            if (std::rename(legacy_path.c_str(), current_path.c_str()) == 0) {
                ESP_LOGI(tag, "Moved %s to %s", migration.legacy, migration.current);
                continue;
            }
            ESP_LOGE(tag, "Unable to move %s to %s: errno=%d", migration.legacy,
                     migration.current, errno);
        }

        const esp_err_t result =
            write_embedded_file(migration.current, migration.data, migration.size);
        if (result != ESP_OK) {
            return result;
        }
    }

    const esp_err_t marker_result = write_seed_marker(current_version);
    if (marker_result != ESP_OK) {
        return marker_result;
    }
    ESP_LOGI(tag, "Legacy web assets migrated");
    return ESP_OK;
}

esp_err_t FileSystemService::list_directory(const std::string& path,
                                             std::vector<FileInfo>& entries) const {
    const std::lock_guard<std::recursive_mutex> guard(mutex_);
    entries.clear();
    if (!is_valid_path(path)) {
        return ESP_ERR_INVALID_ARG;
    }

    const std::string directory_path = path.empty() ? std::string(web_root_) : path_for(path);
    DIR* directory = opendir(directory_path.c_str());
    if (directory == nullptr) {
        if (errno == ENOENT) {
            return ESP_ERR_NOT_FOUND;
        }
        if (errno == ENOTDIR) {
            return ESP_ERR_INVALID_ARG;
        }
        return ESP_FAIL;
    }

    while (const dirent* entry = readdir(directory)) {
        const std::string name(entry->d_name);
        if (name.empty() || name == "." || name == ".." || name.front() == '.') {
            continue;
        }

        const std::string child_path = join_path(path, name);
        struct stat file_stat{};
        if (stat((directory_path + "/" + name).c_str(), &file_stat) != 0) {
            continue;
        }

        const bool is_directory = S_ISDIR(file_stat.st_mode);
        if (!is_directory && !S_ISREG(file_stat.st_mode)) {
            continue;
        }

        // LittleFS does not store a modification time for directories.
        const std::int64_t modified_at = static_cast<std::int64_t>(file_stat.st_mtime);

        FileInfo info{
            .name = name,
            .path = child_path,
            .size = is_directory ? 0 : static_cast<std::size_t>(file_stat.st_size),
            .modified_at = modified_at < 0 ? 0 : modified_at,
            .directory = is_directory,
            .protected_file = is_protected_file(child_path) ||
                              (is_directory && is_protected_directory(child_path)),
        };
        entries.push_back(std::move(info));
    }

    closedir(directory);
    return ESP_OK;
}

esp_err_t FileSystemService::delete_entry(const std::string& path, bool force) {
    const std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (!is_valid_path(path) || path.empty()) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!force) {
        if (is_protected_file(path)) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (is_protected_directory(path)) {
            return ESP_ERR_NOT_SUPPORTED;
        }
    }

    const std::string full_path = path_for(path);
    struct stat file_stat{};
    if (stat(full_path.c_str(), &file_stat) != 0) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }

    if (S_ISDIR(file_stat.st_mode)) {
        if (contains_protected_file(full_path, path)) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        return remove_tree(full_path);
    }

    if (!S_ISREG(file_stat.st_mode)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (unlink(full_path.c_str()) != 0) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t FileSystemService::ensure_directory_tree(const std::string& path) {
    std::string current_path = web_root_;
    std::string relative = path;
    if (is_private_path(path)) {
        // El area privada tiene su propia raiz, fuera de la raiz web.
        current_path = private_root_;
        const std::size_t prefix_length = std::strlen(private_prefix_);
        relative = path.size() > prefix_length ? path.substr(prefix_length) : std::string();
    }

    std::size_t start = 0;
    while (start <= relative.size()) {
        const std::size_t slash = relative.find('/', start);
        const std::size_t end = slash == std::string::npos ? relative.size() : slash;
        const std::string component = relative.substr(start, end - start);
        if (!component.empty()) {
            current_path += "/" + component;

            if (mkdir(current_path.c_str(), 0755) != 0 && errno != EEXIST) {
                ESP_LOGE(tag, "Unable to create directory %s: errno=%d", current_path.c_str(),
                         errno);
                return ESP_FAIL;
            }
            if (!directory_exists_at(current_path)) {
                ESP_LOGE(tag, "%s exists but it is not a directory", current_path.c_str());
                return ESP_FAIL;
            }
        }

        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    return ESP_OK;
}

esp_err_t FileSystemService::create_directory(const std::string& path) {
    const std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (!is_valid_path(path) || path.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    const std::string full_path = path_for(path);
    struct stat file_stat{};
    if (stat(full_path.c_str(), &file_stat) == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    const esp_err_t result = ensure_directory_tree(path);
    if (result != ESP_OK) {
        return result;
    }
    if (!directory_exists_at(full_path)) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t FileSystemService::get_usage(StorageUsage& usage) const {
    const std::lock_guard<std::recursive_mutex> guard(mutex_);
    std::size_t total = 0;
    std::size_t used = 0;
    const esp_err_t result = esp_littlefs_info(partition_label_, &total, &used);
    if (result != ESP_OK) {
        return result;
    }
    usage.total_bytes = total;
    usage.used_bytes = used;
    usage.free_bytes = total > used ? total - used : 0;
    return ESP_OK;
}

esp_err_t FileSystemService::open_file(const std::string& path, FILE*& file,
                                       std::size_t& size) const {
    const std::lock_guard<std::recursive_mutex> guard(mutex_);
    file = nullptr;
    size = 0;
    if (!is_valid_path(path) || path.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    const std::string full_path = path_for(path);
    struct stat file_stat{};
    if (stat(full_path.c_str(), &file_stat) != 0) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    if (!S_ISREG(file_stat.st_mode)) {
        return ESP_ERR_INVALID_ARG;
    }

    file = std::fopen(full_path.c_str(), "rb");
    if (file == nullptr) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }

    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        file = nullptr;
        return ESP_FAIL;
    }
    const long file_size = std::ftell(file);
    if (file_size < 0 || std::fseek(file, 0, SEEK_SET) != 0) {
        std::fclose(file);
        file = nullptr;
        return ESP_FAIL;
    }

    size = static_cast<std::size_t>(file_size);
    return ESP_OK;
}

esp_err_t FileSystemService::ensure_parent_directories(const std::string& path) {
    const std::string parent = parent_of(path);
    if (parent.empty()) {
        return ESP_OK;
    }
    return ensure_directory_tree(parent);
}

esp_err_t FileSystemService::begin_upload(const std::string& path, TemporaryUpload& upload) {
    const std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (!is_valid_path(path) || path.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    const esp_err_t parent_result = ensure_parent_directories(path);
    if (parent_result != ESP_OK) {
        ESP_LOGE(tag, "Unable to create the parent directories of %s", path.c_str());
        return parent_result;
    }

    upload.final_path_ = path_for(path);
    upload.temporary_path_ =
        "/littlefs/www/.upload-" + std::to_string(static_cast<unsigned long>(getpid())) + "-" +
        std::to_string(upload_sequence.fetch_add(1));
    upload.committed_ = false;

    upload.file_ = std::fopen(upload.temporary_path_.c_str(), "wb");
    if (upload.file_ == nullptr) {
        ESP_LOGE(tag, "Unable to create upload temporary file: errno=%d", errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}

bool FileSystemService::file_exists(const std::string& path) const {
    const std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (!is_valid_path(path) || path.empty()) {
        return false;
    }
    struct stat file_stat{};
    return stat(path_for(path).c_str(), &file_stat) == 0 && S_ISREG(file_stat.st_mode);
}

bool FileSystemService::directory_exists(const std::string& path) const {
    const std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (!is_valid_path(path)) {
        return false;
    }
    const std::string full_path = path.empty() ? std::string(web_root_) : path_for(path);
    return directory_exists_at(full_path);
}

bool FileSystemService::is_valid_path(const std::string& path) noexcept {
    if (path.size() > max_path_length) {
        return false;
    }
    if (path.empty()) {
        return true;
    }
    if (path.front() == '/' || path.back() == '/') {
        return false;
    }

    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end = slash == std::string::npos ? path.size() : slash;
        if (!is_valid_component(std::string_view(path.data() + start, end - start))) {
            return false;
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    return true;
}

bool FileSystemService::is_valid_filename(const std::string& name) noexcept {
    // Any file name is accepted as long as the component itself is safe:
    // there is no whitelist of extensions, the panel publishes any file.
    return is_valid_component(name);
}

bool FileSystemService::is_protected_file(const std::string& path) noexcept {
    constexpr std::string_view protected_paths[] = {
        "index.html",
        "css/app.css",
        "js/app.js",
        "js/sweetalert2.all.min.js",
    };
    // Las versiones comprimidas que publica el panel se sirven como si fueran
    // el fichero original: tambien son del sistema.
    std::string_view name(path);
    constexpr std::string_view gzip_suffix = ".gz";
    if (name.size() > gzip_suffix.size() && name.ends_with(gzip_suffix)) {
        name.remove_suffix(gzip_suffix.size());
    }
    for (const std::string_view candidate : protected_paths) {
        if (name == candidate) {
            return true;
        }
    }
    return false;
}

bool FileSystemService::is_protected_directory(const std::string& path) noexcept {
    // The folders that host the assets of the panel belong to the system.
    constexpr std::string_view protected_paths[] = {
        "css",
        "js",
    };
    for (const std::string_view candidate : protected_paths) {
        if (path == candidate) {
            return true;
        }
    }
    // The installed modules are managed from the panel: they are removed with
    // the catalog, not by hand from the file manager.
    if (path == "modules") {
        return true;
    }
    if (path.starts_with("modules/")) {
        return true;
    }
    // The private area of the firmware (the data of the panel sections) lives
    // outside the web root: the file manager does not show it.
    if (is_private_path(path)) {
        return true;
    }
    // The native sections (cameras, bluetooth) are part of the panel: their
    // private data is managed from the section itself.
    if (path == "native") {
        return true;
    }
    return path.starts_with("native/");
}

bool FileSystemService::is_private_path(const std::string& path) noexcept {
    // El area privada del firmware: "private" o "private/...". Vive fuera de
    // la raiz web ("/littlefs/private"), asi que el gestor de archivos no la
    // muestra y solo se usa desde el runtime de las secciones del panel.
    return path == "private" || path.starts_with(private_prefix_);
}

std::string FileSystemService::base_name(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string FileSystemService::parent_of(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string FileSystemService::join_path(const std::string& parent, const std::string& name) {
    if (parent.empty()) {
        return name;
    }
    return parent + "/" + name;
}

std::string FileSystemService::path_for(const std::string& path) const {
    if (is_private_path(path)) {
        // El area privada esta fuera de la raiz web: "/littlefs/private/...".
        const std::size_t prefix_length = std::strlen(private_prefix_);
        if (path.size() <= prefix_length) {
            return private_root_;
        }
        return std::string(private_root_) + "/" + path.substr(prefix_length);
    }
    return std::string(web_root_) + "/" + path;
}

}  // namespace esp_admin
