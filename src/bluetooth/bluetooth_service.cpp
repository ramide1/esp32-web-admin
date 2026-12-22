#include "bluetooth/bluetooth_service.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "app_config.h"
#include "cJSON.h"
#include "esp_log.h"

#if BLUETOOTH_ENABLED
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <host/ble_hs.h>
#include <host/ble_uuid.h>
#include <host/util/util.h>
#include <nimble/nimble_port.h>
#include <nimble/nimble_port_freertos.h>
#include <os/os_mbuf.h>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>
#endif

namespace esp_admin::bluetooth {

const char* state_name(BluetoothState state) noexcept {
    switch (state) {
        case BluetoothState::Disabled:
            return "disabled";
        case BluetoothState::Starting:
            return "starting";
        case BluetoothState::Advertising:
            return "advertising";
        case BluetoothState::Connected:
            return "connected";
        case BluetoothState::Error:
            return "error";
    }
    return "unknown";
}

namespace {

using JsonPointer = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

constexpr char tag[] = "bluetooth";

// UUID del servicio y de sus caracteristicas. El movil los usa para encontrar
// el ESP32 con Web Bluetooth (el filtro del servicio).
constexpr char kServiceUuid[] = "7d8f0001-4e2b-4c9e-9c1a-1f0d2b3c4d5e";

// Directorio donde se guardan los ficheros que envia el movil. Es el
// directorio privado de la seccion nativa "bluetooth": vive en el area
// privada del firmware (fuera de la raiz web), asi que no se sirve como
// recurso estatico, solo es accesible con el token del panel.
constexpr char kIncomingDirectory[] = "private/bluetooth/data/inbox";

// Tamano maximo de un fichero recibido por BLE.
constexpr std::size_t kMaximumFileBytes = 256 * 1024;

// Mayor bloque de una orden o de una cabecera de fichero. La MTU preferida
// del dispositivo (512) deja un bloque util de 509 bytes.
constexpr std::size_t kMaximumBlockBytes = 512;

// MTU minima de ATT: el bloque util es la MTU menos la cabecera.
constexpr std::size_t kDefaultChunkBytes = 20;

std::string serialize(const cJSON* object) {
    if (object == nullptr) {
        return "{}";
    }
    char* serialized = cJSON_PrintUnformatted(object);
    if (serialized == nullptr) {
        return "{}";
    }
    std::string result(serialized);
    cJSON_free(serialized);
    return result;
}

JsonPointer parse(const std::string& text) {
    return JsonPointer(cJSON_ParseWithLength(text.data(), text.size()), &cJSON_Delete);
}

}  // namespace

#if BLUETOOTH_ENABLED
namespace {

// BLE_UUID128_INIT espera los bytes en orden inverso: el ultimo byte de la
// cadena es el primero de la lista.
const ble_uuid128_t g_service_uuid =
    BLE_UUID128_INIT(0x5e, 0x4d, 0x3c, 0x2b, 0x0d, 0x1f, 0x1a, 0x9c,
                     0x9e, 0x4c, 0x2b, 0x4e, 0x01, 0x00, 0x8f, 0x7d);
const ble_uuid128_t g_command_uuid =
    BLE_UUID128_INIT(0x5e, 0x4d, 0x3c, 0x2b, 0x0d, 0x1f, 0x1a, 0x9c,
                     0x9e, 0x4c, 0x2b, 0x4e, 0x02, 0x00, 0x8f, 0x7d);
const ble_uuid128_t g_status_uuid =
    BLE_UUID128_INIT(0x5e, 0x4d, 0x3c, 0x2b, 0x0d, 0x1f, 0x1a, 0x9c,
                     0x9e, 0x4c, 0x2b, 0x4e, 0x03, 0x00, 0x8f, 0x7d);
const ble_uuid128_t g_files_uuid =
    BLE_UUID128_INIT(0x5e, 0x4d, 0x3c, 0x2b, 0x0d, 0x1f, 0x1a, 0x9c,
                     0x9e, 0x4c, 0x2b, 0x4e, 0x04, 0x00, 0x8f, 0x7d);
const ble_uuid128_t g_file_list_uuid =
    BLE_UUID128_INIT(0x5e, 0x4d, 0x3c, 0x2b, 0x0d, 0x1f, 0x1a, 0x9c,
                     0x9e, 0x4c, 0x2b, 0x4e, 0x05, 0x00, 0x8f, 0x7d);

// Handles de las caracteristicas: los rellena NimBLE al registrar el servicio.
uint16_t g_command_handle = 0;
uint16_t g_status_handle = 0;
uint16_t g_files_handle = 0;
uint16_t g_file_list_handle = 0;

BluetoothService* g_instance = nullptr;
uint8_t g_own_address_type = 0;

int access_callback(uint16_t connection_handle, uint16_t attribute_handle,
                    struct ble_gatt_access_ctxt* context, void* argument);
int gap_event_callback(struct ble_gap_event* event, void* argument);
void reset_callback(int reason);
void sync_callback();
void register_callback(struct ble_gatt_register_ctxt* context, void* argument);
void host_task_entry(void* argument);

const struct ble_gatt_chr_def g_characteristics[] = {
    {
        .uuid = &g_command_uuid.u,
        .access_cb = access_callback,
        .arg = nullptr,
        .descriptors = nullptr,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_NOTIFY,
        .min_key_size = 0,
        .val_handle = &g_command_handle,
        .cpfd = nullptr,
    },
    {
        .uuid = &g_status_uuid.u,
        .access_cb = access_callback,
        .arg = nullptr,
        .descriptors = nullptr,
        .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
        .min_key_size = 0,
        .val_handle = &g_status_handle,
        .cpfd = nullptr,
    },
    {
        .uuid = &g_files_uuid.u,
        .access_cb = access_callback,
        .arg = nullptr,
        .descriptors = nullptr,
        .flags = BLE_GATT_CHR_F_WRITE,
        .min_key_size = 0,
        .val_handle = &g_files_handle,
        .cpfd = nullptr,
    },
    {
        .uuid = &g_file_list_uuid.u,
        .access_cb = access_callback,
        .arg = nullptr,
        .descriptors = nullptr,
        .flags = BLE_GATT_CHR_F_READ,
        .min_key_size = 0,
        .val_handle = &g_file_list_handle,
        .cpfd = nullptr,
    },
    {
        .uuid = nullptr,
        .access_cb = nullptr,
        .arg = nullptr,
        .descriptors = nullptr,
        .flags = 0,
        .min_key_size = 0,
        .val_handle = nullptr,
        .cpfd = nullptr,
    },
};

const struct ble_gatt_svc_def g_services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &g_service_uuid.u,
        .includes = nullptr,
        .characteristics = g_characteristics,
    },
    {
        .type = 0,
        .uuid = nullptr,
        .includes = nullptr,
        .characteristics = nullptr,
    },
};

