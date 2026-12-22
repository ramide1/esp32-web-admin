#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

#include "esp_err.h"
#include "storage/filesystem_service.h"

namespace esp_admin::bluetooth {

enum class BluetoothState {
    Disabled,
    Starting,
    Advertising,
    Connected,
    Error,
};

// Nombre del estado, para el log y para la API.
const char* state_name(BluetoothState state) noexcept;

struct BluetoothStatus {
    BluetoothState state{BluetoothState::Disabled};
    bool enabled{false};
    bool advertising{false};
    bool connected{false};
    // Nombre con el que se anuncia el dispositivo.
    std::string device_name;
    // Nombre y direccion del movil conectado (si lo hay).
    std::string peer_name;
    std::string peer_address;
    std::size_t files_received{0};
    std::size_t bytes_received{0};
    // Mayor bloque que se puede enviar por BLE con la MTU negociada.
    std::size_t maximum_chunk_bytes{20};
    std::string last_error;
};

// Servicio Bluetooth Low Energy del dispositivo.
//
// El ESP32 es un periferico GATT (NimBLE) con un servicio propio. El movil
// se enlaza desde el panel (Web Bluetooth) y usa las caracteristicas:
//
//   * "command": escritura + notificacion. El movil escribe una orden en
//     JSON y el dispositivo responde con una notificacion en JSON.
//   * "status": lectura + notificacion. Estado del enlace.
//   * "files": escritura. Transferencia de un fichero por trozos.
//   * "filelist": lectura. Lista de los ficheros recibidos.
//
// Los ficheros recibidos se guardan en el directorio privado de la seccion
// nativa "bluetooth" ("private/bluetooth/data/inbox"), en el area privada
// del firmware: no se sirven como recursos estaticos, solo son accesibles
// con el token del panel.
class BluetoothService {
public:
    explicit BluetoothService(FileSystemService& storage);

    BluetoothService(const BluetoothService&) = delete;
    BluetoothService& operator=(const BluetoothService&) = delete;

    // Arranca la pila BLE y empieza a anunciarse. Si el firmware se compilo
    // sin Bluetooth devuelve ESP_ERR_NOT_SUPPORTED.
    esp_err_t start();

    esp_err_t stop();

    BluetoothStatus status() const;

    // Estado en JSON: lo consume la accion "bluetooth.status" del runtime de
    // los modulos.
    std::string status_json() const;

    // UUID del servicio GATT, en el formato que entiende Web Bluetooth.
    static const char* service_uuid() noexcept;

    // Construye el JSON con la lista de ficheros recibidos.
    std::string file_list_json() const;

    // Interfaz con la pila BLE: la llaman los callbacks del host de NimBLE.
    void on_host_reset();
    void on_advertising_started();
    void on_connected(std::uint16_t connection_handle, const std::string& peer_address);
    void on_disconnected();
    void on_mtu_updated(std::uint16_t mtu);
    // Orden recibida por la caracteristica "command".
    void handle_command(std::uint16_t connection_handle, const char* payload,
                        std::size_t length);
    // Bloque recibido por la caracteristica "files".
    void handle_file_chunk(const char* payload, std::size_t length);

private:
    // Gestiona una cabecera de fichero y abre la transferencia.
    bool begin_transfer(const char* payload, std::size_t length);
    // Cierra la transferencia en curso (si la hay) y guarda el fichero.
    void finish_transfer();
    // Notifica a los clientes suscritos un JSON por la caracteristica indicada.
    void notify_json(std::uint16_t connection_handle, std::uint16_t attribute_handle,
                     const std::string& json);
    // Refresca los contadores de ficheros y bytes recibidos.
    void refresh_counters();

    FileSystemService& storage_;
    mutable std::mutex mutex_;
    BluetoothStatus status_{};
    // Transferencia en curso: los bloques llegan por BLE y se escriben en un
    // fichero temporal hasta que llega el final.
    TemporaryUpload upload_{};
    std::string upload_name_;
    std::size_t upload_expected_{0};
    std::size_t upload_received_{0};
    bool transfer_active_{false};
    // Manejador de la conexion BLE activa.
    std::uint16_t connection_handle_{0};
    bool connected_{false};
};

}  // namespace esp_admin::bluetooth
