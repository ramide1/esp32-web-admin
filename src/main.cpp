#include <cstdio>

#include "app_config.h"
#include "bluetooth/bluetooth_service.h"
#include "camera/camera_service.h"
#include "database/database_service.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "http/http_server.h"
#include "modules/module_catalog.h"
#include "modules/module_runtime.h"
#include "modules/module_service.h"
#include "modules/section_store.h"
#include "network/tunnel_service.h"
#include "network/wifi_service.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "scheduler/scheduler_service.h"
#include "scripting/quickjs_service.h"
#include "settings/settings_service.h"
#include "storage/filesystem_service.h"
#include "system/system_metrics.h"
#include "terminal/terminal_service.h"

namespace {

constexpr char tag[] = "main";

esp_err_t initialize_nvs() {
    esp_err_t result = nvs_flash_init();
    if (result == ESP_ERR_NVS_NO_FREE_PAGES || result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(tag, "NVS needs to be erased before it can be initialized");
        const esp_err_t erase_result = nvs_flash_erase();
        if (erase_result != ESP_OK) {
            ESP_LOGE(tag, "Unable to erase NVS: %s", esp_err_to_name(erase_result));
            return erase_result;
        }
        result = nvs_flash_init();
    }

    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to initialize NVS: %s", esp_err_to_name(result));
        return result;
    }

    // La particion de NVS es de 20 KiB y la comparten el Wi-Fi, el registro de
    // modulos, el programador de tareas y los documentos de las secciones del
    // panel: conviene saber cuanto queda libre.
    nvs_stats_t statistics{};
    if (nvs_get_stats(nullptr, &statistics) == ESP_OK) {
        ESP_LOGI(tag, "NVS: %u/%u entries used, %u namespaces",
                 static_cast<unsigned>(statistics.used_entries),
                 static_cast<unsigned>(statistics.total_entries),
                 static_cast<unsigned>(statistics.namespace_count));
    }
    return result;
}

}  // namespace

extern "C" void app_main() {
    ESP_LOGI(tag, "ESP32 web administration example starting");

    static esp_admin::WifiService wifi_service;
    static esp_admin::FileSystemService storage_service;
    static esp_admin::SystemMetrics metrics_service;
    static esp_admin::modules::ModuleService module_service;
    static esp_admin::settings::SettingsService settings_service;
    static esp_admin::scheduler::SchedulerService scheduler_service(module_service);
    static esp_admin::modules::ModuleCatalog module_catalog(storage_service);
    static esp_admin::modules::SectionStore section_store;
    static esp_admin::scripting::QuickJsService scripting_service;
    static esp_admin::bluetooth::BluetoothService bluetooth_service(storage_service);
    static esp_admin::camera::CameraService camera_service(storage_service);
    static esp_admin::modules::ModuleRuntime module_runtime(module_catalog, module_service,
                                                            storage_service, metrics_service,
                                                            scheduler_service, bluetooth_service,
                                                            camera_service, section_store,
                                                            scripting_service);
    static esp_admin::terminal::TerminalService terminal_service(
        metrics_service, storage_service, module_service, scheduler_service,
        settings_service);
    static esp_admin::database::DatabaseService database_service;
    static esp_admin::network::TunnelService tunnel_service(wifi_service);
    static esp_admin::HttpServer http_server(wifi_service, storage_service, metrics_service,
                                             scheduler_service, module_service, settings_service,
                                             terminal_service, database_service, tunnel_service,
                                             module_catalog, module_runtime, camera_service);

    esp_err_t result = initialize_nvs();
    if (result != ESP_OK) {
        return;
    }

    result = esp_netif_init();
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to initialize the network interface: %s", esp_err_to_name(result));
        return;
    }

    result = esp_event_loop_create_default();
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to create the default event loop: %s", esp_err_to_name(result));
        return;
    }

    result = storage_service.mount();
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to mount LittleFS; the web service will not start");
        return;
    }

    // Los recursos del panel y las secciones nativas se publican antes de
    // leer el catalogo: el catalogo necesita los manifiestos de las secciones
    // que vienen con el firmware.
    result = storage_service.seed_default_files();
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to install the default web assets");
    }

    result = module_service.load();
    if (result != ESP_OK) {
        ESP_LOGW(tag, "The module state could not be loaded: %s", esp_err_to_name(result));
    }

    // Los documentos de las secciones del panel (cameras, bluetooth) viven en
    // NVS, igual que las tareas programadas. Los que quedaron en LittleFS se
    // mudan al arrancar.
    for (const std::string& section : esp_admin::modules::ModuleCatalog::builtin_ids()) {
        section_store.load(section);
        section_store.migrate(section, storage_service);
    }

    result = module_catalog.load();
    if (result != ESP_OK) {
        ESP_LOGW(tag, "The installed modules could not be loaded: %s", esp_err_to_name(result));
    }

    result = settings_service.load();
    if (result != ESP_OK) {
        ESP_LOGW(tag, "The device settings could not be loaded: %s", esp_err_to_name(result));
    }

    result = database_service.open();
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to open the records database: %s", esp_err_to_name(result));
    }

    result = wifi_service.start();
    if (result != ESP_OK) {
        ESP_LOGW(tag, "Wi-Fi was not started: %s", esp_err_to_name(result));
    }

    result = scheduler_service.start();
    if (result != ESP_OK) {
        ESP_LOGW(tag, "The scheduler could not be started: %s", esp_err_to_name(result));
    }

    result = http_server.start(esp_admin::config::http_port);
    if (result != ESP_OK) {
        ESP_LOGE(tag, "The HTTP server could not be started");
        return;
    }

    // El Bluetooth se enciende despues del servidor HTTP: el movil se
    // enlaza desde el panel y no hace falta que el servidor este listo para
    // anunciar el dispositivo.
    result = bluetooth_service.start();
    if (result != ESP_OK) {
        ESP_LOGW(tag, "The Bluetooth service was not started: %s", esp_err_to_name(result));
    }

    // El tunel se abre despues del servidor HTTP: el trafico entrante se
    // reenvia al servidor local, asi que no tiene sentido abrirlo antes.
    result = tunnel_service.start();
    if (result != ESP_OK) {
        ESP_LOGW(tag, "The reverse tunnel was not started: %s", esp_err_to_name(result));
    }

    const esp_admin::WifiSnapshot wifi = wifi_service.snapshot();
    if (wifi.state == esp_admin::WifiConnectionState::Connected) {
        ESP_LOGI(tag, "Open http://%s:%u in a browser", wifi.ip_address,
                 static_cast<unsigned>(esp_admin::config::http_port));
    } else {
        ESP_LOGW(tag, "The HTTP server is running on port %u; connect Wi-Fi to reach it",
                 static_cast<unsigned>(esp_admin::config::http_port));
    }
}
