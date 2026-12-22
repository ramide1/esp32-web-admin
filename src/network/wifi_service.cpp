#include "network/wifi_service.h"

#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include "app_config.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "lwip/ip_addr.h"

namespace esp_admin {
namespace {

constexpr char tag[] = "wifi";
constexpr TickType_t initial_retry_delay = pdMS_TO_TICKS(250);
constexpr TickType_t maximum_retry_delay = pdMS_TO_TICKS(30000);
constexpr TickType_t connection_timeout = pdMS_TO_TICKS(15000);
constexpr unsigned maximum_matching_ap_logs = 4;
constexpr std::size_t maximum_station_ssid_bytes = 32;

const char* auth_mode_name(wifi_auth_mode_t auth_mode) noexcept {
    switch (auth_mode) {
        case WIFI_AUTH_OPEN:
            return "open";
        case WIFI_AUTH_WEP:
            return "wep";
        case WIFI_AUTH_WPA_PSK:
            return "wpa-psk";
        case WIFI_AUTH_WPA2_PSK:
            return "wpa2-psk";
        case WIFI_AUTH_WPA_WPA2_PSK:
            return "wpa/wpa2-psk";
        case WIFI_AUTH_WPA2_ENTERPRISE:
            return "wpa2-enterprise";
        case WIFI_AUTH_WPA3_PSK:
            return "wpa3-psk";
        case WIFI_AUTH_WPA2_WPA3_PSK:
            return "wpa2/wpa3-psk";
        case WIFI_AUTH_WAPI_PSK:
            return "wapi-psk";
        case WIFI_AUTH_OWE:
            return "owe";
        case WIFI_AUTH_WPA3_ENT_192:
            return "wpa3-enterprise-192";
        case WIFI_AUTH_DPP:
            return "dpp";
        case WIFI_AUTH_WPA3_ENTERPRISE:
            return "wpa3-enterprise";
        case WIFI_AUTH_WPA2_WPA3_ENTERPRISE:
            return "wpa2/wpa3-enterprise";
        case WIFI_AUTH_WPA_ENTERPRISE:
            return "wpa-enterprise";
        case WIFI_AUTH_UNKNOWN:
            return "unknown";
        default:
            return "other";
    }
}

bool matches_configured_ssid(const wifi_ap_record_t& access_point) noexcept {
    const std::size_t configured_length = std::strlen(config::wifi_ssid);
    if (configured_length >= sizeof(access_point.ssid)) {
        return false;
    }

    return std::memcmp(access_point.ssid, config::wifi_ssid, configured_length) == 0 &&
           access_point.ssid[configured_length] == '\0';
}

TickType_t retry_delay(unsigned attempt) noexcept {
    if (attempt == 0) {
        return initial_retry_delay;
    }

    TickType_t delay = pdMS_TO_TICKS(1000);
    for (unsigned index = 1; index < attempt && delay < maximum_retry_delay; ++index) {
        delay *= 2;
        if (delay > maximum_retry_delay) {
            delay = maximum_retry_delay;
        }
    }
    return delay;
}

}  // namespace

const char* wifi_state_name(WifiConnectionState state) noexcept {
    switch (state) {
        case WifiConnectionState::NotConfigured:
            return "not_configured";
        case WifiConnectionState::Stopped:
            return "stopped";
        case WifiConnectionState::Connecting:
            return "connecting";
        case WifiConnectionState::Connected:
            return "connected";
        case WifiConnectionState::Disconnected:
            return "disconnected";
        case WifiConnectionState::Error:
            return "error";
    }
    return "unknown";
}

WifiService::~WifiService() {
    stop();
}

esp_err_t WifiService::start() {
    if (station_netif_ != nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    events_ = xEventGroupCreate();
    if (events_ == nullptr) {
        ESP_LOGE(tag, "Unable to create the Wi-Fi event group");
        return ESP_ERR_NO_MEM;
    }

    station_netif_ = esp_netif_create_default_wifi_sta();
    if (station_netif_ == nullptr) {
        ESP_LOGE(tag, "Unable to create the default station netif");
        vEventGroupDelete(events_);
        events_ = nullptr;
        return ESP_FAIL;
    }

    // No se fija el hostname DHCP: se deja el valor por defecto de ESP-IDF
    // (derivado de la MAC), igual que el ejemplo de Arduino.

    wifi_init_config_t initialization = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t result = esp_wifi_init(&initialization);
    wifi_initialized_ = result == ESP_OK;
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to initialize Wi-Fi: %s", esp_err_to_name(result));
        stop();
        return result;
    }

    result = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to select RAM Wi-Fi storage: %s", esp_err_to_name(result));
        stop();
        return result;
    }

