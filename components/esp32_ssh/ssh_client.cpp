/* Cliente SSH de uso acotado para el tunel inverso de Pinggy. */

#include "ssh_client.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <netdb.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "ssh_transport.h"

namespace {

constexpr char tag[] = "ssh-client";
constexpr uint32_t session_window_size = 8192;
// La conexion local es loopback: si el servidor HTTP no acepta en 2 s, no va a
// aceptar en 15. Un tiempo corto evita que la tarea del tunel quede bloqueada
// por canal (y que mientras tanto no atienda los canales ya abiertos).
constexpr uint32_t local_connect_timeout_ms = 2000;
constexpr uint32_t forwarded_window_size = SSH_CHANNEL_BUFFER_SIZE;
constexpr uint32_t local_max_packet = SSH_CHANNEL_BUFFER_SIZE;
constexpr size_t url_line_capacity = 384;
constexpr size_t remote_command_capacity = 256;

struct url_reader {
    char line[url_line_capacity]{};
    size_t length{0};
    ssh_client_url_callback_t callback{nullptr};
    void* context{nullptr};
};

// El lector de la URL se reserva en el heap para no gastar 400 B de pila en
// un marco que llama al intercambio de claves.
struct UrlReaderDeleter {
    void operator()(url_reader* reader) const noexcept { std::free(reader); }
};

using UrlReaderPointer = std::unique_ptr<url_reader, UrlReaderDeleter>;

uint32_t read_uint32(const uint8_t* data) {
    return (static_cast<uint32_t>(data[0]) << 24) |
           (static_cast<uint32_t>(data[1]) << 16) |
           (static_cast<uint32_t>(data[2]) << 8) | static_cast<uint32_t>(data[3]);
}

bool append_uint32(uint8_t* buffer, size_t capacity, size_t* offset, uint32_t value) {
    return ssh_write_uint32(buffer, capacity, offset, value);
}

bool append_bool(uint8_t* buffer, size_t capacity, size_t* offset, bool value) {
    if (buffer == nullptr || offset == nullptr || *offset >= capacity) {
        return false;
    }
    buffer[(*offset)++] = value ? 1 : 0;
    return true;
}

bool append_text(uint8_t* buffer, size_t capacity, size_t* offset, const char* text) {
    if (text == nullptr) {
        text = "";
    }
    return ssh_write_string(buffer, capacity, offset, text, strlen(text));
}

bool has_stop_been_requested(const ssh_client_config_t* config) {
    return config->stop_requested != nullptr && *config->stop_requested;
}

esp_err_t wait_for_socket(int socket, bool write, uint32_t timeout_ms) {
    fd_set descriptors;
    FD_ZERO(&descriptors);
    FD_SET(socket, &descriptors);

    timeval timeout{};
    timeout.tv_sec = static_cast<time_t>(timeout_ms / 1000);
    timeout.tv_usec = static_cast<suseconds_t>((timeout_ms % 1000) * 1000);

    const int result = select(socket + 1, write ? nullptr : &descriptors,
                              write ? &descriptors : nullptr, nullptr, &timeout);
    if (result > 0) {
        return ESP_OK;
    }
    if (result == 0) {
        return ESP_ERR_TIMEOUT;
    }
    if (errno == EINTR) {
        return ESP_ERR_TIMEOUT;
    }
    ESP_LOGW(tag, "Socket select failed: errno=%d", errno);
    return ESP_FAIL;
}

int connect_with_timeout(const char* host, uint16_t port, uint32_t timeout_ms) {
    if (host == nullptr || host[0] == '\0' || port == 0) {
        return -1;
    }

    char service[6];
    snprintf(service, sizeof(service), "%u", static_cast<unsigned>(port));
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    addrinfo* addresses = nullptr;
    const int lookup = getaddrinfo(host, service, &hints, &addresses);
    if (lookup != 0) {
        ESP_LOGW(tag, "DNS lookup failed for %s: %d", host, lookup);
        return -1;
    }

    int connected_socket = -1;
    for (addrinfo* address = addresses; address != nullptr; address = address->ai_next) {
        const int socket = ::socket(address->ai_family, address->ai_socktype,
                                    address->ai_protocol);
        if (socket < 0) {
            continue;
        }

        const int original_flags = fcntl(socket, F_GETFL, 0);
        if (original_flags < 0 || fcntl(socket, F_SETFL, original_flags | O_NONBLOCK) < 0) {
            close(socket);
            continue;
        }

        int result = ::connect(socket, address->ai_addr, address->ai_addrlen);
        if (result < 0 && errno == EINPROGRESS &&
            wait_for_socket(socket, true, timeout_ms) == ESP_OK) {
            int socket_error = 0;
            socklen_t error_size = sizeof(socket_error);
            if (getsockopt(socket, SOL_SOCKET, SO_ERROR, &socket_error, &error_size) == 0 &&
                socket_error == 0) {
                result = 0;
            } else {
                errno = socket_error;
            }
        }

        if (result == 0 && fcntl(socket, F_SETFL, original_flags) == 0) {
            connected_socket = socket;
            break;
        }
        close(socket);
    }
    freeaddrinfo(addresses);

    if (connected_socket < 0) {
        ESP_LOGW(tag, "Unable to connect to %s:%u: errno=%d", host,
                 static_cast<unsigned>(port), errno);
        return -1;
    }

    // Sin Nagle: el protocolo escribe paquetes SSH pequenos (~1 KB) y, con
    // Nagle activo, cada uno espera el ACK del anterior: el tunel se queda en
    // un paquete por RTT (~8 KB/s medidos) y las respuestas grandes se atascan.
    const int no_delay = 1;
    setsockopt(connected_socket, IPPROTO_TCP, TCP_NODELAY, &no_delay, sizeof(no_delay));

    timeval timeout{};
    timeout.tv_sec = static_cast<time_t>(timeout_ms / 1000);
    timeout.tv_usec = static_cast<suseconds_t>((timeout_ms % 1000) * 1000);
    setsockopt(connected_socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(connected_socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    return connected_socket;
}

esp_err_t receive_next(ssh_transport_t* transport, uint8_t** message, size_t* length) {
    while (true) {
        const esp_err_t result = ssh_transport_receive(transport, message, length);
        if (result != ESP_OK) {
            return result;
        }
        if (*length == 0) {
            continue;
        }
        if ((*message)[0] == SSH_MSG_DISCONNECT) {
            ESP_LOGW(tag, "The SSH server sent DISCONNECT");
            return ESP_ERR_INVALID_STATE;
        }
        return ESP_OK;
    }
}

esp_err_t request_userauth_service(ssh_transport_t* transport) {
    uint8_t message[64];
    size_t offset = 0;
    message[offset++] = SSH_MSG_SERVICE_REQUEST;
    if (!append_text(message, sizeof(message), &offset, "ssh-userauth")) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t result = ssh_transport_send(transport, message, offset);
    if (result != ESP_OK) {
        return result;
    }

    uint8_t* response = nullptr;
    size_t response_length = 0;
    result = receive_next(transport, &response, &response_length);
    if (result != ESP_OK) {
        return result;
    }
    const uint8_t* service = nullptr;
    size_t service_length = 0;
    offset = 1;
    if (response[0] != SSH_MSG_SERVICE_ACCEPT ||
        !ssh_read_string(response, response_length, &offset, &service, &service_length) ||
        service_length != sizeof("ssh-userauth") - 1 ||
        memcmp(service, "ssh-userauth", service_length) != 0) {
        ESP_LOGW(tag, "The SSH server did not accept ssh-userauth");
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

esp_err_t authenticate_password(ssh_transport_t* transport,
                                 const ssh_client_config_t* config) {
    uint8_t message[512];
    size_t offset = 0;
    message[offset++] = SSH_MSG_USERAUTH_REQUEST;
    if (!append_text(message, sizeof(message), &offset, config->user) ||
        !append_text(message, sizeof(message), &offset, "ssh-connection") ||
        !append_text(message, sizeof(message), &offset, "password") ||
        !append_bool(message, sizeof(message), &offset, false) ||
        !append_text(message, sizeof(message), &offset, config->password)) {
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t result = ssh_transport_send(transport, message, offset);
    if (result != ESP_OK) {
        return result;
    }

    while (true) {
        uint8_t* response = nullptr;
        size_t response_length = 0;
        result = receive_next(transport, &response, &response_length);
        if (result != ESP_OK) {
            return result;
        }
        if (response[0] == SSH_MSG_USERAUTH_SUCCESS) {
            ESP_LOGI(tag, "SSH password authentication succeeded");
            return ESP_OK;
        }
        if (response[0] == SSH_MSG_USERAUTH_BANNER) {
            continue;
        }
        if (response[0] == SSH_MSG_USERAUTH_FAILURE) {
            ESP_LOGE(tag, "SSH password authentication was rejected");
            return ESP_ERR_INVALID_STATE;
        }
        ESP_LOGD(tag, "Ignoring SSH message %u during authentication", response[0]);
    }
}

esp_err_t request_remote_forward(ssh_transport_t* transport, uint16_t* assigned_port) {
    uint8_t message[64];
    size_t offset = 0;
    message[offset++] = SSH_MSG_GLOBAL_REQUEST;
    // Direccion de enlace: "localhost", igual que el cliente OpenSSH oficial
    // con "-R0:localhost:8080" (channels.c: channel_rfwd_bind_host() devuelve
    // "localhost" cuando no se indica direccion de enlace). Con la cadena
    // vacia el servidor la interpretaria como 0.0.0.0 y el puerto reenviado
    // quedaria accesible tambien desde fuera del tunnel, saltandose la
    // autenticacion que aplica pinggy en su capa HTTP.
    if (!append_text(message, sizeof(message), &offset, "tcpip-forward") ||
        !append_bool(message, sizeof(message), &offset, true) ||
        !append_text(message, sizeof(message), &offset, "localhost") ||
        !append_uint32(message, sizeof(message), &offset, 0)) {
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t result = ssh_transport_send(transport, message, offset);
    if (result != ESP_OK) {
        return result;
    }

    uint8_t* response = nullptr;
    size_t response_length = 0;
    result = receive_next(transport, &response, &response_length);
    if (result != ESP_OK) {
        return result;
    }
    if (response[0] == SSH_MSG_REQUEST_FAILURE) {
        ESP_LOGE(tag, "Pinggy rejected tcpip-forward");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (response[0] != SSH_MSG_REQUEST_SUCCESS) {
        ESP_LOGE(tag, "Unexpected response to tcpip-forward: %u", response[0]);
        return ESP_ERR_INVALID_STATE;
    }

    if (response_length < 5) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    const uint32_t port = read_uint32(response + 1);
    if (port == 0 || port > UINT16_MAX) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    *assigned_port = static_cast<uint16_t>(port);
    return ESP_OK;
}

ssh_channel_t* find_channel(ssh_transport_t* transport, uint32_t local_id) {
    for (ssh_channel_t& channel : transport->channels) {
        if (channel.active && channel.local_id == local_id) {
            return &channel;
        }
    }
    return nullptr;
}

ssh_channel_t* allocate_channel(ssh_transport_t* transport, ssh_channel_kind_t kind) {
    for (ssh_channel_t& channel : transport->channels) {
        if (!channel.active) {
            memset(&channel, 0, sizeof(channel));
            channel.local_id = transport->next_local_channel_id++;
            channel.remote_id = UINT32_MAX;
            channel.kind = kind;
            channel.socket = -1;
            channel.active = true;
            return &channel;
        }
    }
    return nullptr;
}

esp_err_t open_session_channel(ssh_transport_t* transport, ssh_channel_t** session) {
    ssh_channel_t* channel = allocate_channel(transport, SSH_CHANNEL_KIND_SESSION);
    if (channel == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    channel->local_window = session_window_size;

    uint8_t message[64];
    size_t offset = 0;
    message[offset++] = SSH_MSG_CHANNEL_OPEN;
    if (!append_text(message, sizeof(message), &offset, "session") ||
        !append_uint32(message, sizeof(message), &offset, channel->local_id) ||
        !append_uint32(message, sizeof(message), &offset, channel->local_window) ||
        !append_uint32(message, sizeof(message), &offset, local_max_packet)) {
        channel->active = false;
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t result = ssh_transport_send(transport, message, offset);
    if (result != ESP_OK) {
        channel->active = false;
        return result;
    }

    uint8_t* response = nullptr;
    size_t response_length = 0;
    while (true) {
        result = receive_next(transport, &response, &response_length);
        if (result != ESP_OK) {
            channel->active = false;
            return result;
        }
        if (response[0] == SSH_MSG_CHANNEL_OPEN_FAILURE) {
            channel->active = false;
            ESP_LOGE(tag, "Pinggy rejected the session channel");
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (response[0] == SSH_MSG_CHANNEL_OPEN_CONFIRMATION && response_length >= 17 &&
            read_uint32(response + 1) == channel->local_id) {
            channel->remote_id = read_uint32(response + 5);
            channel->remote_window = read_uint32(response + 9);
            channel->remote_max_packet = read_uint32(response + 13);
            if (channel->remote_max_packet == 0) {
                channel->active = false;
                return ESP_ERR_INVALID_RESPONSE;
            }
            break;
        }
    }
    *session = channel;
    return ESP_OK;
}

void notify_url(url_reader* reader) {
    reader->line[reader->length] = '\0';
    const char* url = strstr(reader->line, "https://");
    if (url != nullptr) {
        char public_url[url_line_capacity]{};
        size_t length = 0;
        while (url[length] != '\0' && url[length] != ' ' && url[length] != '\t' &&
               length + 1 < sizeof(public_url)) {
            public_url[length] = url[length];
            ++length;
        }
        public_url[length] = '\0';
        if (length > sizeof("https://") - 1 && reader->callback != nullptr) {
            reader->callback(public_url, reader->context);
        }
    }
    reader->length = 0;
}

void consume_url_data(url_reader* reader, const uint8_t* data, size_t length) {
    for (size_t index = 0; index < length; ++index) {
        const char character = static_cast<char>(data[index]);
        if (character == '\n') {
            notify_url(reader);
            continue;
        }
        if (character == '\r' || character == '\0') {
            continue;
        }
        if (reader->length + 1 >= sizeof(reader->line)) {
            reader->length = 0;
        }
        reader->line[reader->length++] = character;
    }
}

esp_err_t send_channel_window_adjust(ssh_transport_t* transport,
                                     ssh_channel_t* channel, uint32_t amount) {
    if (amount == 0 || amount > UINT32_MAX - channel->local_window) {
        return amount == 0 ? ESP_OK : ESP_ERR_INVALID_SIZE;
    }
    uint8_t message[9];
    size_t offset = 0;
    message[offset++] = SSH_MSG_CHANNEL_WINDOW_ADJUST;
    if (!append_uint32(message, sizeof(message), &offset, channel->remote_id) ||
        !append_uint32(message, sizeof(message), &offset, amount)) {
        return ESP_ERR_INVALID_SIZE;
    }
    const esp_err_t result = ssh_transport_send(transport, message, offset);
    if (result == ESP_OK) {
        channel->local_window += amount;
    }
    return result;
}

esp_err_t send_channel_data(ssh_transport_t* transport, ssh_channel_t* channel,
                            const uint8_t* data, size_t length) {
    if (length == 0 || length > SSH_CHANNEL_BUFFER_SIZE ||
        length > channel->remote_window || length > channel->remote_max_packet) {
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t message[SSH_CHANNEL_BUFFER_SIZE + 16];
    size_t offset = 0;
    message[offset++] = SSH_MSG_CHANNEL_DATA;
    if (!append_uint32(message, sizeof(message), &offset, channel->remote_id) ||
        !ssh_write_string(message, sizeof(message), &offset, data, length)) {
        return ESP_ERR_INVALID_SIZE;
    }
    const int64_t started = esp_timer_get_time();
    const esp_err_t result = ssh_transport_send(transport, message, offset);
    transport->send_wait_us += static_cast<uint64_t>(esp_timer_get_time() - started);
    if (result == ESP_OK) {
        channel->remote_window -= static_cast<uint32_t>(length);
        channel->sent_bytes += static_cast<uint32_t>(length);
        transport->forwarded_sent_bytes += length;
    }
    return result;
}

esp_err_t send_channel_eof(ssh_transport_t* transport, ssh_channel_t* channel) {
    uint8_t message[5];
    size_t offset = 0;
    message[offset++] = SSH_MSG_CHANNEL_EOF;
    if (!append_uint32(message, sizeof(message), &offset, channel->remote_id)) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ssh_transport_send(transport, message, offset);
}

esp_err_t send_channel_close(ssh_transport_t* transport, ssh_channel_t* channel) {
    uint8_t message[5];
    size_t offset = 0;
    message[offset++] = SSH_MSG_CHANNEL_CLOSE;
    if (!append_uint32(message, sizeof(message), &offset, channel->remote_id)) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ssh_transport_send(transport, message, offset);
}

void close_channel(ssh_channel_t* channel) {
    if (channel->socket >= 0) {
        shutdown(channel->socket, SHUT_RDWR);
        close(channel->socket);
        channel->socket = -1;
    }
    channel->active = false;
}

// Deja en el log el estado con el que se cierra un canal reenviado: es lo que
// distingue un cierre normal de una conexion cortada a medias.
void log_closed_channel(const ssh_channel_t& channel, const char* reason) {
    ESP_LOGI(tag,
             "Channel %u closed (%s): local_eof=%d remote_eof=%d sent=%u received=%u "
             "pending=%u incoming=%u",
             static_cast<unsigned>(channel.local_id), reason, channel.local_eof ? 1 : 0,
             channel.remote_eof ? 1 : 0, static_cast<unsigned>(channel.sent_bytes),
             static_cast<unsigned>(channel.received_bytes),
             static_cast<unsigned>(channel.pending_length - channel.pending_offset),
             static_cast<unsigned>(channel.incoming_length - channel.incoming_offset));
}

uint32_t forwarded_active_channels(const ssh_transport_t* transport) {
    uint32_t active = 0;
    for (const ssh_channel_t& channel : transport->channels) {
        if (channel.active && channel.kind == SSH_CHANNEL_KIND_FORWARDED) {
            ++active;
        }
    }
    return active;
}

esp_err_t send_open_failure(ssh_transport_t* transport, uint32_t remote_id,
                            uint32_t reason, const char* description) {
    uint8_t message[192];
    size_t offset = 0;
    message[offset++] = SSH_MSG_CHANNEL_OPEN_FAILURE;
    if (!append_uint32(message, sizeof(message), &offset, remote_id) ||
        !append_uint32(message, sizeof(message), &offset, reason) ||
        !append_text(message, sizeof(message), &offset, description) ||
        !append_text(message, sizeof(message), &offset, "en")) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ssh_transport_send(transport, message, offset);
}

esp_err_t handle_forwarded_channel_open(ssh_transport_t* transport,
                                        const ssh_client_config_t* config,
                                        const uint8_t* message, size_t length) {
    size_t offset = 1;
    const uint8_t* channel_type = nullptr;
    size_t channel_type_length = 0;
    if (!ssh_read_string(message, length, &offset, &channel_type, &channel_type_length) ||
        offset + 12 > length) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    const uint32_t remote_id = read_uint32(message + offset);
    offset += 4;
    const uint32_t remote_window = read_uint32(message + offset);
    offset += 4;
    const uint32_t remote_max_packet = read_uint32(message + offset);
    offset += 4;

    const bool forwarded_tcp = channel_type_length == sizeof("forwarded-tcpip") - 1 &&
                               memcmp(channel_type, "forwarded-tcpip", channel_type_length) == 0;
    const uint8_t* ignored_string = nullptr;
    size_t ignored_length = 0;
    if (!forwarded_tcp || remote_max_packet == 0 ||
        !ssh_read_string(message, length, &offset, &ignored_string, &ignored_length) ||
        offset + 4 > length) {
        return send_open_failure(transport, remote_id, 1, "Unsupported channel type");
    }
    offset += 4;  // connected port
    if (!ssh_read_string(message, length, &offset, &ignored_string, &ignored_length) ||
        offset + 4 > length) {
        return send_open_failure(transport, remote_id, 2, "Malformed forwarded channel");
    }
    offset += 4;  // originator port

    ssh_channel_t* channel = allocate_channel(transport, SSH_CHANNEL_KIND_FORWARDED);
    if (channel == nullptr) {
        transport->forwarded_rejected++;
        return send_open_failure(transport, remote_id, 4, "No channel slots available");
    }
    channel->remote_id = remote_id;
    channel->remote_window = remote_window;
    channel->remote_max_packet = remote_max_packet;
    channel->local_window = forwarded_window_size;
    channel->last_progress_us = esp_timer_get_time();

    channel->socket = connect_with_timeout(
        config->local_host, config->local_port,
        std::min(config->timeout_ms, local_connect_timeout_ms));
    if (channel->socket < 0) {
        transport->forwarded_rejected++;
        if (transport->forwarded_rejected <= 3 || transport->forwarded_rejected % 100 == 0) {
            ESP_LOGW(tag, "The local HTTP server did not accept the forwarded channel (%u rejected)",
                     static_cast<unsigned>(transport->forwarded_rejected));
        }
        channel->active = false;
        return send_open_failure(transport, remote_id, 2, "Local HTTP server unavailable");
    }
    const int no_delay = 1;
    setsockopt(channel->socket, IPPROTO_TCP, TCP_NODELAY, &no_delay, sizeof(no_delay));
    const int flags = fcntl(channel->socket, F_GETFL, 0);
    if (flags < 0 || fcntl(channel->socket, F_SETFL, flags | O_NONBLOCK) < 0) {
        close_channel(channel);
        return send_open_failure(transport, remote_id, 2, "Unable to prepare local socket");
    }

    uint8_t response[17];
    offset = 0;
    response[offset++] = SSH_MSG_CHANNEL_OPEN_CONFIRMATION;
    if (!append_uint32(response, sizeof(response), &offset, remote_id) ||
        !append_uint32(response, sizeof(response), &offset, channel->local_id) ||
        !append_uint32(response, sizeof(response), &offset, channel->local_window) ||
        !append_uint32(response, sizeof(response), &offset, local_max_packet)) {
        close_channel(channel);
        return ESP_ERR_INVALID_SIZE;
    }
    const esp_err_t result = ssh_transport_send(transport, response, offset);
    if (result != ESP_OK) {
        close_channel(channel);
    } else {
        transport->forwarded_accepted++;
        const uint32_t active = forwarded_active_channels(transport);
        if (active > transport->forwarded_maximum_active) {
            transport->forwarded_maximum_active = active;
        }
        ESP_LOGI(tag, "Accepted forwarded HTTP channel %u (window %u, packet %u, %u active)",
                 static_cast<unsigned>(channel->local_id),
                 static_cast<unsigned>(channel->remote_window),
                 static_cast<unsigned>(channel->remote_max_packet),
                 static_cast<unsigned>(active));
    }
    return result;
}

esp_err_t request_session_exec(ssh_transport_t* transport, ssh_channel_t* session,
                               const char* command, url_reader* urls) {
    uint8_t message[remote_command_capacity + 64];
    size_t offset = 0;
    message[offset++] = SSH_MSG_CHANNEL_REQUEST;
    if (!append_uint32(message, sizeof(message), &offset, session->remote_id) ||
        !append_text(message, sizeof(message), &offset, "exec") ||
        !append_bool(message, sizeof(message), &offset, true) ||
        !append_text(message, sizeof(message), &offset, command)) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t result = ssh_transport_send(transport, message, offset);
    if (result != ESP_OK) {
        return result;
    }

    while (true) {
        uint8_t* response = nullptr;
        size_t response_length = 0;
        result = receive_next(transport, &response, &response_length);
        if (result != ESP_OK) {
            return result;
        }
        if ((response[0] == SSH_MSG_CHANNEL_SUCCESS ||
             response[0] == SSH_MSG_CHANNEL_FAILURE) &&
            response_length >= 5 && read_uint32(response + 1) == session->local_id) {
            if (response[0] == SSH_MSG_CHANNEL_FAILURE) {
                ESP_LOGE(tag, "Pinggy rejected the tunnel command");
                return ESP_ERR_NOT_SUPPORTED;
            }
            return ESP_OK;
        }
        if (response[0] == SSH_MSG_CHANNEL_DATA && response_length >= 9 &&
            read_uint32(response + 1) == session->local_id) {
            size_t data_offset = 5;
            const uint8_t* data = nullptr;
            size_t data_length = 0;
            if (ssh_read_string(response, response_length, &data_offset, &data, &data_length)) {
                if (data_length > session->local_window) {
                    return ESP_ERR_INVALID_RESPONSE;
                }
                consume_url_data(urls, data, data_length);
                session->local_window -= static_cast<uint32_t>(data_length);
                result = send_channel_window_adjust(transport, session,
                                                     static_cast<uint32_t>(data_length));
                if (result != ESP_OK) {
                    return result;
                }
            }
        }
    }
}

esp_err_t handle_channel_data(ssh_transport_t* transport, url_reader* urls,
                              const uint8_t* message, size_t length, bool extended) {
    size_t offset = 1;
    if (offset + (extended ? 8 : 4) > length) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    const uint32_t local_id = read_uint32(message + offset);
    offset += 4;
    if (extended) {
        offset += 4;  // data type code (stderr is not used by the forwarding client)
    }
    const uint8_t* data = nullptr;
    size_t data_length = 0;
    if (!ssh_read_string(message, length, &offset, &data, &data_length)) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    ssh_channel_t* channel = find_channel(transport, local_id);
    if (channel == nullptr) {
        // El servidor puede seguir enviando datos de un canal que ya cerramos
        // (el socket HTTP local colgó primero). Descartarlos es lo correcto: no
        // queda nada que reenviar y la sesion no debe caerse por ello.
        ESP_LOGD(tag, "Descartados %u bytes de datos de un canal que ya no existe",
                 static_cast<unsigned>(data_length));
        return ESP_OK;
    }
    if (data_length > channel->local_window) {
        ESP_LOGW(tag, "Los datos superan la ventana del canal %u",
                 static_cast<unsigned>(channel->local_id));
        return ESP_ERR_INVALID_RESPONSE;
    }
    channel->local_window -= static_cast<uint32_t>(data_length);
    channel->last_progress_us = esp_timer_get_time();
    channel->received_bytes += static_cast<uint32_t>(data_length);

    if (channel->kind == SSH_CHANNEL_KIND_SESSION) {
        consume_url_data(urls, data, data_length);
        return send_channel_window_adjust(transport, channel,
                                          static_cast<uint32_t>(data_length));
    }

    // El socket local puede no aceptar el bloque anterior (send devuelve
    // EAGAIN) mientras el servidor sigue enviando: los datos nuevos se
    // acumulan detras de los pendientes. La ventana del canal limita el total
    // sin reenviar al tamano del buffer, asi que tras compactar siempre cabe.
    if (channel->incoming_offset > 0) {
        const size_t remaining = channel->incoming_length - channel->incoming_offset;
        if (remaining > 0) {
            memmove(channel->incoming, channel->incoming + channel->incoming_offset,
                    remaining);
        }
        channel->incoming_length = remaining;
        channel->incoming_offset = 0;
    }
    if (data_length > sizeof(channel->incoming) - channel->incoming_length) {
        ESP_LOGW(tag, "Forwarded channel receive buffer is full");
        return ESP_ERR_INVALID_SIZE;
    }
    if (data_length > 0) {
        memcpy(channel->incoming + channel->incoming_length, data, data_length);
    }
    channel->incoming_length += data_length;
    return ESP_OK;
}

esp_err_t handle_window_adjust(ssh_transport_t* transport, const uint8_t* message,
                               size_t length) {
    if (length < 9) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    ssh_channel_t* channel = find_channel(transport, read_uint32(message + 1));
    const uint32_t amount = read_uint32(message + 5);
    if (channel == nullptr) {
        // Credito de ventana para un canal ya cerrado: no hay nada que actualizar.
        return ESP_OK;
    }
    if (amount > UINT32_MAX - channel->remote_window) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    channel->remote_window += amount;
    channel->last_progress_us = esp_timer_get_time();
    channel->stall_reported = false;
    return ESP_OK;
}

esp_err_t handle_channel_eof(ssh_transport_t* transport, const uint8_t* message,
                             size_t length) {
    if (length < 5) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    ssh_channel_t* channel = find_channel(transport, read_uint32(message + 1));
    if (channel == nullptr) {
        return ESP_OK;
    }
    channel->remote_eof = true;
    return ESP_OK;
}

esp_err_t handle_channel_close(ssh_transport_t* transport, const uint8_t* message,
                               size_t length) {
    if (length < 5) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    ssh_channel_t* channel = find_channel(transport, read_uint32(message + 1));
    if (channel == nullptr) {
        return ESP_OK;
    }
    esp_err_t result = ESP_OK;
    if (!channel->close_sent && channel->remote_id != UINT32_MAX) {
        result = send_channel_close(transport, channel);
    }
    log_closed_channel(*channel, "server close");
    close_channel(channel);
    return result;
}

esp_err_t reject_global_request(ssh_transport_t* transport, const uint8_t* message,
                                size_t length) {
    const uint8_t* request_name = nullptr;
    size_t request_name_length = 0;
    size_t offset = 1;
    if (!ssh_read_string(message, length, &offset, &request_name, &request_name_length) ||
        offset >= length) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    (void)request_name;
    (void)request_name_length;
    const uint8_t want_reply = message[offset];
    if (want_reply == 0) {
        return ESP_OK;
    }
    const uint8_t response[] = {SSH_MSG_REQUEST_FAILURE};
    return ssh_transport_send(transport, response, sizeof(response));
}

esp_err_t reject_channel_request(ssh_transport_t* transport, const uint8_t* message,
                                 size_t length) {
    if (length < 6) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    const uint32_t recipient = read_uint32(message + 1);
    const uint8_t* request_name = nullptr;
    size_t request_name_length = 0;
    size_t offset = 5;
    if (!ssh_read_string(message, length, &offset, &request_name, &request_name_length) ||
        offset >= length) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    (void)request_name;
    (void)request_name_length;
    const uint8_t want_reply = message[offset];
    if (want_reply == 0) {
        return ESP_OK;
    }
    ssh_channel_t* channel = find_channel(transport, recipient);
    if (channel == nullptr) {
        // Peticion de un canal que ya se cerro (el servidor puede seguir
        // mandando mensajes suyos): no hay a quien contestar y la sesion no
        // debe caerse por ello.
        return ESP_OK;
    }
    uint8_t response[5];
    response[0] = SSH_MSG_CHANNEL_FAILURE;
    size_t response_offset = 1;
    if (!append_uint32(response, sizeof(response), &response_offset, channel->remote_id)) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ssh_transport_send(transport, response, response_offset);
}

esp_err_t process_ssh_message(ssh_transport_t* transport,
                              const ssh_client_config_t* config, url_reader* urls,
                              uint8_t* message, size_t length) {
    if (length == 0) {
        return ESP_OK;
    }
    switch (message[0]) {
        case SSH_MSG_CHANNEL_OPEN:
            return handle_forwarded_channel_open(transport, config, message, length);
        case SSH_MSG_CHANNEL_DATA:
            return handle_channel_data(transport, urls, message, length, false);
        case SSH_MSG_CHANNEL_EXTENDED_DATA:
            return handle_channel_data(transport, urls, message, length, true);
        case SSH_MSG_CHANNEL_WINDOW_ADJUST:
            return handle_window_adjust(transport, message, length);
        case SSH_MSG_CHANNEL_EOF:
            return handle_channel_eof(transport, message, length);
        case SSH_MSG_CHANNEL_CLOSE:
            return handle_channel_close(transport, message, length);
        case SSH_MSG_CHANNEL_REQUEST:
            return reject_channel_request(transport, message, length);
        case SSH_MSG_GLOBAL_REQUEST:
            return reject_global_request(transport, message, length);
        case SSH_MSG_DISCONNECT:
            return ESP_ERR_INVALID_STATE;
        case SSH_MSG_KEXINIT:
            ESP_LOGW(tag, "Server initiated SSH rekey; reconnecting is required");
            return ESP_ERR_NOT_SUPPORTED;
        default:
            ESP_LOGD(tag, "Ignoring SSH message %u", message[0]);
            return ESP_OK;
    }
}

esp_err_t request_close_if_needed(ssh_transport_t* transport, ssh_channel_t* channel) {
    if (channel->remote_id == UINT32_MAX || channel->close_sent) {
        return ESP_OK;
    }
    const esp_err_t result = send_channel_close(transport, channel);
    if (result == ESP_OK) {
        channel->close_sent = true;
    }
    return result;
}

esp_err_t run_forwarding_loop(ssh_transport_t* transport,
                              const ssh_client_config_t* config, url_reader* urls) {
    // Resumen periodico de canales: una linea cada 30 s en vez de una por
    // canal. Una rafaga de aperturas saturaba el UART (y el propio log
    // retrasaba la tarea del tunel); solo se escribe si algo ha cambiado.
    constexpr int64_t summary_period_us = 10LL * 1000 * 1000;
    // Un canal que no mueve datos en un minuto esta muerto: el servidor HTTP
    // local ya lo habria cerrado o el cliente del otro lado ya no existe.
    constexpr int64_t channel_idle_timeout_us = 60LL * 1000 * 1000;
    int64_t last_summary_us = esp_timer_get_time();
    uint32_t summarized_accepted = 0;
    uint32_t summarized_rejected = 0;

    while (!has_stop_been_requested(config)) {
        transport->loop_iterations++;
        const int64_t now_us = esp_timer_get_time();
        const uint32_t active_now = forwarded_active_channels(transport);
        if (config->stats != nullptr) {
            ssh_client_stats_t& stats = *config->stats;
            stats.accepted = transport->forwarded_accepted;
            stats.rejected = transport->forwarded_rejected;
            stats.active = active_now;
            stats.maximum_active = transport->forwarded_maximum_active;
            stats.active_remote_closed = 0;
            stats.active_local_closed = 0;
            stats.active_both_closed = 0;
            stats.active_open = 0;
            for (const ssh_channel_t& channel : transport->channels) {
                if (!channel.active || channel.kind != SSH_CHANNEL_KIND_FORWARDED) {
                    continue;
                }
                if (channel.local_eof && channel.remote_eof) {
                    stats.active_both_closed++;
                } else if (channel.local_eof) {
                    stats.active_local_closed++;
                } else if (channel.remote_eof) {
                    stats.active_remote_closed++;
                } else {
                    stats.active_open++;
                }
            }
        }
        if (now_us - last_summary_us >= summary_period_us &&
            (transport->forwarded_accepted != summarized_accepted ||
             transport->forwarded_rejected != summarized_rejected || active_now > 0)) {
            last_summary_us = now_us;
            summarized_accepted = transport->forwarded_accepted;
            summarized_rejected = transport->forwarded_rejected;
            ESP_LOGI(tag,
                     "Forwarded channels: accepted=%u rejected=%u active=%u max_active=%u "
                     "loops=%u timeouts=%u send_wait=%u ms receive_wait=%u ms sent=%u bytes "
                     "heap=%u",
                     static_cast<unsigned>(transport->forwarded_accepted),
                     static_cast<unsigned>(transport->forwarded_rejected),
                     static_cast<unsigned>(active_now),
                     static_cast<unsigned>(transport->forwarded_maximum_active),
                     static_cast<unsigned>(transport->loop_iterations),
                     static_cast<unsigned>(transport->select_timeouts),
                     static_cast<unsigned>(transport->send_wait_us / 1000),
                     static_cast<unsigned>(transport->receive_wait_us / 1000),
                     static_cast<unsigned>(transport->forwarded_sent_bytes),
                     static_cast<unsigned>(esp_get_free_heap_size()));
        }

        fd_set read_set;
        fd_set write_set;
        FD_ZERO(&read_set);
        FD_ZERO(&write_set);
        FD_SET(transport->socket, &read_set);
        int maximum_socket = transport->socket;

        for (ssh_channel_t& channel : transport->channels) {
            if (!channel.active || channel.kind != SSH_CHANNEL_KIND_FORWARDED ||
                channel.socket < 0) {
                continue;
            }
            if (!channel.local_eof && channel.pending_length == channel.pending_offset &&
                channel.remote_window > 0 && channel.remote_max_packet > 0) {
                FD_SET(channel.socket, &read_set);
            }
            if (channel.incoming_offset < channel.incoming_length) {
                FD_SET(channel.socket, &write_set);
            }
            if (channel.socket > maximum_socket) {
                maximum_socket = channel.socket;
            }
        }

        timeval wait{};
        wait.tv_sec = 0;
        wait.tv_usec = 250000;
        const int ready = select(maximum_socket + 1, &read_set, &write_set, nullptr, &wait);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            ESP_LOGW(tag, "Forwarding select failed: errno=%d", errno);
            return ESP_FAIL;
        }
        if (ready == 0) {
            transport->select_timeouts++;
            continue;
        }

        if (FD_ISSET(transport->socket, &read_set)) {
            uint8_t* message = nullptr;
            size_t length = 0;
            const int64_t receive_started = esp_timer_get_time();
            const esp_err_t received = ssh_transport_receive(transport, &message, &length);
            transport->receive_wait_us +=
                static_cast<uint64_t>(esp_timer_get_time() - receive_started);
            if (received == ESP_ERR_TIMEOUT) {
                continue;
            }
            if (received != ESP_OK) {
                return received;
            }
            const esp_err_t handled = process_ssh_message(transport, config, urls,
                                                          message, length);
            if (handled != ESP_OK) {
                return handled;
            }
        }

        for (ssh_channel_t& channel : transport->channels) {
            if (!channel.active || channel.kind != SSH_CHANNEL_KIND_FORWARDED ||
                channel.socket < 0) {
                continue;
            }

            // Diagnostico: la respuesta no avanza porque el servidor no ha
            // abierto ventana. Se avisa una vez por atasco, no en cada vuelta.
            if (channel.pending_offset < channel.pending_length &&
                (channel.remote_window == 0 || channel.remote_max_packet == 0) &&
                !channel.stall_reported) {
                channel.stall_reported = true;
                ESP_LOGW(tag,
                         "Channel %u stalled: remote window %u, max packet %u, %u bytes pending",
                         static_cast<unsigned>(channel.local_id),
                         static_cast<unsigned>(channel.remote_window),
                         static_cast<unsigned>(channel.remote_max_packet),
                         static_cast<unsigned>(channel.pending_length - channel.pending_offset));
            }

            if (FD_ISSET(channel.socket, &write_set) &&
                channel.incoming_offset < channel.incoming_length) {
                const size_t remaining = channel.incoming_length - channel.incoming_offset;
                const ssize_t sent = send(channel.socket,
                                          channel.incoming + channel.incoming_offset,
                                          remaining, 0);
                if (sent > 0) {
                    channel.last_progress_us = now_us;
                    channel.incoming_offset += static_cast<size_t>(sent);
                    const esp_err_t adjusted = send_channel_window_adjust(
                        transport, &channel, static_cast<uint32_t>(sent));
                    if (adjusted != ESP_OK) {
                        return adjusted;
                    }
                    if (channel.incoming_offset == channel.incoming_length) {
                        channel.incoming_offset = 0;
                        channel.incoming_length = 0;
                    }
                } else if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
                           errno != EINTR) {
                    ESP_LOGW(tag, "Local HTTP socket write failed: errno=%d", errno);
                    log_closed_channel(channel, "local write error");
                    const esp_err_t closed = request_close_if_needed(transport, &channel);
                    close_channel(&channel);
                    if (closed != ESP_OK) {
                        return closed;
                    }
                    continue;
                }
            }

            if (channel.remote_eof && !channel.remote_eof_forwarded &&
                channel.incoming_length == 0) {
                shutdown(channel.socket, SHUT_WR);
                channel.remote_eof_forwarded = true;
            }

            if (FD_ISSET(channel.socket, &read_set) && !channel.local_eof &&
                channel.pending_length == channel.pending_offset) {
                const size_t amount = static_cast<size_t>(std::min<uint32_t>(
                    SSH_CHANNEL_BUFFER_SIZE,
                    std::min(channel.remote_window, channel.remote_max_packet)));
                if (amount == 0) {
                    // La ventana se agoto: sin credito no se puede leer nada.
                    continue;
                }
                const ssize_t received = recv(channel.socket, channel.pending, amount, 0);
                if (received > 0) {
                    channel.last_progress_us = now_us;
                    channel.pending_offset = 0;
                    channel.pending_length = static_cast<size_t>(received);
                } else if (received == 0) {
                    channel.local_eof = true;
                    const esp_err_t eof_result = send_channel_eof(transport, &channel);
                    if (eof_result != ESP_OK) {
                        return eof_result;
                    }
                } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    ESP_LOGW(tag, "Local HTTP socket read failed: errno=%d", errno);
                    log_closed_channel(channel, "local read error");
                    const esp_err_t closed = request_close_if_needed(transport, &channel);
                    close_channel(&channel);
                    if (closed != ESP_OK) {
                        return closed;
                    }
                    continue;
                }
            }

            while (channel.active && channel.pending_offset < channel.pending_length &&
                   channel.remote_window > 0 && channel.remote_max_packet > 0) {
                const size_t remaining = channel.pending_length - channel.pending_offset;
                const size_t chunk = static_cast<size_t>(std::min<uint32_t>(
                    static_cast<uint32_t>(remaining),
                    std::min(channel.remote_window, channel.remote_max_packet)));
                const esp_err_t sent = send_channel_data(transport, &channel,
                                                         channel.pending + channel.pending_offset,
                                                         chunk);
                if (sent != ESP_OK) {
                    return sent;
                }
                channel.last_progress_us = now_us;
                channel.pending_offset += chunk;
            }
            if (channel.pending_offset == channel.pending_length) {
                channel.pending_offset = 0;
                channel.pending_length = 0;
            }

            // El cierre lo decide el lado local: si el servidor HTTP ya cerro
            // su socket y no queda respuesta por enviar, el canal ha
            // terminado aunque el servidor SSH no haya mandado su CLOSE.
            // Esperar a los dos lados dejaba canales colgados para siempre (y
            // con ellos el hueco y el socket del servidor HTTP). El id local
            // no se reutiliza: los mensajes tardios del servidor para este
            // canal se descartan sin confundirse con el siguiente.
            const bool finished = channel.local_eof && channel.pending_length == 0;
            // Red de seguridad: un canal parado durante un minuto (por
            // ejemplo una conexion keep-alive ya muerta) ocupa un hueco que
            // necesitan las conexiones nuevas.
            const bool stalled = now_us - channel.last_progress_us >= channel_idle_timeout_us;
            if (channel.active && (finished || stalled)) {
                log_closed_channel(channel, finished ? "local finished" : "idle timeout");
                const esp_err_t closed = request_close_if_needed(transport, &channel);
                close_channel(&channel);
                if (closed != ESP_OK) {
                    return closed;
                }
            }
        }
    }
    return ESP_OK;
}

bool valid_protected_command(const char* command) {
    if (command == nullptr || strncmp(command, "b:", 2) != 0) {
        return false;
    }
    const char* separator = strchr(command + 2, ':');
    if (separator == nullptr || separator == command + 2 || separator[1] == '\0' ||
        strchr(separator + 1, ':') != nullptr || strlen(command) >= remote_command_capacity) {
        return false;
    }
    for (const unsigned char* character =
             reinterpret_cast<const unsigned char*>(command);
         *character != '\0'; ++character) {
        if (*character < 0x20 || *character == 0x7f) {
            return false;
        }
    }
    return true;
}

}  // namespace

extern "C" {

esp_err_t ssh_client_run(const ssh_client_config_t* config,
                         ssh_client_url_callback_t on_url, void* context) {
    if (config == nullptr || config->host == nullptr || config->host[0] == '\0' ||
        config->user == nullptr || config->user[0] == '\0' ||
        config->local_host == nullptr || config->local_port == 0 ||
        config->timeout_ms == 0 || config->host_key_fingerprint == nullptr ||
        config->host_key_fingerprint[0] == '\0' ||
        !valid_protected_command(config->remote_command)) {
        ESP_LOGE(tag, "Tunnel configuration is incomplete or lacks Basic authentication");
        return ESP_ERR_INVALID_ARG;
    }

    const int socket = connect_with_timeout(config->host, config->port, config->timeout_ms);
    if (socket < 0) {
        return ESP_FAIL;
    }

    auto* transport = static_cast<ssh_transport_t*>(calloc(1, sizeof(ssh_transport_t)));
    if (transport == nullptr) {
        close(socket);
        return ESP_ERR_NO_MEM;
    }

    esp_err_t result = ssh_transport_init(transport, socket);
    uint16_t assigned_port = 0;
    ssh_channel_t* session = nullptr;
    // El lector de la URL vive en el heap: en la pila ocupaba 400 B de un
    // marco que ya de por si es grande (llama al intercambio de claves).
    UrlReaderPointer urls(static_cast<url_reader*>(calloc(1, sizeof(url_reader))));
    if (!urls) {
        ssh_transport_free(transport);
        free(transport);
        close(socket);
        return ESP_ERR_NO_MEM;
    }
    urls->callback = on_url;
    urls->context = context;

    if (result == ESP_OK) {
        result = ssh_transport_key_exchange(transport, config->host,
                                           config->host_key_fingerprint,
                                           nullptr, 0);
    }
    if (result == ESP_OK) {
        result = request_userauth_service(transport);
    }
    if (result == ESP_OK) {
        result = authenticate_password(transport, config);
    }
    if (result == ESP_OK) {
        result = request_remote_forward(transport, &assigned_port);
    }
    if (result == ESP_OK) {
        ESP_LOGI(tag, "Pinggy assigned remote TCP port %u",
                 static_cast<unsigned>(assigned_port));
        result = open_session_channel(transport, &session);
    }
    if (result == ESP_OK) {
        result = request_session_exec(transport, session, config->remote_command, urls.get());
    }
    if (result == ESP_OK) {
        ESP_LOGI(tag, "Reverse tunnel is active");
        result = run_forwarding_loop(transport, config, urls.get());
    }

    if (urls->length > 0) {
        notify_url(urls.get());
    }
    for (ssh_channel_t& channel : transport->channels) {
        if (channel.active) {
            if (channel.remote_id != UINT32_MAX && !channel.close_sent) {
                send_channel_close(transport, &channel);
            }
            close_channel(&channel);
        }
    }
    ssh_transport_free(transport);
    free(transport);
    shutdown(socket, SHUT_RDWR);
    close(socket);

    if (result != ESP_OK && !has_stop_been_requested(config)) {
        ESP_LOGW(tag, "SSH tunnel stopped: %s", esp_err_to_name(result));
    }
    return result;
}

}  // extern "C"
