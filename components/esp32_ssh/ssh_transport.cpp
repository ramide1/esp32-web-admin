/*
 * Capa de transporte SSH (RFC 4253): version, empaquetado, cifrado y MAC.
 *
 * Los mensajes de control (IGNORE, DEBUG, EXT_INFO, UNIMPLEMENTED) se
 * descartan automaticamente; el resto se devuelve al cliente.
 */

#include "ssh_transport.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_random.h"
#include "ssh_crypto.h"

namespace {

constexpr char tag[] = "ssh-transport";

// Bloque del cifrado AES: el paquete completo debe ser multiplo.
constexpr size_t cipher_block_size = 16;
constexpr size_t plain_block_size = 8;
constexpr size_t minimum_packet_size = 16;
constexpr size_t mac_length = SSH_MAC_KEY_SIZE;
constexpr size_t maximum_packet_size = SSH_MAX_PACKET_SIZE;

esp_err_t write_all(int socket, const uint8_t* buffer, size_t length) {
    size_t sent = 0;
    while (sent < length) {
        const ssize_t count = send(socket, buffer + sent, length - sent, 0);
        if (count > 0) {
            sent += static_cast<size_t>(count);
            continue;
        }
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            ESP_LOGW(tag, "Timeout while writing to the server");
            return ESP_ERR_TIMEOUT;
        }
        ESP_LOGW(tag, "Write error: errno=%d", errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}

// Compacta el buffer de lectura y completa los bytes que faltan.
esp_err_t fill_buffer(ssh_transport_t* transport, size_t needed) {
    if (transport->read_position > 0) {
        const size_t remaining = transport->read_length - transport->read_position;
        if (remaining > 0) {
            memmove(transport->read_buffer, transport->read_buffer + transport->read_position,
                    remaining);
        }
        transport->read_length = remaining;
        transport->read_position = 0;
    }

    while (transport->read_length < needed) {
        if (transport->read_length == SSH_READ_BUFFER_SIZE) {
            ESP_LOGE(tag, "The read buffer is full");
            return ESP_ERR_NO_MEM;
        }
        const ssize_t count =
            recv(transport->socket, transport->read_buffer + transport->read_length,
                 SSH_READ_BUFFER_SIZE - transport->read_length, 0);
        if (count > 0) {
            transport->read_length += static_cast<size_t>(count);
            continue;
        }
        if (count == 0) {
            ESP_LOGW(tag, "The server closed the connection");
            return ESP_ERR_INVALID_STATE;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            ESP_LOGW(tag, "Timeout while reading from the server");
            return ESP_ERR_TIMEOUT;
        }
        ESP_LOGW(tag, "Read error: errno=%d", errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}

uint32_t read_uint32(const uint8_t* buffer) {
    return (static_cast<uint32_t>(buffer[0]) << 24) | (static_cast<uint32_t>(buffer[1]) << 16) |
           (static_cast<uint32_t>(buffer[2]) << 8) | static_cast<uint32_t>(buffer[3]);
}

}  // namespace

extern "C" {

esp_err_t ssh_transport_init(ssh_transport_t* transport, int socket) {
    if (transport == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(transport, 0, sizeof(*transport));
    transport->socket = socket;
    transport->cipher_key_in = 0;
    transport->cipher_key_out = 0;
    transport->mac_key_in = 0;
    transport->mac_key_out = 0;
    transport->host_key = 0;

    transport->read_buffer = static_cast<uint8_t*>(malloc(SSH_READ_BUFFER_SIZE));
    transport->write_buffer = static_cast<uint8_t*>(malloc(SSH_WRITE_BUFFER_SIZE));
    if (transport->read_buffer == nullptr || transport->write_buffer == nullptr) {
        ssh_transport_free(transport);
        return ESP_ERR_NO_MEM;
    }

    transport->cipher_in = psa_cipher_operation_init();
    transport->cipher_out = psa_cipher_operation_init();

    for (auto& channel : transport->channels) {
        channel.socket = -1;
    }
    transport->next_local_channel_id = 0;

    return ssh_crypto_init();
}

void ssh_transport_free(ssh_transport_t* transport) {
    if (transport == nullptr) {
        return;
    }

    psa_cipher_abort(&transport->cipher_in);
    psa_cipher_abort(&transport->cipher_out);
    transport->cipher_ready = false;
    if (transport->mac_key_in != 0) {
        psa_destroy_key(transport->mac_key_in);
        transport->mac_key_in = 0;
    }
    if (transport->mac_key_out != 0) {
        psa_destroy_key(transport->mac_key_out);
        transport->mac_key_out = 0;
    }
    transport->mac_ready = false;
    if (transport->host_key_ready) {
        psa_destroy_key(transport->host_key);
        transport->host_key_ready = false;
    }
    if (transport->cipher_key_in != 0) {
        psa_destroy_key(transport->cipher_key_in);
        transport->cipher_key_in = 0;
    }
    if (transport->cipher_key_out != 0) {
        psa_destroy_key(transport->cipher_key_out);
        transport->cipher_key_out = 0;
    }

    free(transport->read_buffer);
    free(transport->write_buffer);
    transport->read_buffer = nullptr;
    transport->write_buffer = nullptr;
}

bool ssh_read_string(const uint8_t* payload, size_t length, size_t* offset,
                     const uint8_t** value, size_t* value_length) {
    if (payload == nullptr || offset == nullptr || value == nullptr ||
        value_length == nullptr) {
        return false;
    }
    if (*offset + 4 > length) {
        return false;
    }

    const uint32_t size = read_uint32(payload + *offset);
    *offset += 4;
    if (size > length || *offset + size > length) {
        return false;
    }

    *value = payload + *offset;
    *value_length = size;
    *offset += size;
    return true;
}

bool ssh_write_string(uint8_t* buffer, size_t capacity, size_t* offset, const void* value,
                      size_t value_length) {
    if (buffer == nullptr || offset == nullptr) {
        return false;
    }
    if (*offset + 4 + value_length > capacity) {
        return false;
    }

    buffer[*offset] = static_cast<uint8_t>((value_length >> 24) & 0xFF);
    buffer[*offset + 1] = static_cast<uint8_t>((value_length >> 16) & 0xFF);
    buffer[*offset + 2] = static_cast<uint8_t>((value_length >> 8) & 0xFF);
    buffer[*offset + 3] = static_cast<uint8_t>(value_length & 0xFF);
    *offset += 4;
    if (value_length > 0 && value != nullptr) {
        memcpy(buffer + *offset, value, value_length);
        *offset += value_length;
    }
    return true;
}

bool ssh_write_uint32(uint8_t* buffer, size_t capacity, size_t* offset, uint32_t value) {
    if (buffer == nullptr || offset == nullptr || *offset + 4 > capacity) {
        return false;
    }
    buffer[*offset] = static_cast<uint8_t>((value >> 24) & 0xFF);
    buffer[*offset + 1] = static_cast<uint8_t>((value >> 16) & 0xFF);
    buffer[*offset + 2] = static_cast<uint8_t>((value >> 8) & 0xFF);
    buffer[*offset + 3] = static_cast<uint8_t>(value & 0xFF);
    *offset += 4;
    return true;
}

esp_err_t ssh_transport_send(ssh_transport_t* transport, const uint8_t* payload,
                              size_t length) {
    if (transport == nullptr || payload == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    if (length == 0 || length > SSH_MAX_SEND_PAYLOAD) {
        return ESP_ERR_INVALID_SIZE;
    }

    const size_t block = transport->encrypted_out ? cipher_block_size : plain_block_size;
    const size_t fixed = 4 + 1 + length;
    size_t padding = block - (fixed % block);
    if (padding < 4) {
        padding += block;
    }
    while (fixed + padding < minimum_packet_size) {
        padding += block;
    }

    const size_t packet_length = fixed + padding - 4;
    const size_t packet_size = packet_length + 4;
    if (packet_size + (transport->encrypted_out ? mac_length : 0) >
        SSH_WRITE_BUFFER_SIZE) {
        return ESP_ERR_INVALID_SIZE;
    }

    uint8_t* buffer = transport->write_buffer;
    buffer[0] = static_cast<uint8_t>((packet_length >> 24) & 0xFF);
    buffer[1] = static_cast<uint8_t>((packet_length >> 16) & 0xFF);
    buffer[2] = static_cast<uint8_t>((packet_length >> 8) & 0xFF);
    buffer[3] = static_cast<uint8_t>(packet_length & 0xFF);
    buffer[4] = static_cast<uint8_t>(padding);
    memcpy(buffer + 5, payload, length);
    esp_fill_random(buffer + 5 + length, padding);

    size_t total = packet_size;

    if (transport->encrypted_out) {
        // El MAC se calcula sobre el paquete sin cifrar: numero de secuencia,
        // longitud, longitud del relleno, carga util y relleno.
        uint8_t mac[SSH_MAC_KEY_SIZE];
        const esp_err_t mac_result = ssh_mac_compute(transport->mac_key_out,
                                                     transport->send_sequence, buffer,
                                                     4 + packet_length, mac);
        if (mac_result != ESP_OK) {
            return mac_result;
        }

        // En SSH-2 el campo de longitud tambien viaja cifrado.
        size_t written = 0;
        const psa_status_t status =
            psa_cipher_update(&transport->cipher_out, buffer, packet_size, buffer,
                              packet_size, &written);
        if (status != PSA_SUCCESS || written != packet_size) {
            ESP_LOGE(tag, "Unable to encrypt the packet: %ld", static_cast<long>(status));
            return ESP_FAIL;
        }

        memcpy(buffer + packet_size, mac, mac_length);
        total += mac_length;
    }

    const esp_err_t result = write_all(transport->socket, buffer, total);
    if (result != ESP_OK) {
        return result;
    }
    transport->send_sequence++;
    return ESP_OK;
}

esp_err_t ssh_transport_receive(ssh_transport_t* transport, uint8_t** payload,
                                 size_t* length) {
    if (transport == nullptr || payload == nullptr || length == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    while (true) {
        if (!transport->packet_header_ready) {
            const size_t first_read = transport->encrypted_in ? cipher_block_size : 4;
            const esp_err_t result = fill_buffer(transport, first_read);
            if (result != ESP_OK) {
                return result;
            }

            uint8_t* header = transport->read_buffer + transport->read_position;
            if (transport->encrypted_in) {
                size_t written = 0;
                const psa_status_t status =
                    psa_cipher_update(&transport->cipher_in, header, cipher_block_size, header,
                                      cipher_block_size, &written);
                if (status != PSA_SUCCESS || written != cipher_block_size) {
                    ESP_LOGE(tag, "Unable to decrypt the packet header: %ld",
                             static_cast<long>(status));
                    return ESP_FAIL;
                }
            }

            const size_t packet_length = read_uint32(header);
            const size_t packet_size = packet_length + 4;
            if (packet_length < 8 || packet_length > maximum_packet_size ||
                packet_size < minimum_packet_size ||
                (transport->encrypted_in && packet_size % cipher_block_size != 0) ||
                (!transport->encrypted_in && packet_size % plain_block_size != 0)) {
                ESP_LOGE(tag, "Invalid packet length: %u",
                         static_cast<unsigned>(packet_length));
                return ESP_ERR_INVALID_SIZE;
            }

            const size_t expected_mac = transport->encrypted_in ? mac_length : 0;
            transport->packet_total = packet_size + expected_mac;
            transport->packet_header_ready = true;
        }

        const size_t packet_total = transport->packet_total;
        if (transport->read_length - transport->read_position < packet_total) {
            const esp_err_t result = fill_buffer(transport, packet_total);
            if (result != ESP_OK) {
                // La cabecera descifrada se conserva: la proxima llamada
                // completa el paquete en vez de descifrarla otra vez.
                return result;
            }
        }

        transport->packet_header_ready = false;

        // El tamano se recupera del total guardado: en la reanudacion ya no
        // estan las variables locales que lo leyeron de la cabecera.
        const size_t packet_size =
            packet_total - (transport->encrypted_in ? mac_length : 0);
        const size_t packet_length = packet_size - 4;

        uint8_t* packet = transport->read_buffer + transport->read_position;
        transport->read_position += packet_total;

        if (transport->encrypted_in) {
            size_t written = 0;
            const psa_status_t status =
                psa_cipher_update(&transport->cipher_in, packet + cipher_block_size,
                                  packet_size - cipher_block_size,
                                  packet + cipher_block_size,
                                  packet_size - cipher_block_size, &written);
            if (status != PSA_SUCCESS || written != packet_size - cipher_block_size) {
                ESP_LOGE(tag, "Unable to decrypt the packet: %ld", static_cast<long>(status));
                return ESP_FAIL;
            }

            // El MAC cubre el paquete completo ya descifrado, incluida la longitud.
            const esp_err_t mac_result =
                ssh_mac_verify(transport->mac_key_in, transport->receive_sequence, packet,
                               packet_size, packet + packet_size);
            if (mac_result != ESP_OK) {
                return mac_result;
            }
        }

        const size_t padding_length = packet[4];
        if (padding_length + 1 > packet_length) {
            ESP_LOGE(tag, "Invalid padding length: %u", static_cast<unsigned>(padding_length));
            return ESP_ERR_INVALID_SIZE;
        }
        const size_t body_length = packet_length - padding_length - 1;

        transport->receive_sequence++;

        if (body_length == 0) {
            continue;
        }

        const uint8_t message = packet[5];
        if (message == SSH_MSG_IGNORE || message == SSH_MSG_DEBUG ||
            message == SSH_MSG_EXT_INFO || message == SSH_MSG_UNIMPLEMENTED) {
            continue;
        }

        *payload = packet + 5;
        *length = body_length;
        return ESP_OK;
    }
}

}  // extern "C"