std::string format_address(const uint8_t* address) {
    char text[18] = {0};
    std::snprintf(text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X", address[0],
                  address[1], address[2], address[3], address[4], address[5]);
    return std::string(text);
}

void start_advertising() {
    // Un paquete de publicidad clasica solo admite 31 bytes: el nombre
    // completo no cabe junto al UUID del servicio, asi que el nombre va en la
    // respuesta de escaneo.
    struct ble_hs_adv_fields fields{};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.tx_pwr_lvl_is_present = 1;
    fields.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;

    // El UUID del servicio va en la publicidad: asi el movil encuentra el
    // ESP32 con el filtro de Web Bluetooth.
    fields.uuids128 = &g_service_uuid;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;

    int result = ble_gap_adv_set_fields(&fields);
    if (result != 0) {
        ESP_LOGE(tag, "Unable to set the advertisement fields: %d", result);
        return;
    }

    const char* name = ble_svc_gap_device_name();
    if (name != nullptr && name[0] != '\0') {
        struct ble_hs_adv_fields response{};
        response.name = reinterpret_cast<const uint8_t*>(name);
        response.name_len = static_cast<uint8_t>(std::strlen(name));
        response.name_is_complete = 1;

        result = ble_gap_adv_rsp_set_fields(&response);
        if (result != 0) {
            ESP_LOGE(tag, "Unable to set the scan response fields: %d", result);
            return;
        }
    }

    struct ble_gap_adv_params parameters{};
    parameters.conn_mode = BLE_GAP_CONN_MODE_UND;
    parameters.disc_mode = BLE_GAP_DISC_MODE_GEN;

    result = ble_gap_adv_start(g_own_address_type, nullptr, BLE_HS_FOREVER, &parameters,
                               gap_event_callback, nullptr);
    if (result != 0) {
        ESP_LOGE(tag, "Unable to start advertising: %d", result);
        if (g_instance != nullptr) {
            g_instance->on_advertising_started();
        }
        return;
    }

    ESP_LOGI(tag, "Advertising as '%s'", name == nullptr ? "" : name);
    if (g_instance != nullptr) {
        g_instance->on_advertising_started();
    }
}

