#pragma once

#include <cstddef>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "esp_err.h"

namespace esp_admin {

class FileSystemService;

namespace modules {

// Almacen de los documentos de las secciones del panel.
//
// Las secciones del firmware (cameras, bluetooth) guardan sus documentos
// (JSON) en NVS, igual que las tareas programadas: un espacio de nombres por
// seccion ("sec_cameras", "sec_bluetooth") y un blob JSON con la clave
// "state". Los ficheros binarios (las instantaneas de las camaras, el buzon
// de Bluetooth) siguen en LittleFS, en el area privada del firmware
// ("private/<id>/data").
class SectionStore {
public:
    struct Document {
        std::string name;
        std::size_t size{};
    };

    // Lee el estado de una seccion desde NVS. Si la seccion no existe todavia,
    // se queda vacia. El estado tambien se carga solo la primera vez que se
    // usa, asi que este metodo es solo una comprobacion temprana.
    esp_err_t load(const std::string& section);

    // Documentos guardados de una seccion.
    std::vector<Document> documents(const std::string& section) const;

    // Contenido de un documento. Si no existe, devuelve nullopt.
    std::optional<std::string> read(const std::string& section, const std::string& name) const;

    // Guarda un documento (reemplaza el anterior).
    esp_err_t write(const std::string& section, const std::string& name,
                    const std::string& content);

    // Borra un documento. Devuelve ESP_ERR_NOT_FOUND si no existia.
    esp_err_t erase(const std::string& section, const std::string& name);

    // Bytes que ocupa el estado de una seccion (la suma de sus documentos).
    std::size_t used_bytes(const std::string& section) const;

    // Migra a NVS los documentos JSON que quedaron en LittleFS
    // ("private/<id>/data") y borra las copias antiguas. Si el documento ya
    // esta en NVS, la copia de LittleFS se conserva (no se pisa el estado mas
    // reciente).
    esp_err_t migrate(const std::string& section, FileSystemService& storage);

    // Un documento es un fichero JSON de nombre plano: vive en NVS. El resto
    // (binarios, carpetas) sigue en el almacenamiento.
    static bool is_document_name(const std::string& name) noexcept;

private:
    struct Section {
        bool loaded{false};
        std::map<std::string, std::string> documents{};
    };

    static std::string namespace_for(const std::string& section);
    static bool is_valid_document_name(const std::string& name) noexcept;

    // Carga el estado de la seccion si todavia no esta en memoria.
    void ensure_loaded_locked(const std::string& section) const;
    // Escribe el estado completo de la seccion en NVS.
    esp_err_t save_locked(const std::string& section) const;

    mutable std::mutex mutex_;
    mutable std::map<std::string, Section> sections_{};
};

}  // namespace modules
}  // namespace esp_admin