    result = esp_wifi_set_mode(WIFI_MODE_STA);
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to select station mode: %s", esp_err_to_name(result));
        stop();
        return result;
    }

    result = esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &WifiService::event_handler, this, &wifi_event_handler_);
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to register the Wi-Fi event handler: %s", esp_err_to_name(result));
        stop();
        return result;
    }

    result = esp_event_handler_instance_register(
        IP_EVENT, ESP_EVENT_ANY_ID, &WifiService::event_handler, this, &ip_event_handler_);
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to register the IP event handler: %s", esp_err_to_name(result));
        stop();
        return result;
    }

    if (config::wifi_ssid[0] == '\0') {
        set_state(WifiConnectionState::NotConfigured);
        ESP_LOGW(tag, "WIFI_SSID is empty; configure .env and rebuild the firmware");
        return ESP_ERR_INVALID_STATE;
    }

    wifi_config_t station_config{};
    strlcpy(reinterpret_cast<char*>(station_config.sta.ssid), config::wifi_ssid,
            sizeof(station_config.sta.ssid));
    strlcpy(reinterpret_cast<char*>(station_config.sta.password), config::wifi_password,
            sizeof(station_config.sta.password));
    station_config.sta.threshold.authmode =
        config::wifi_password[0] == '\0' ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;

    result = esp_wifi_set_config(WIFI_IF_STA, &station_config);
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to configure the station: %s", esp_err_to_name(result));
        stop();
        return result;
    }

    result = esp_wifi_start();
    wifi_started_ = result == ESP_OK;
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to start Wi-Fi: %s", esp_err_to_name(result));
        stop();
        return result;
    }

    // Sin ahorro de energia: el panel siempre esta sirviendo y el modem sleep
    // retrasa cada paquete hasta el siguiente beacon (100 ms). Con el ahorro
    // activo el tunel movia ~8 KB/s y las respuestas grandes se atascaban
    // hasta que el servidor HTTP abandonaba; el dispositivo va enchufado.
    result = esp_wifi_set_ps(WIFI_PS_NONE);
    if (result != ESP_OK) {
        ESP_LOGW(tag, "Unable to disable Wi-Fi power save: %s", esp_err_to_name(result));
    }

    // No se fija la politica regulatoria del dominio Wi-Fi: se deja el valor
    // por defecto de ESP-IDF (mundo), igual que el ejemplo de Arduino.
    running_.store(true, std::memory_order_release);
    const BaseType_t task_result = xTaskCreate(
        &WifiService::reconnect_task_entry, "wifi_reconnect", 3072, this, 3, &reconnect_task_);
    if (task_result != pdPASS) {
        running_.store(false, std::memory_order_release);
        ESP_LOGE(tag, "Unable to create the Wi-Fi reconnect task");
        stop();
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(tag, "Wi-Fi station started");
    return ESP_OK;
}

esp_err_t WifiService::stop() {
    running_.store(false, std::memory_order_release);
    if (events_ != nullptr) {
        xEventGroupSetBits(events_, stop_bit);
    }

    if (reconnect_task_ != nullptr) {
        vTaskDelete(reconnect_task_);
        reconnect_task_ = nullptr;
    }

    if (wifi_event_handler_ != nullptr) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                              wifi_event_handler_);
        wifi_event_handler_ = nullptr;
    }
    if (ip_event_handler_ != nullptr) {
        esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID, ip_event_handler_);
        ip_event_handler_ = nullptr;
    }

    if (station_netif_ != nullptr) {
        if (wifi_initialized_) {
            if (wifi_started_) {
                esp_wifi_stop();
            }
            esp_wifi_set_mode(WIFI_MODE_NULL);
            esp_wifi_deinit();
        }
        wifi_initialized_ = false;
        wifi_started_ = false;
        esp_netif_destroy(station_netif_);
        station_netif_ = nullptr;
    }

    if (events_ != nullptr) {
        vEventGroupDelete(events_);
        events_ = nullptr;
    }

    set_state(WifiConnectionState::Stopped);
    return ESP_OK;
}