void reset_callback(int reason) {
    ESP_LOGW(tag, "The Bluetooth host was reset (reason %d)", reason);
    if (g_instance != nullptr) {
        g_instance->on_host_reset();
    }
}

void sync_callback() {
    // La direccion publica del chip: el ESP32 no usa direcciones privadas.
    const int result = ble_hs_util_ensure_addr(0);
    if (result != 0) {
        ESP_LOGE(tag, "Unable to ensure the identity address: %d", result);
        return;
    }

    if (ble_hs_id_infer_auto(0, &g_own_address_type) != 0) {
        ESP_LOGE(tag, "Unable to infer the address type");
        return;
    }

    start_advertising();
}

void register_callback(struct ble_gatt_register_ctxt* context, void* argument) {
    (void)argument;
    if (context->op == BLE_GATT_REGISTER_OP_CHR) {
        ESP_LOGD(tag, "Registered the characteristic %u", context->chr.def_handle);
    }
}

int gap_event_callback(struct ble_gap_event* event, void* argument) {
    (void)argument;
    BluetoothService* service = g_instance;

    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT: {
            if (event->connect.status != 0) {
                ESP_LOGW(tag, "The connection failed: %d", event->connect.status);
                start_advertising();
                return 0;
            }

            struct ble_gap_conn_desc descriptor{};
            std::string peer_address;
            if (ble_gap_conn_find(event->connect.conn_handle, &descriptor) == 0) {
                peer_address = format_address(descriptor.peer_id_addr.val);
            }

            ESP_LOGI(tag, "A device connected: %s", peer_address.c_str());
            if (service != nullptr) {
                service->on_connected(event->connect.conn_handle, peer_address);
            }
            return 0;
        }

        case BLE_GAP_EVENT_DISCONNECT: {
            ESP_LOGI(tag, "The device disconnected (reason %d)", event->disconnect.reason);
            if (service != nullptr) {
                service->on_disconnected();
            }
            // El movil puede volver a conectarse: se reanuda la publicidad.
            start_advertising();
            return 0;
        }

        case BLE_GAP_EVENT_SUBSCRIBE: {
            if (event->subscribe.attr_handle == g_command_handle &&
                event->subscribe.cur_notify) {
                ESP_LOGI(tag, "The device subscribed to the notifications");
            }
            return 0;
        }

        case BLE_GAP_EVENT_MTU: {
            if (service != nullptr) {
                service->on_mtu_updated(event->mtu.value);
            }
            return 0;
        }

        case BLE_GAP_EVENT_ADV_COMPLETE: {
            // Se vuelve a anunciar para que el movil pueda conectarse otra vez.
            start_advertising();
            return 0;
        }

        default:
            return 0;
    }
}

