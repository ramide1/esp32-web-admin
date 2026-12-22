#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "esp_err.h"

namespace esp_admin {

struct FileInfo {
    std::string name;
    std::string path;
    std::size_t size{};
    std::int64_t modified_at{};
    bool directory{false};
    bool protected_file{false};
};

struct StorageUsage {
    std::size_t total_bytes{};
    std::size_t used_bytes{};
    std::size_t free_bytes{};
};

class TemporaryUpload {
public:
    TemporaryUpload() = default;
    ~TemporaryUpload();

    TemporaryUpload(const TemporaryUpload&) = delete;
    TemporaryUpload& operator=(const TemporaryUpload&) = delete;
    TemporaryUpload(TemporaryUpload&& other) noexcept;
    TemporaryUpload& operator=(TemporaryUpload&& other) noexcept;

    esp_err_t write(const char* data, std::size_t size);
    esp_err_t commit();

    bool is_open() const noexcept;
    const std::string& temporary_path() const noexcept;

private:
    friend class FileSystemService;

    FILE* file_{nullptr};
    std::string temporary_path_;
    std::string final_path_;
    bool committed_{false};
};

class FileSystemService {
public:
    // LittleFS no admite que dos tareas lo usen a la vez: las operaciones se
    // serializan con un mutex. Los metodos del servicio lo toman por su
    // cuenta; un llamante que tiene que hacer varias operaciones seguidas
    // (leer un fichero abierto, o una transferencia completa) lo toma con
    // "lock()" para que no se intercalen.
    std::unique_lock<std::recursive_mutex> lock() const;

    esp_err_t mount();
    esp_err_t seed_default_files();

    // Borra los ficheros que una version anterior publico en "native/<id>/"
    // para las secciones del firmware y muda sus datos privados
    // ("native/<id>/data/") al area privada ("private/<id>/data/").
    esp_err_t cleanup_native_assets();

    // Lists the direct children of a directory. The empty path is the web root.
    esp_err_t list_directory(const std::string& path, std::vector<FileInfo>& entries) const;

    // Removes a file or a directory (recursively) from the web root.
    // The protected system files and the installed modules cannot be removed
    // unless "force" is set (the module catalog uses it to uninstall).
    esp_err_t delete_entry(const std::string& path, bool force = false);

    // Creates a directory and any missing parent directory.
    esp_err_t create_directory(const std::string& path);

    esp_err_t get_usage(StorageUsage& usage) const;
    esp_err_t open_file(const std::string& path, FILE*& file, std::size_t& size) const;
    esp_err_t begin_upload(const std::string& path, TemporaryUpload& upload);

    bool file_exists(const std::string& path) const;
    bool directory_exists(const std::string& path) const;

    static bool is_valid_path(const std::string& path) noexcept;
    static bool is_valid_filename(const std::string& name) noexcept;
    static bool is_protected_file(const std::string& path) noexcept;
    static bool is_protected_directory(const std::string& path) noexcept;

    // El area privada del firmware ("private/...") vive fuera de la raiz web:
    // guarda los datos de las secciones del panel (cameras, bluetooth) y no
    // aparece en el gestor de archivos.
    static bool is_private_path(const std::string& path) noexcept;

    static std::string base_name(const std::string& path);
    static std::string parent_of(const std::string& path);
    static std::string join_path(const std::string& parent, const std::string& name);

private:
    static constexpr const char* mount_point_ = "/littlefs";
    static constexpr const char* web_root_ = "/littlefs/www";
    static constexpr const char* private_root_ = "/littlefs/private";
    static constexpr const char* private_prefix_ = "private/";
    static constexpr const char* partition_label_ = "littlefs";
    static constexpr const char* seed_marker_ = "/littlefs/www/.defaults-installed";

    std::string path_for(const std::string& path) const;
    esp_err_t ensure_directory_tree(const std::string& path);
    esp_err_t ensure_parent_directories(const std::string& path);
    esp_err_t migrate_native_data(const std::string& id);

    mutable std::recursive_mutex mutex_;
};

}  // namespace esp_admin
