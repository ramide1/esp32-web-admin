#pragma once

#include <cstdint>
#include <string>

#include "esp_err.h"
#include "esp_http_server.h"
#include "camera/camera_service.h"
#include "database/database_service.h"
#include "modules/module_catalog.h"
#include "modules/module_runtime.h"
#include "modules/module_service.h"
#include "network/tunnel_service.h"
#include "network/wifi_service.h"
#include "scheduler/scheduler_service.h"
#include "settings/settings_service.h"
#include "storage/filesystem_service.h"
#include "system/system_metrics.h"
#include "terminal/terminal_service.h"

namespace esp_admin {

class HttpServer {
public:
    HttpServer(WifiService& wifi, FileSystemService& storage, SystemMetrics& metrics,
               scheduler::SchedulerService& scheduler, modules::ModuleService& modules,
               settings::SettingsService& settings, terminal::TerminalService& terminal,
               database::DatabaseService& database, network::TunnelService& tunnel,
               modules::ModuleCatalog& catalog, modules::ModuleRuntime& module_runtime,
               camera::CameraService& camera);
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    esp_err_t start(std::uint16_t port);
    esp_err_t stop();

private:
    static esp_err_t health_handler(httpd_req_t* request);
    static esp_err_t system_handler(httpd_req_t* request);
    static esp_err_t memory_free_handler(httpd_req_t* request);
    static esp_err_t restart_handler(httpd_req_t* request);
    static esp_err_t list_files_handler(httpd_req_t* request);
    static esp_err_t upload_file_handler(httpd_req_t* request);
    static esp_err_t delete_file_handler(httpd_req_t* request);
    static esp_err_t download_file_handler(httpd_req_t* request);
    static esp_err_t create_directory_handler(httpd_req_t* request);
    static esp_err_t list_schedules_handler(httpd_req_t* request);
    static esp_err_t create_schedule_handler(httpd_req_t* request);
    static esp_err_t update_schedule_handler(httpd_req_t* request);
    static esp_err_t delete_schedule_handler(httpd_req_t* request);
    static esp_err_t run_schedule_handler(httpd_req_t* request);
    static esp_err_t get_scheduler_settings_handler(httpd_req_t* request);
    static esp_err_t update_scheduler_settings_handler(httpd_req_t* request);
    static esp_err_t list_modules_handler(httpd_req_t* request);
    static esp_err_t update_modules_handler(httpd_req_t* request);
    static esp_err_t module_catalog_handler(httpd_req_t* request);
    static esp_err_t install_module_handler(httpd_req_t* request);
    static esp_err_t module_handler(httpd_req_t* request);
    static esp_err_t module_action_handler(httpd_req_t* request);
    static esp_err_t camera_live_handler(httpd_req_t* request);
    static esp_err_t get_locale_handler(httpd_req_t* request);
    static esp_err_t update_locale_handler(httpd_req_t* request);
    static esp_err_t get_site_handler(httpd_req_t* request);
    static esp_err_t terminal_handler(httpd_req_t* request);
    static esp_err_t terminal_commands_handler(httpd_req_t* request);
    static esp_err_t list_records_handler(httpd_req_t* request);
    static esp_err_t create_record_handler(httpd_req_t* request);
    static esp_err_t get_record_handler(httpd_req_t* request);
    static esp_err_t update_record_handler(httpd_req_t* request);
    static esp_err_t delete_record_handler(httpd_req_t* request);
    static esp_err_t list_record_tables_handler(httpd_req_t* request);
    static esp_err_t create_record_table_handler(httpd_req_t* request);
    static esp_err_t record_table_handler(httpd_req_t* request);
    static esp_err_t record_row_handler(httpd_req_t* request);
    static esp_err_t database_status_handler(httpd_req_t* request);
    static esp_err_t download_database_handler(httpd_req_t* request);
    static esp_err_t restore_database_handler(httpd_req_t* request);
    static esp_err_t tunnel_status_handler(httpd_req_t* request);
    static esp_err_t root_handler(httpd_req_t* request);
    static esp_err_t static_file_handler(httpd_req_t* request);

    bool register_handlers();
    bool is_authorized(httpd_req_t* request) const;
    bool is_cron_module_available() const;
    bool is_files_module_available() const;
    bool is_terminal_module_available() const;
    bool is_records_module_available() const;
    bool is_cameras_module_available() const;
    esp_err_t send_health(httpd_req_t* request);
    esp_err_t send_system(httpd_req_t* request);
    esp_err_t send_file_list(httpd_req_t* request);
    esp_err_t send_schedule_list(httpd_req_t* request);
    esp_err_t send_schedule(httpd_req_t* request, const scheduler::ScheduledTask& task);
    esp_err_t send_scheduler_settings(httpd_req_t* request);
    esp_err_t send_module_list(httpd_req_t* request);
    esp_err_t send_module_catalog(httpd_req_t* request);
    esp_err_t send_installed_module(httpd_req_t* request,
                                    const modules::InstalledModule& module,
                                    const char* status = "200 OK");
    esp_err_t send_module_asset(httpd_req_t* request,
                                const modules::InstalledModule& module);
    esp_err_t send_locale(httpd_req_t* request);
    esp_err_t send_site(httpd_req_t* request);
    esp_err_t send_record(httpd_req_t* request, const database::Record& record);
    esp_err_t send_record_list(httpd_req_t* request);
    esp_err_t send_record_table(httpd_req_t* request,
                                const database::TableDefinition& definition);
    esp_err_t send_record_table_list(httpd_req_t* request);
    esp_err_t send_record_row(httpd_req_t* request, const database::TableRow& row);
    esp_err_t send_record_row_list(httpd_req_t* request);
    esp_err_t send_file_download(httpd_req_t* request, const std::string& path);
    esp_err_t send_database_status(httpd_req_t* request);
    esp_err_t send_database_backup(httpd_req_t* request);
    esp_err_t restore_database(httpd_req_t* request);
    esp_err_t send_tunnel_status(httpd_req_t* request);
    esp_err_t send_static_file(httpd_req_t* request, const std::string& name);

    WifiService& wifi_;
    FileSystemService& storage_;
    SystemMetrics& metrics_;
    scheduler::SchedulerService& scheduler_;
    modules::ModuleService& modules_;
    modules::ModuleCatalog& catalog_;
    modules::ModuleRuntime& module_runtime_;
    camera::CameraService& camera_;
    settings::SettingsService& settings_;
    terminal::TerminalService& terminal_;
    database::DatabaseService& database_;
    network::TunnelService& tunnel_;
    httpd_handle_t server_{nullptr};
};

}  // namespace esp_admin
