#pragma once

#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "esp_err.h"
#include "storage/filesystem_service.h"

namespace esp_admin::modules {

// Permisos que puede declarar un modulo instalado. El backend comprueba el
// manifiesto antes de ejecutar cada accion: un modulo sin permiso de "http"
// no puede hacer peticiones de red, aunque lo pida.
struct ModulePermissions {
    bool storage{false};
    bool http{false};
    bool metrics{false};
    bool schedule{false};
    bool log{false};
    // Acceso al servicio Bluetooth del dispositivo.
    bool bluetooth{false};
    // Descubrimiento de camaras ONVIF y sondeo de streams RTSP.
    bool camera{false};
};

// Un modulo instalado por el usuario. El manifiesto (module.json) es la
// fuente de verdad; aqui solo se conserva lo que el backend necesita para
// validar permisos y servir la interfaz.
struct InstalledModule {
    std::string id;
    std::string label;
    std::string version;
    std::string description;
    std::string type{"frontend"};
    std::string entry{"index.html"};
    std::string style;
    std::string script;
    ModulePermissions permissions{};
    std::vector<std::string> allowed_hosts{};
    std::size_t max_response_bytes{65536};
    std::size_t max_storage_bytes{65536};
    bool enabled{true};
    // true si el modulo forma parte del firmware: no se puede desinstalar.
    bool builtin{false};
    // Deprecated: se conserva por compatibilidad con los manifiestos ya
    // instalados, pero ya no se concede. El marco de un paquete se monta
    // siempre con un origen opaco ("sandbox=allow-scripts"): compartir el
    // origen del panel permitiria leer su token y su DOM. Las caracteristicas
    // del navegador que necesitan un origen real (Web Bluetooth) solo estan
    // disponibles en las secciones del panel, que no son marcos.
    bool same_origin{false};
};

// Catalogo de modulos instalados en caliente.
//
// Un paquete es un directorio en LittleFS ("modules/<id>/") con un manifiesto
// "module.json" y sus recursos. El manifiesto se valida al instalar y el
// estado (activado/desactivado) se guarda en NVS, igual que el registro de
// modulos integrados.
//
// Las secciones del firmware (cameras, bluetooth) no son paquetes: su
// interfaz esta en el propio panel (index.html, app.css, app.js) y solo
// usan el runtime de acciones. Sus datos privados viven en el area privada
// del firmware ("private/<id>/data"), fuera de la raiz web.
class ModuleCatalog {
public:
    explicit ModuleCatalog(FileSystemService& storage) : storage_(storage) {}

    ModuleCatalog(const ModuleCatalog&) = delete;
    ModuleCatalog& operator=(const ModuleCatalog&) = delete;

    // Lee el estado de NVS. Los modulos instalados no aparecen aqui.
    esp_err_t load();

    // Las secciones del firmware y los paquetes instalados por el usuario.
    std::vector<InstalledModule> modules() const;

    // Solo los paquetes instalados por el usuario. Las secciones del firmware
    // no aparecen: se gestionan como el resto de secciones del panel.
    std::vector<InstalledModule> installed_modules() const;

    std::optional<InstalledModule> module(const std::string& id) const;
    bool enabled(const std::string& id) const;

    // Valida el manifiesto de un paquete ya subido y lo registra.
    esp_err_t install(const std::string& id, std::string& error_message);

    // Borra el paquete de LittleFS y lo quita del registro.
    esp_err_t uninstall(const std::string& id);

    esp_err_t set_enabled(const std::string& id, bool enabled);

    // Identificadores validos: minusculas, digitos y guiones.
    static bool is_valid_id(const std::string& id) noexcept;

    // Directorio del paquete, relativo a la raiz web. Los paquetes del
    // usuario viven en "modules/<id>/".
    static std::string package_directory(const std::string& id);

    // Directorio privado de cada modulo: "private/<id>/data" para las
    // secciones del firmware (fuera de la raiz web) y "modules/<id>/data"
    // para los paquetes del usuario.
    static std::string data_directory(const std::string& id);

    // Ruta completa de un fichero del directorio privado de un modulo.
    // "relative" es una ruta relativa a ese directorio: no puede salir de el
    // (se rechazan las rutas absolutas, "..", los componentes ocultos y los
    // caracteres no permitidos). Es la unica forma de leer los datos
    // privados de un modulo, y la usan tanto el runtime de acciones como el
    // endpoint que sirve sus ficheros al navegador.
    static std::optional<std::string> resolve_data_path(const std::string& id,
                                                         const std::string& relative);

    // Datos privados de un modulo ("<raiz>/<id>/data...") y area privada del
    // firmware. No se sirven como recursos estaticos: solo son accesibles
    // con las acciones del runtime.
    static bool is_private_data_path(const std::string& path) noexcept;

    // Secciones del panel que vienen con el firmware (no se pueden instalar
    // ni desinstalar).
    static bool is_builtin(const std::string& id) noexcept;

    // Comprueba si una ruta apunta al directorio de un paquete con el
    // identificador de una seccion del panel ("modules/cameras/..."). Esos
    // directorios estan reservados: un paquete no puede suplantar una
    // seccion integrada.
    static bool is_reserved_package_path(const std::string& path) noexcept;

    // Descriptor de una seccion del firmware.
    static std::optional<InstalledModule> native_section(const std::string& id);

    // Identificadores de las secciones del panel que vienen con el firmware.
    static std::vector<std::string> builtin_ids();

private:
    struct Entry {
        std::string id;
        bool enabled{true};
    };

    esp_err_t load_locked();
    esp_err_t save_locked() const;

    // Lee y valida el manifiesto del paquete. Devuelve ESP_ERR_NOT_FOUND si
    // el paquete no esta subido y ESP_ERR_INVALID_ARG si el manifiesto es
    // invalido (con el motivo en "error_message").
    esp_err_t read_manifest(const std::string& id, InstalledModule& module,
                             std::string& error_message) const;

    FileSystemService& storage_;
    mutable std::mutex mutex_;
    std::vector<Entry> entries_{};
};

}  // namespace esp_admin::modules