bool WifiService::is_connected() const noexcept {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return state_ == WifiConnectionState::Connected;
}

WifiConnectionState WifiService::state() const noexcept {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return state_;
}

WifiSnapshot WifiService::snapshot() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    WifiSnapshot result{};
    result.state = state_;
    strlcpy(result.ip_address, ip_address_, sizeof(result.ip_address));
    result.rssi = rssi_;
    result.channel = channel_;
    return result;
}

void WifiService::event_handler(void* argument, esp_event_base_t event_base, int32_t event_id,
                                void* event_data) noexcept {
    auto* service = static_cast<WifiService*>(argument);
    if (service == nullptr) {
        return;
    }

    if (event_base == WIFI_EVENT) {
        service->handle_wifi_event(event_id, event_data);
    } else if (event_base == IP_EVENT) {
        service->handle_ip_event(event_id, event_data);
    }
}

void WifiService::handle_wifi_event(int32_t event_id, void* event_data) noexcept {
    switch (event_id) {
        case WIFI_EVENT_STA_CONNECTED:
            set_state(WifiConnectionState::Connecting);
            break;

        case WIFI_EVENT_STA_DISCONNECTED: {
            set_state(WifiConnectionState::Disconnected);
            xEventGroupClearBits(events_, connected_bit);
            xEventGroupSetBits(events_, disconnected_bit);

            if (event_data != nullptr) {
                const auto* disconnected = static_cast<const wifi_event_sta_disconnected_t*>(event_data);
                ESP_LOGW(tag, "Wi-Fi disconnected (reason %d)", disconnected->reason);
            }
            break;
        }

        default:
            break;
    }
}

void WifiService::handle_ip_event(int32_t event_id, void* event_data) noexcept {
    if (event_id != IP_EVENT_STA_GOT_IP || event_data == nullptr) {
        return;
    }

    const auto* event = static_cast<const ip_event_got_ip_t*>(event_data);
    char formatted_ip[16]{};
    snprintf(formatted_ip, sizeof(formatted_ip), IPSTR, IP2STR(&event->ip_info.ip));

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        state_ = WifiConnectionState::Connected;
        strlcpy(ip_address_, formatted_ip, sizeof(ip_address_));
    }

    wifi_ap_record_t access_point{};
    if (esp_wifi_sta_get_ap_info(&access_point) == ESP_OK) {
        std::lock_guard<std::mutex> lock(state_mutex_);
        rssi_ = access_point.rssi;
        channel_ = access_point.primary;
    }

    xEventGroupClearBits(events_, disconnected_bit);
    xEventGroupSetBits(events_, connected_bit);
    ESP_LOGI(tag, "Connected to Wi-Fi; IP address: %s", formatted_ip);
}

void WifiService::reconnect_task_entry(void* argument) noexcept {
    auto* service = static_cast<WifiService*>(argument);
    if (service != nullptr) {
        service->run_reconnect_loop();
    }
    vTaskDelete(nullptr);
}