void host_task_entry(void* argument) {
    (void)argument;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

int access_callback(uint16_t connection_handle, uint16_t attribute_handle,
                    struct ble_gatt_access_ctxt* context, void* argument) {
    (void)argument;
    BluetoothService* service = g_instance;
    if (service == nullptr) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    switch (context->op) {
        case BLE_GATT_ACCESS_OP_READ_CHR: {
            std::string value;
            if (attribute_handle == g_status_handle) {
                value = service->status_json();
            } else if (attribute_handle == g_file_list_handle) {
                value = service->file_list_json();
            } else {
                return BLE_ATT_ERR_UNLIKELY;
            }
            const int result =
                os_mbuf_append(context->om, value.data(), static_cast<uint16_t>(value.size()));
            return result == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }

        case BLE_GATT_ACCESS_OP_WRITE_CHR: {
            char buffer[kMaximumBlockBytes] = {0};
            uint16_t length = 0;
            const int result = ble_hs_mbuf_to_flat(context->om, buffer, sizeof(buffer), &length);
            if (result != 0) {
                ESP_LOGW(tag, "Unable to read the BLE write: %d", result);
                return BLE_ATT_ERR_UNLIKELY;
            }

            if (attribute_handle == g_command_handle) {
                service->handle_command(connection_handle, buffer, length);
                return 0;
            }
            if (attribute_handle == g_files_handle) {
                service->handle_file_chunk(buffer, length);
                return 0;
            }
            return BLE_ATT_ERR_UNLIKELY;
        }

        default:
            return BLE_ATT_ERR_UNLIKELY;
    }
}

}  // namespace
#endif  // BLUETOOTH_ENABLED

BluetoothService::BluetoothService(FileSystemService& storage) : storage_(storage) {
    status_.state = BluetoothState::Disabled;
    status_.enabled = false;
    status_.device_name = config::bluetooth_device_name;
    status_.maximum_chunk_bytes = kDefaultChunkBytes;
}

const char* BluetoothService::service_uuid() noexcept {
    return kServiceUuid;
}

esp_err_t BluetoothService::start() {
#if BLUETOOTH_ENABLED
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (status_.state == BluetoothState::Advertising ||
            status_.state == BluetoothState::Connected) {
            return ESP_ERR_INVALID_STATE;
        }
        status_.state = BluetoothState::Starting;
        status_.enabled = true;
        status_.last_error.clear();
    }

    const int init_result = nimble_port_init();
    if (init_result != 0) {
        ESP_LOGE(tag, "Unable to initialize NimBLE: %d", init_result);
        std::lock_guard<std::mutex> lock(mutex_);
        status_.state = BluetoothState::Error;
        status_.last_error = "nimble_init_failed";
        return ESP_FAIL;
    }

    ble_hs_cfg.reset_cb = reset_callback;
    ble_hs_cfg.sync_cb = sync_callback;
    ble_hs_cfg.gatts_register_cb = register_callback;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set(config::bluetooth_device_name);

    // Los recursos del servicio (entradas, atributos y CCCD) se reservan
    // antes de registrarlo: si no, la pila no tiene sitio y el registro
    // falla con ENOMEM al arrancar el host.
    const int count_result = ble_gatts_count_cfg(g_services);
    if (count_result != 0) {
        ESP_LOGE(tag, "Unable to reserve the GATT resources: %d", count_result);
        std::lock_guard<std::mutex> lock(mutex_);
        status_.state = BluetoothState::Error;
        status_.last_error = "gatt_resources_failed";
        return ESP_FAIL;
    }

    const int services_result = ble_gatts_add_svcs(g_services);
    if (services_result != 0) {
        ESP_LOGE(tag, "Unable to register the GATT service: %d", services_result);
        std::lock_guard<std::mutex> lock(mutex_);
        status_.state = BluetoothState::Error;
        status_.last_error = "gatt_registration_failed";
        return ESP_FAIL;
    }

    g_instance = this;
    nimble_port_freertos_init(host_task_entry);

    ESP_LOGI(tag, "Bluetooth service started as '%s' (service %s)",
             config::bluetooth_device_name, kServiceUuid);
    return ESP_OK;
