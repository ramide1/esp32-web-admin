/*
 * Servicio de tunel inverso SSH (Pinggy).
 *
 * Expone el servidor HTTP local del ESP32 a traves de un tunel remoto. El
 * tunel se apoya en el componente "esp32_ssh", que es un cliente SSH de uso
 * acotado: solo implementa lo que necesita este caso (autenticacion por
 * contrasena, "tcpip-forward", lectura de la URL publica y reenvio de los
 * canales entrantes al servidor local).
 *
 * El tunel esta protegido por autenticacion basica: la URL publica no entrega
 * el panel sin credenciales. "PINGGY_ENABLED" (en .env, compilado en el
 * firmware) decide si el servicio arranca; si no esta activo, el tunel no se
 * abre nunca.
 *
 * La sesion se ejecuta en su propia tarea: el servidor HTTP no se bloquea
 * nunca. Si la conexion se cae, el servicio reintenta con espera progresiva.
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "network/wifi_service.h"
#include "ssh_client.h"

namespace esp_admin::network {

enum class TunnelState {
    // "PINGGY_ENABLED" esta desactivado: el tunel no se abre nunca.
    Disabled = 0,
    // Esperando que el Wi-Fi se conecte antes del primer intento.
    Starting,
    // El tunel esta levantado y la URL publica responde.
    Connected,
    // La sesion se corto; se espera antes de reintentar.
    Reconnecting,
    // El servicio esta parado (apagado o parada explicita).
    Stopped,
};

// Foto del estado del tunel para la API y para la interfaz. "url" solo tiene
// contenido cuando el estado es Connected.
struct TunnelSnapshot {
    TunnelState state{TunnelState::Disabled};
    char url[384]{};
    // Nombre del ultimo error ("ESP_ERR_TIMEOUT", ...): no es texto traducible,
    // la interfaz lo muestra tal cual para poder diagnosticar.
    char last_error[32]{};
    std::uint32_t attempts{0};
    // Canales reenviados: aceptados, rechazados, activos y maximo simultaneo.
    // Son contadores de diagnostico (los actualiza la tarea del tunel).
    std::uint32_t channels_accepted{0};
    std::uint32_t channels_rejected{0};
    std::uint32_t channels_active{0};
    std::uint32_t channels_maximum_active{0};
    // Desglose de los activos por lado que falta por cerrar.
    std::uint32_t channels_remote_closed{0};
    std::uint32_t channels_local_closed{0};
    std::uint32_t channels_both_closed{0};
    std::uint32_t channels_open{0};
};

// Nombre estable del estado ("connected", "reconnecting", ...). La API lo
// devuelve tal cual y la interfaz lo traduce por su cuenta.
const char* tunnel_state_name(TunnelState state) noexcept;

class TunnelService {
public:
    explicit TunnelService(WifiService& wifi);
    ~TunnelService();

    TunnelService(const TunnelService&) = delete;
    TunnelService& operator=(const TunnelService&) = delete;

    // Arranca la tarea que mantiene el tunel. Si "PINGGY_ENABLED" esta
    // desactivado no se crea la tarea y el estado queda en Disabled.
    esp_err_t start();
    esp_err_t stop();

    TunnelSnapshot snapshot() const;

private:
    static constexpr const char* tag_ = "tunnel";
    static constexpr std::uint32_t connection_timeout_ms_ = 15000;
    static constexpr TickType_t wifi_poll_ticks_ = pdMS_TO_TICKS(1000);

    // Espera progresiva entre reintentos: 5 s, 10 s, 20 s y 40 s como maximo.
    static constexpr std::uint32_t initial_retry_ms_ = 5000;
    static constexpr std::uint32_t maximum_retry_ms_ = 40000;

    // Comando remoto de Pinggy que protege el tunel con autenticacion basica:
    // "b:<usuario>:<clave>". Las dos partes vienen de .env por separado.
    static constexpr std::size_t remote_command_size_ = 192;

    static void task_entry(void* argument) noexcept;
    static void url_callback(const char* url, void* context) noexcept;

    void run_loop() noexcept;
    void store_url(const char* url) noexcept;
    void set_state(TunnelState state, const char* last_error) noexcept;
    bool wait_for_wifi() noexcept;
    void backoff(std::uint32_t& retry_delay_ms) noexcept;
    bool build_remote_command() noexcept;

    WifiService& wifi_;
    mutable std::mutex state_mutex_;
    TunnelSnapshot snapshot_{};
    std::atomic_bool running_{false};
    // La tarea avisa a "stop()" cuando ha terminado, para no borrarla a la
    // fuerza: si se eliminara durante la sesion SSH, el socket y las claves
    // de PSA quedarian sin liberar.
    std::atomic_bool task_finished_{false};
    // La para la escribe otra tarea y la lee la del tunel: es atomica.
    std::atomic_bool stop_requested_{false};
    TaskHandle_t task_{nullptr};
    char remote_command_[remote_command_size_]{};
    // Los escribe la tarea del tunel a traves del cliente SSH; snapshot() los
    // copia para la API.
    ssh_client_stats_t channel_stats_{};
};

}  // namespace esp_admin::network