void WifiService::log_scan_diagnostic() noexcept {
    if (!wifi_started_ || config::wifi_ssid[0] == '\0') {
        return;
    }

    wifi_scan_config_t scan_configuration{};
    scan_configuration.show_hidden = true;
    scan_configuration.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    scan_configuration.scan_time.active.min = WIFI_ACTIVE_SCAN_MIN_DEFAULT_TIME;
    scan_configuration.scan_time.active.max = WIFI_ACTIVE_SCAN_MAX_DEFAULT_TIME;
    scan_configuration.scan_time.passive = WIFI_PASSIVE_SCAN_DEFAULT_TIME;
    scan_configuration.home_chan_dwell_time = WIFI_SCAN_HOME_CHANNEL_DWELL_DEFAULT_TIME;

    const wifi_auth_mode_t required_auth_mode =
        config::wifi_password[0] == '\0' ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    const auto configured_ssid_length = static_cast<unsigned>(std::strlen(config::wifi_ssid));
    ESP_LOGI(tag,
             "Starting Wi-Fi scan diagnostic (SSID length: %u bytes, required auth: %s, "
             "hidden entries included)",
             configured_ssid_length, auth_mode_name(required_auth_mode));

    esp_err_t result = esp_wifi_scan_start(&scan_configuration, true);
    if (result != ESP_OK) {
        ESP_LOGW(tag, "Wi-Fi scan diagnostic could not start: %s", esp_err_to_name(result));
        return;
    }

    uint16_t ap_count = 0;
    result = esp_wifi_scan_get_ap_num(&ap_count);
    if (result != ESP_OK) {
        ESP_LOGW(tag, "Wi-Fi scan diagnostic could not read the AP count: %s",
                 esp_err_to_name(result));
        esp_wifi_clear_ap_list();
        return;
    }

    ESP_LOGI(tag, "Wi-Fi scan diagnostic found %u APs", static_cast<unsigned>(ap_count));
    bool configured_ssid_found = false;
    unsigned matching_ap_count = 0;
    uint16_t fetched_ap_count = 0;

    for (uint16_t index = 0; index < ap_count; ++index) {
        wifi_ap_record_t access_point{};
        result = esp_wifi_scan_get_ap_record(&access_point);
        if (result != ESP_OK) {
            ESP_LOGW(tag, "Wi-Fi scan diagnostic stopped after %u records: %s",
                     static_cast<unsigned>(fetched_ap_count), esp_err_to_name(result));
            break;
        }
        ++fetched_ap_count;

#ifdef WIFI_DEBUG_LOG_SCAN_SSIDS
        ESP_LOGI(tag,
                 "Scan AP[%u]: ssid=%s channel=%u auth=%s RSSI=%d dBm",
                 static_cast<unsigned>(index), reinterpret_cast<const char*>(access_point.ssid),
                 static_cast<unsigned>(access_point.primary), auth_mode_name(access_point.authmode),
                 static_cast<int>(access_point.rssi));
#endif

        if (!matches_configured_ssid(access_point)) {
            continue;
        }

        configured_ssid_found = true;
        ++matching_ap_count;
        if (matching_ap_count <= maximum_matching_ap_logs) {
            ESP_LOGI(tag,
                     "Configured SSID is visible: channel=%u, auth=%s (%d), RSSI=%d dBm",
                     static_cast<unsigned>(access_point.primary),
                     auth_mode_name(access_point.authmode),
                     static_cast<int>(access_point.authmode), static_cast<int>(access_point.rssi));
        }
    }

    if (fetched_ap_count < ap_count) {
        result = esp_wifi_clear_ap_list();
        if (result != ESP_OK) {
            ESP_LOGW(tag, "Wi-Fi scan diagnostic could not clear the AP list: %s",
                     esp_err_to_name(result));
        }
    }

    if (!configured_ssid_found) {
        std::array<uint8_t, maximum_station_ssid_bytes + 1> targeted_ssid{};
        std::memcpy(targeted_ssid.data(), config::wifi_ssid, configured_ssid_length);

        wifi_scan_config_t targeted_configuration = scan_configuration;
        targeted_configuration.ssid = targeted_ssid.data();

        ESP_LOGI(tag, "Running a targeted scan for the configured SSID to check for a hidden AP");
        result = esp_wifi_scan_start(&targeted_configuration, true);
        if (result != ESP_OK) {
            ESP_LOGW(tag, "Targeted Wi-Fi scan diagnostic could not start: %s",
                     esp_err_to_name(result));
        } else {
            uint16_t targeted_ap_count = 0;
            result = esp_wifi_scan_get_ap_num(&targeted_ap_count);
            if (result != ESP_OK) {
                ESP_LOGW(tag, "Targeted Wi-Fi scan diagnostic could not read the AP count: %s",
                         esp_err_to_name(result));
                esp_wifi_clear_ap_list();
            } else if (targeted_ap_count == 0) {
                ESP_LOGI(tag, "Targeted scan did not find the configured SSID");
            } else {
                ESP_LOGW(tag,
                         "Targeted scan found %u AP(s) for the configured SSID; the SSID may be "
                         "hidden or not broadcast",
                         static_cast<unsigned>(targeted_ap_count));

                uint16_t fetched_targeted_ap_count = 0;
                unsigned logged_targeted_ap_count = 0;
                for (uint16_t index = 0; index < targeted_ap_count; ++index) {
                    wifi_ap_record_t access_point{};
                    result = esp_wifi_scan_get_ap_record(&access_point);
                    if (result != ESP_OK) {
                        ESP_LOGW(tag, "Targeted Wi-Fi scan diagnostic stopped after %u records: %s",
                                 static_cast<unsigned>(fetched_targeted_ap_count),
                                 esp_err_to_name(result));
                        break;
                    }
                    ++fetched_targeted_ap_count;

                    if (logged_targeted_ap_count < maximum_matching_ap_logs) {
                        ++logged_targeted_ap_count;
                        ESP_LOGI(tag,
                                 "Targeted SSID match: channel=%u, auth=%s (%d), RSSI=%d dBm",
                                 static_cast<unsigned>(access_point.primary),
                                 auth_mode_name(access_point.authmode),
                                 static_cast<int>(access_point.authmode),
                                 static_cast<int>(access_point.rssi));
                    }
                }

                if (fetched_targeted_ap_count < targeted_ap_count) {
                    result = esp_wifi_clear_ap_list();
                    if (result != ESP_OK) {
                        ESP_LOGW(tag,
                                 "Targeted Wi-Fi scan diagnostic could not clear the AP list: %s",
                                 esp_err_to_name(result));
                    }
                }
            }
        }

        ESP_LOGW(tag,
                 "Configured SSID was not visible in the general scan (%u APs found); check the "
                 "SSID, 2.4 GHz availability and router security",
                 static_cast<unsigned>(ap_count));
    } else if (matching_ap_count > maximum_matching_ap_logs) {
        ESP_LOGI(tag, "Configured SSID matched %u APs; only the strongest %u were logged",
                 matching_ap_count, maximum_matching_ap_logs);
    }
}