#else
    std::lock_guard<std::mutex> lock(mutex_);
    status_.state = BluetoothState::Disabled;
    status_.enabled = false;
    ESP_LOGI(tag, "BLUETOOTH_ENABLED is off; the Bluetooth service stays closed");
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t BluetoothService::stop() {
#if BLUETOOTH_ENABLED
    if (g_instance != this) {
        return ESP_OK;
    }
    ble_gap_adv_stop();
    const int result = nimble_port_stop();
    g_instance = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.state = BluetoothState::Disabled;
        status_.enabled = false;
        status_.advertising = false;
        status_.connected = false;
        status_.maximum_chunk_bytes = kDefaultChunkBytes;
    }
    if (result != 0) {
        return ESP_FAIL;
    }
    return ESP_OK;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

BluetoothStatus BluetoothService::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

std::string BluetoothService::status_json() const {
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return "{}";
    }

    const BluetoothStatus current = status();
    cJSON_AddBoolToObject(root.get(), "enabled", current.enabled);
    cJSON_AddStringToObject(root.get(), "state", state_name(current.state));
    cJSON_AddBoolToObject(root.get(), "advertising", current.advertising);
    cJSON_AddBoolToObject(root.get(), "connected", current.connected);
    cJSON_AddStringToObject(root.get(), "device_name", current.device_name.c_str());
    cJSON_AddStringToObject(root.get(), "peer_name", current.peer_name.c_str());
    cJSON_AddStringToObject(root.get(), "peer_address", current.peer_address.c_str());
    cJSON_AddNumberToObject(root.get(), "files_received",
                            static_cast<double>(current.files_received));
    cJSON_AddNumberToObject(root.get(), "bytes_received",
                            static_cast<double>(current.bytes_received));
    cJSON_AddNumberToObject(root.get(), "maximum_chunk_bytes",
                            static_cast<double>(current.maximum_chunk_bytes));
    cJSON_AddStringToObject(root.get(), "service_uuid", kServiceUuid);
    if (!current.last_error.empty()) {
        cJSON_AddStringToObject(root.get(), "last_error", current.last_error.c_str());
    }

    const std::string files = file_list_json();
    JsonPointer parsed = parse(files);
    if (parsed) {
        cJSON_AddItemToObject(root.get(), "files", parsed.release());
    }

    return serialize(root.get());
}

std::string BluetoothService::file_list_json() const {
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return "{}";
    }

    std::vector<FileInfo> entries;
    cJSON* array = cJSON_AddArrayToObject(root.get(), "files");
    if (storage_.list_directory(kIncomingDirectory, entries) == ESP_OK) {
        for (const FileInfo& entry : entries) {
            if (entry.directory) {
                continue;
            }
            cJSON* item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "name", entry.name.c_str());
            cJSON_AddNumberToObject(item, "size", static_cast<double>(entry.size));
            cJSON_AddItemToArray(array, item);
        }
    }
    return serialize(root.get());
}

void BluetoothService::refresh_counters() {
    std::vector<FileInfo> entries;
    std::size_t files = 0;
    std::size_t bytes = 0;
    if (storage_.list_directory(kIncomingDirectory, entries) == ESP_OK) {
        for (const FileInfo& entry : entries) {
            if (entry.directory) {
                continue;
            }
            ++files;
            bytes += entry.size;
        }
    }

    std::lock_guard<std::mutex> lock(mutex_);
    status_.files_received = files;
    status_.bytes_received = bytes;
}

void BluetoothService::on_host_reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    status_.state = BluetoothState::Starting;
    status_.advertising = false;
    status_.connected = false;
    connected_ = false;
}

void BluetoothService::on_advertising_started() {
    std::lock_guard<std::mutex> lock(mutex_);
    status_.advertising = true;
    if (status_.state != BluetoothState::Connected) {
        status_.state = BluetoothState::Advertising;
    }
}

void BluetoothService::on_connected(std::uint16_t connection_handle,
                                    const std::string& peer_address) {
    std::lock_guard<std::mutex> lock(mutex_);
    connection_handle_ = connection_handle;
    connected_ = true;
    status_.connected = true;
    status_.advertising = false;
    status_.peer_address = peer_address;
    status_.state = BluetoothState::Connected;
}

