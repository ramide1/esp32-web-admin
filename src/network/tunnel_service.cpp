#include "network/tunnel_service.h"

#include <cstdio>
#include <cstring>

#include "app_config.h"
#include "esp_log.h"
#include "ssh_client.h"

namespace esp_admin {
namespace network {
namespace {

constexpr char tag[] = "tunnel";

// Servidor HTTP local al que se reenvia el trafico del tunel. El panel solo
// escucha en la Wi-Fi, pero el servicio accede siempre por loopback: si el
// puerto cambiara, la interfaz seguiria siendo accesible por el tunel.
constexpr char local_host[] = "127.0.0.1";

}  // namespace

const char* tunnel_state_name(TunnelState state) noexcept {
    switch (state) {
        case TunnelState::Disabled:
            return "disabled";
        case TunnelState::Starting:
            return "starting";
        case TunnelState::Connected:
            return "connected";
        case TunnelState::Reconnecting:
            return "reconnecting";
        case TunnelState::Stopped:
            return "stopped";
    }
    return "stopped";
}

TunnelService::TunnelService(WifiService& wifi) : wifi_(wifi) {}

TunnelService::~TunnelService() {
    stop();
}

esp_err_t TunnelService::start() {
    if (running_.load(std::memory_order_acquire)) {
        return ESP_ERR_INVALID_STATE;
    }

    // El tunel solo se configura en tiempo de compilacion: no hay forma de
    // activarlo desde la interfaz, de modo que no se puede abrir sin querer.
    if (!config::pinggy_enabled) {
        set_state(TunnelState::Disabled, nullptr);
        ESP_LOGI(tag, "PINGGY_ENABLED is off; the reverse tunnel stays closed");
        return ESP_OK;
    }

    if (!build_remote_command()) {
        ESP_LOGE(tag, "PINGGY_BASIC_USER and PINGGY_BASIC_PASSWORD must be set");
        set_state(TunnelState::Disabled, "invalid_basic_credentials");
        return ESP_ERR_INVALID_ARG;
    }

    if (config::pinggy_host_key_fingerprint[0] == '\0') {
        // Sin huella el cliente aceptaria cualquier servidor: se rechaza.
        ESP_LOGE(tag, "PINGGY_HOST_KEY_FINGERPRINT must be set to enable the tunnel");
        set_state(TunnelState::Disabled, "missing_host_key_fingerprint");
        return ESP_ERR_INVALID_ARG;
    }

    if (!config::authentication_enabled()) {
        // El token del panel es opcional: si no hay token, la unica proteccion
        // de la URL publica es la autenticacion basica del tunel y el panel
        // queda ademas abierto en la red local. Se avisa en el log.
        ESP_LOGW(tag, "The tunnel is active without an administration token: "
                      "only the tunnel's basic authentication protects the panel");
    }

    stop_requested_ = false;
    task_finished_.store(false, std::memory_order_release);

    // La sesion de SSH hace ECDH, verifica la firma RSA del servidor y cifra
    // cada paquete. El marco de pila mas profundo es el del intercambio de
    // claves (2,1 KB) mas el stack interno de mbedtls. La marca de agua
    // medida con 16 KB deja mas de 13 KB libres en el peor caso, asi que 12 KB
    // siguen dejando margen (con 8 KB el ESP32 se reiniciaba durante el KEX)
    // y devuelven 4 KB al heap.
    const BaseType_t result =
        xTaskCreate(&TunnelService::task_entry, "ssh_tunnel", 12288, this, 4, &task_);
    if (result != pdPASS) {
        ESP_LOGE(tag, "Unable to create the tunnel task");
        task_ = nullptr;
        return ESP_ERR_NO_MEM;
    }

    running_.store(true, std::memory_order_release);
    ESP_LOGI(tag, "Tunnel task started (%s:%u)", config::pinggy_host,
             static_cast<unsigned>(config::pinggy_port));
    return ESP_OK;
}

esp_err_t TunnelService::stop() {
    if (!running_.load(std::memory_order_acquire)) {
        return ESP_OK;
    }

    stop_requested_ = true;

    // Se espera a que la tarea salga sola: borrarla a la fuerza dejaria el
    // socket SSH abierto y las claves de PSA sin liberar. La espera cubre el
    // tiempo de espera de conexion del cliente (15 s).
    for (int attempt = 0; attempt < 200; ++attempt) {
        if (task_finished_.load(std::memory_order_acquire)) {
            running_.store(false, std::memory_order_release);
            task_ = nullptr;
            set_state(TunnelState::Stopped, nullptr);
            ESP_LOGI(tag, "Tunnel stopped");
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    ESP_LOGW(tag, "The tunnel task did not stop within 20 seconds; deleting it");
    if (task_ != nullptr) {
        vTaskDelete(task_);
        task_ = nullptr;
    }
    running_.store(false, std::memory_order_release);
    set_state(TunnelState::Stopped, nullptr);
    return ESP_OK;
}

TunnelSnapshot TunnelService::snapshot() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    TunnelSnapshot copy = snapshot_;
    // Los contadores los escribe la tarea del tunel sin este mutex: cada campo
    // es una palabra alineada, asi que la copia es siempre valida.
    copy.channels_accepted = channel_stats_.accepted;
    copy.channels_rejected = channel_stats_.rejected;
    copy.channels_active = channel_stats_.active;
    copy.channels_maximum_active = channel_stats_.maximum_active;
    copy.channels_remote_closed = channel_stats_.active_remote_closed;
    copy.channels_local_closed = channel_stats_.active_local_closed;
    copy.channels_both_closed = channel_stats_.active_both_closed;
    copy.channels_open = channel_stats_.active_open;
    return copy;
}

void TunnelService::task_entry(void* argument) noexcept {
    auto* service = static_cast<TunnelService*>(argument);
    if (service != nullptr) {
        service->run_loop();
        service->task_finished_.store(true, std::memory_order_release);
    }
    vTaskDelete(nullptr);
}

void TunnelService::url_callback(const char* url, void* context) noexcept {
    auto* service = static_cast<TunnelService*>(context);
    if (service != nullptr && url != nullptr) {
        service->store_url(url);
    }
}

void TunnelService::store_url(const char* url) noexcept {
    // El servidor anuncia la URL cuando el reenvio ya esta establecido: a
    // partir de ese momento el tunel sirve trafico. La llamada ocurre desde la
    // misma tarea del tunel, asi que no hay carrera con el bucle principal.
    std::lock_guard<std::mutex> lock(state_mutex_);
    strlcpy(snapshot_.url, url, sizeof(snapshot_.url));
    snapshot_.state = TunnelState::Connected;
    snapshot_.last_error[0] = '\0';
}

void TunnelService::set_state(TunnelState state, const char* last_error) noexcept {
    std::lock_guard<std::mutex> lock(state_mutex_);
    snapshot_.state = state;
    if (last_error != nullptr) {
        strlcpy(snapshot_.last_error, last_error, sizeof(snapshot_.last_error));
    } else {
        snapshot_.last_error[0] = '\0';
    }
}

bool TunnelService::build_remote_command() noexcept {
    if (config::pinggy_basic_user[0] == '\0' ||
        config::pinggy_basic_password[0] == '\0') {
        return false;
    }

    const int written =
        snprintf(remote_command_, sizeof(remote_command_), "b:%s:%s",
                 config::pinggy_basic_user, config::pinggy_basic_password);
    if (written < 0 || static_cast<std::size_t>(written) >= sizeof(remote_command_)) {
        remote_command_[0] = '\0';
        return false;
    }
    return true;
}

bool TunnelService::wait_for_wifi() noexcept {
    set_state(TunnelState::Starting, nullptr);

    // Sin Wi-Fi el tunel no tiene sentido: se espera en lugar de gastar
    // intentos de conexion que fallarian por DNS.
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(60000);
    while (!stop_requested_ && !wifi_.is_connected() &&
           xTaskGetTickCount() < deadline) {
        vTaskDelay(wifi_poll_ticks_);
    }
    return wifi_.is_connected();
}

void TunnelService::backoff(std::uint32_t& retry_delay_ms) noexcept {
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(retry_delay_ms);
    while (!stop_requested_ && xTaskGetTickCount() < deadline) {
        vTaskDelay(wifi_poll_ticks_);
    }
    retry_delay_ms = retry_delay_ms >= maximum_retry_ms_ ? maximum_retry_ms_
                                                         : retry_delay_ms * 2;
}

void TunnelService::run_loop() noexcept {
    // El nombre local no es "config" para no confundirse con el espacio de
    // nombres "esp_admin::config" del que salen los valores compilados.
    ssh_client_config_t client_config{};
    client_config.host = config::pinggy_host;
    client_config.port = config::pinggy_port;
    client_config.user = config::pinggy_ssh_user;
    client_config.password = config::pinggy_ssh_password;
    client_config.remote_command = remote_command_;
    client_config.host_key_fingerprint = config::pinggy_host_key_fingerprint;
    client_config.local_host = local_host;
    client_config.local_port = config::http_port;
    client_config.timeout_ms = connection_timeout_ms_;
    client_config.stop_requested = &stop_requested_;
    client_config.stats = &channel_stats_;

    std::uint32_t retry_delay_ms = initial_retry_ms_;

    while (!stop_requested_) {
        if (!wait_for_wifi()) {
            if (stop_requested_) {
                break;
            }
            set_state(TunnelState::Starting, nullptr);
            backoff(retry_delay_ms);
            continue;
        }

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            snapshot_.attempts += 1;
        }
        set_state(TunnelState::Starting, nullptr);

        const esp_err_t result =
            ssh_client_run(&client_config, &TunnelService::url_callback, this);

        // El margen de pila deja claro si el margen de 16 KB sigue siendo
        // suficiente: el valor es el minimo libre que quedo en la tarea.
        ESP_LOGI(tag, "Minimum free stack in the tunnel task: %u bytes",
                 static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));

        if (stop_requested_) {
            break;
        }

        // La URL deja de valir en cuanto se cierra la sesion.
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            snapshot_.url[0] = '\0';
        }

        set_state(TunnelState::Reconnecting, esp_err_to_name(result));
        ESP_LOGW(tag, "Tunnel session ended (%s); retrying in %u ms",
                 esp_err_to_name(result), static_cast<unsigned>(retry_delay_ms));
        backoff(retry_delay_ms);
    }

    set_state(TunnelState::Stopped, nullptr);
}

}  // namespace network
}  // namespace esp_admin
