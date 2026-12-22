#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

#include "esp_err.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

namespace esp_admin {

enum class WifiConnectionState {
    NotConfigured,
    Stopped,
    Connecting,
    Connected,
    Disconnected,
    Error,
};

struct WifiSnapshot {
    WifiConnectionState state{WifiConnectionState::Stopped};
    char ip_address[16]{};
    std::int32_t rssi{0};
    std::uint8_t channel{0};
};

const char* wifi_state_name(WifiConnectionState state) noexcept;

class WifiService {
public:
    WifiService() = default;
    ~WifiService();

    WifiService(const WifiService&) = delete;
    WifiService& operator=(const WifiService&) = delete;

    esp_err_t start();
    esp_err_t stop();

    bool is_connected() const noexcept;
    WifiConnectionState state() const noexcept;
    WifiSnapshot snapshot() const;

private:
    static constexpr EventBits_t connected_bit = BIT(0);
    static constexpr EventBits_t disconnected_bit = BIT(1);
    static constexpr EventBits_t stop_bit = BIT(2);

    static void event_handler(void* argument, esp_event_base_t event_base, int32_t event_id,
                              void* event_data) noexcept;
    static void reconnect_task_entry(void* argument) noexcept;

    void handle_wifi_event(int32_t event_id, void* event_data) noexcept;
    void handle_ip_event(int32_t event_id, void* event_data) noexcept;
    void log_scan_diagnostic() noexcept;
    void run_reconnect_loop() noexcept;
    void set_state(WifiConnectionState new_state) noexcept;

    esp_netif_t* station_netif_{nullptr};
    esp_event_handler_instance_t wifi_event_handler_{nullptr};
    esp_event_handler_instance_t ip_event_handler_{nullptr};
    EventGroupHandle_t events_{nullptr};
    TaskHandle_t reconnect_task_{nullptr};

    std::atomic_bool running_{false};
    bool wifi_initialized_{false};
    bool wifi_started_{false};
    mutable std::mutex state_mutex_;
    WifiConnectionState state_{WifiConnectionState::Stopped};
    char ip_address_[16]{};
    std::int32_t rssi_{0};
    std::uint8_t channel_{0};
};

}  // namespace esp_admin