void BluetoothService::on_disconnected() {
    // Una transferencia a medias se descarta: si no, el temporal quedaria
    // abierto para siempre y la siguiente conexion lo tomaria por una
    // transferencia en curso. La limpieza va con el almacenamiento bloqueado.
    if (transfer_active_) {
        const auto storage_guard = storage_.lock();
        upload_ = TemporaryUpload{};
        transfer_active_ = false;
        upload_name_.clear();
        upload_expected_ = 0;
        upload_received_ = 0;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    connected_ = false;
    status_.connected = false;
    status_.peer_address.clear();
    status_.peer_name.clear();
    status_.state = BluetoothState::Advertising;
}

void BluetoothService::on_mtu_updated(std::uint16_t mtu) {
    std::lock_guard<std::mutex> lock(mutex_);
    status_.maximum_chunk_bytes = mtu > 3 ? mtu - 3 : kDefaultChunkBytes;
}

#if BLUETOOTH_ENABLED
void BluetoothService::notify_json(std::uint16_t connection_handle,
                                   std::uint16_t attribute_handle, const std::string& json) {
    if (connection_handle == BLE_HS_CONN_HANDLE_NONE) {
        return;
    }

    struct os_mbuf* buffer = os_msys_get_pkthdr(json.size(), 0);
    if (buffer == nullptr) {
        ESP_LOGW(tag, "Unable to allocate the notification buffer");
        return;
    }
    if (os_mbuf_append(buffer, json.data(), json.size()) != 0) {
        os_mbuf_free_chain(buffer);
        return;
    }

    const int result = ble_gatts_notify_custom(connection_handle, attribute_handle, buffer);
    if (result != 0) {
        ESP_LOGW(tag, "Unable to send the notification: %d", result);
    }
}

bool BluetoothService::begin_transfer(const char* payload, std::size_t length) {
    JsonPointer root(cJSON_ParseWithLength(payload, length), &cJSON_Delete);
    if (!root || !cJSON_IsObject(root.get())) {
        return false;
    }

    const cJSON* name_item = cJSON_GetObjectItemCaseSensitive(root.get(), "name");
    if (!cJSON_IsString(name_item) || name_item->valuestring == nullptr) {
        return false;
    }
    const std::string name(name_item->valuestring);
    if (!FileSystemService::is_valid_filename(name)) {
        return false;
    }

    std::size_t expected = 0;
    const cJSON* size_item = cJSON_GetObjectItemCaseSensitive(root.get(), "size");
    if (cJSON_IsNumber(size_item)) {
        const double value = size_item->valuedouble;
        if (value < 0 || value > static_cast<double>(kMaximumFileBytes)) {
            return false;
        }
        expected = static_cast<std::size_t>(value);
    }

    const std::string path = FileSystemService::join_path(kIncomingDirectory, name);
    const esp_err_t result = storage_.begin_upload(path, upload_);
    if (result != ESP_OK) {
        ESP_LOGW(tag, "Unable to prepare the file '%s': %s", name.c_str(),
                 esp_err_to_name(result));
        return false;
    }

    upload_name_ = name;
    upload_expected_ = expected;
    upload_received_ = 0;
    transfer_active_ = true;
    ESP_LOGI(tag, "Receiving the file '%s' (%u bytes)", name.c_str(),
             static_cast<unsigned>(expected));
    return true;
}

void BluetoothService::handle_file_chunk(const char* payload, std::size_t length) {
    if (!transfer_active_) {
        if (length == 0) {
            // La transferencia ya se habia cerrado al recibir todos los bytes:
            // el bloque de cierre se ignora.
            return;
        }
        // El primer bloque es la cabecera del fichero.
        if (!begin_transfer(payload, length)) {
            ESP_LOGW(tag, "Invalid file header over Bluetooth");
        }
        return;
    }

    if (length == 0) {
        // Un bloque vacio cierra la transferencia.
        finish_transfer();
        return;
    }

    // Cada escritura va con el almacenamiento bloqueado: LittleFS no admite
    // que dos tareas lo usen a la vez.
    const auto storage_guard = storage_.lock();
    if (upload_received_ + length > kMaximumFileBytes) {
        ESP_LOGW(tag, "The file exceeds the maximum size over Bluetooth");
        upload_ = TemporaryUpload{};
        transfer_active_ = false;
        upload_name_.clear();
        return;
    }
    const esp_err_t result = upload_.write(payload, length);
    if (result != ESP_OK) {
        ESP_LOGW(tag, "Unable to write the received file: %s", esp_err_to_name(result));
        upload_ = TemporaryUpload{};
        transfer_active_ = false;
        upload_name_.clear();
        return;
    }
    upload_received_ += length;

    if (upload_expected_ > 0 && upload_received_ >= upload_expected_) {
        finish_transfer();
    }
}

void BluetoothService::finish_transfer() {
    if (!transfer_active_) {
        return;
    }

    const auto storage_guard = storage_.lock();
    const esp_err_t result = upload_.commit();
    const std::string name = upload_name_;
    const std::size_t size = upload_received_;
    transfer_active_ = false;
    upload_name_.clear();
    upload_expected_ = 0;
    upload_received_ = 0;

    if (result != ESP_OK) {
        ESP_LOGW(tag, "Unable to save the received file: %s", esp_err_to_name(result));
        upload_ = TemporaryUpload{};
        return;
    }

    ESP_LOGI(tag, "The file '%s' was received (%u bytes)", name.c_str(),
             static_cast<unsigned>(size));
    refresh_counters();
}

void BluetoothService::handle_command(std::uint16_t connection_handle, const char* payload,
                                      std::size_t length) {
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    JsonPointer request(cJSON_ParseWithLength(payload, length), &cJSON_Delete);
    if (!request || !cJSON_IsObject(request.get())) {
        cJSON_AddBoolToObject(root.get(), "ok", false);
        cJSON_AddStringToObject(root.get(), "error", "invalid_json");
        notify_json(connection_handle, g_command_handle, serialize(root.get()));
        return;
    }

    const cJSON* action_item = cJSON_GetObjectItemCaseSensitive(request.get(), "action");
    const std::string action = cJSON_IsString(action_item) && action_item->valuestring != nullptr
                                   ? action_item->valuestring
                                   : std::string();

    if (action == "hello") {
        const cJSON* name_item = cJSON_GetObjectItemCaseSensitive(request.get(), "name");
        const std::string peer_name =
            cJSON_IsString(name_item) && name_item->valuestring != nullptr
                ? name_item->valuestring
                : std::string();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            status_.peer_name = peer_name;
        }
        cJSON_AddBoolToObject(root.get(), "ok", true);
        cJSON_AddStringToObject(root.get(), "action", "hello");
        cJSON_AddStringToObject(root.get(), "device", config::bluetooth_device_name);
    } else if (action == "ping") {
        cJSON_AddBoolToObject(root.get(), "ok", true);
        cJSON_AddStringToObject(root.get(), "action", "ping");
    } else if (action == "status") {
        cJSON_AddBoolToObject(root.get(), "ok", true);
        cJSON_AddStringToObject(root.get(), "action", "status");
        const std::string status = status_json();
        JsonPointer parsed = parse(status);
        if (parsed) {
            cJSON_AddItemToObject(root.get(), "status", parsed.release());
        }
    } else if (action == "list") {
        cJSON_AddBoolToObject(root.get(), "ok", true);
        cJSON_AddStringToObject(root.get(), "action", "list");
        const std::string files = file_list_json();
        JsonPointer parsed = parse(files);
        if (parsed) {
            cJSON_AddItemToObject(root.get(), "files", parsed.release());
        }
    } else {
        cJSON_AddBoolToObject(root.get(), "ok", false);
        cJSON_AddStringToObject(root.get(), "error", "unknown_action");
    }

    notify_json(connection_handle, g_command_handle, serialize(root.get()));
}
#endif  // BLUETOOTH_ENABLED

}  // namespace esp_admin::bluetooth