void WifiService::run_reconnect_loop() noexcept {
    unsigned attempt = 0;
    bool scan_diagnostic_completed = false;

    while (running_.load(std::memory_order_acquire)) {
        if (!scan_diagnostic_completed) {
            log_scan_diagnostic();
            scan_diagnostic_completed = true;
        }

        if (is_connected()) {
            const EventBits_t result = xEventGroupWaitBits(
                events_, disconnected_bit | stop_bit, pdTRUE, false, portMAX_DELAY);
            if ((result & stop_bit) != 0) {
                break;
            }
            continue;
        }

        vTaskDelay(retry_delay(attempt));
        if (!running_.load(std::memory_order_acquire)) {
            break;
        }
        if (is_connected()) {
            continue;
        }

        // Si la estacion ya esta asociada al AP solo falta la IP (DHCP en
        // curso). Volver a pedir la conexion en ese estado hace que el
        // controlador la desconecte y reinicie el DHCP: en placa se vio un
        // bucle de reconexiones sin llegar nunca a tener IP. Se espera a que
        // el DHCP termine (hasta un minuto) sin tocar la asociacion.
        wifi_ap_record_t associated{};
        if (esp_wifi_sta_get_ap_info(&associated) == ESP_OK) {
            const EventBits_t waited =
                xEventGroupWaitBits(events_, connected_bit | disconnected_bit | stop_bit,
                                    pdTRUE, false, pdMS_TO_TICKS(60000));
            if ((waited & stop_bit) != 0) {
                break;
            }
            if ((waited & connected_bit) != 0) {
                attempt = 0;
            } else if ((waited & disconnected_bit) == 0) {
                // Un minuto asociada sin IP: se reinicia la conexion a
                // proposito (el DHCP se ha quedado atascado).
                ESP_LOGW(tag, "Wi-Fi associated without an IP for a minute: reconnecting");
                esp_wifi_disconnect();
            }
            continue;
        }

        xEventGroupClearBits(events_, connected_bit | disconnected_bit);
        set_state(WifiConnectionState::Connecting);

        const esp_err_t result = esp_wifi_connect();
        if (result != ESP_OK && result != ESP_ERR_WIFI_CONN) {
            ESP_LOGW(tag, "Wi-Fi connection request failed: %s", esp_err_to_name(result));
        }

        const EventBits_t wait_result = xEventGroupWaitBits(
            events_, connected_bit | disconnected_bit | stop_bit, pdTRUE, false,
            connection_timeout);
        if ((wait_result & stop_bit) != 0) {
            break;
        }

        if ((wait_result & connected_bit) != 0) {
            attempt = 0;
        } else {
            ++attempt;
        }
    }
}

void WifiService::set_state(WifiConnectionState new_state) noexcept {
    std::lock_guard<std::mutex> lock(state_mutex_);
    state_ = new_state;
    if (new_state != WifiConnectionState::Connected) {
        ip_address_[0] = '\0';
        rssi_ = 0;
        channel_ = 0;
    }
}

}  // namespace esp_admin
