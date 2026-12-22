/*
 * Intercambio de claves SSH: negociacion de algoritmos, ECDH sobre NIST
 * P-256, verificacion de la clave del servidor y derivacion de las claves de
 * sesion.
 *
 * La criptografia usa la API PSA Crypto de mbedtls 4.x.
 */

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>

#include "esp_log.h"
#include "esp_random.h"
#include "ssh_crypto.h"
#include "ssh_rsa.h"
#include "ssh_transport.h"

namespace {

constexpr char tag[] = "ssh-kex";

constexpr const char* client_version = "SSH-2.0-esp32-admin";
constexpr const char* kex_algorithm = "ecdh-sha2-nistp256";
constexpr const char* host_key_algorithm = "rsa-sha2-256";
constexpr const char* cipher_algorithm = "aes128-ctr";
constexpr const char* mac_algorithm = "hmac-sha2-256";
constexpr const char* compression_algorithm = "none";

constexpr size_t kexinit_capacity = 512;
constexpr size_t version_capacity = 96;

// Numero de listas de algoritmos de un KEXINIT.
constexpr size_t algorithm_list_count = 10;

struct algorithm_lists {
    const uint8_t* lists[algorithm_list_count]{};
    size_t lengths[algorithm_list_count]{};
};

// Buffer grande en el heap. El marco de pila de
// "ssh_transport_key_exchange" llegaba a 5,7 KB con los buffers de la clave
// del servidor en la pila, y eso desbordaba la pila de la tarea del tunel:
// el intercambio de claves nunca llegaba a completarse en el ESP32.
class HeapBuffer {
public:
    explicit HeapBuffer(size_t size)
        : data_(static_cast<uint8_t*>(calloc(1, size))) {}

    ~HeapBuffer() { free(data_); }

    HeapBuffer(const HeapBuffer&) = delete;
    HeapBuffer& operator=(const HeapBuffer&) = delete;

    uint8_t* data() const noexcept { return data_; }
    explicit operator bool() const noexcept { return data_ != nullptr; }

private:
    uint8_t* data_;
};

// Intercambio de versiones: se anuncia la version del cliente y se lee la del
// servidor (puede venir precedida de varias lineas informativas).
esp_err_t exchange_versions(ssh_transport_t* transport, char* server_version,
                             size_t server_version_size) {
    const char banner[] = "SSH-2.0-esp32-admin\r\n";
    const ssize_t sent = send(transport->socket, banner, sizeof(banner) - 1, 0);
    if (sent != static_cast<ssize_t>(sizeof(banner) - 1)) {
        ESP_LOGW(tag, "Unable to send the client banner");
        return ESP_FAIL;
    }

    char line[128];
    size_t length = 0;
    while (length < sizeof(line) - 1) {
        const ssize_t count = recv(transport->socket, line + length, 1, 0);
        if (count == 1) {
            if (line[length] == '\n') {
                line[length] = '\0';
                if (length > 0 && line[length - 1] == '\r') {
                    line[length - 1] = '\0';
                }
                if (strncmp(line, "SSH-", 4) == 0) {
                    if (strlen(line) + 1 > server_version_size) {
                        ESP_LOGW(tag, "The server version string is too long");
                        return ESP_ERR_INVALID_SIZE;
                    }
                    strcpy(server_version, line);
                    ESP_LOGI(tag, "Server version: %s", server_version);
                    return ESP_OK;
                }
                ESP_LOGD(tag, "Banner: %s", line);
                length = 0;
                continue;
            }
            ++length;
            continue;
        }
        if (count == 0) {
            ESP_LOGW(tag, "The server closed the connection during the version exchange");
            return ESP_ERR_INVALID_STATE;
        }
        if (errno == EINTR) {
            continue;
        }
        ESP_LOGW(tag, "Unable to read the server banner");
        return ESP_FAIL;
    }

    ESP_LOGW(tag, "The server did not send a version string");
    return ESP_ERR_INVALID_SIZE;
}

// Construye el KEXINIT del cliente.
bool build_kexinit(uint8_t* buffer, size_t capacity, size_t* length) {
    size_t offset = 0;
    if (capacity < 1 + 16) {
        return false;
    }

    buffer[offset] = SSH_MSG_KEXINIT;
    ++offset;
    esp_fill_random(buffer + offset, 16);
    offset += 16;

    struct entry {
        const char* name;
    };
    const entry entries[] = {
        {kex_algorithm},
        {host_key_algorithm},
        {cipher_algorithm},
        {cipher_algorithm},
        {mac_algorithm},
        {mac_algorithm},
        {compression_algorithm},
        {compression_algorithm},
        {"",},
        {"",},
    };

    for (const entry& item : entries) {
        const size_t name_length = strlen(item.name);
        if (!ssh_write_string(buffer, capacity, &offset, item.name, name_length)) {
            return false;
        }
    }

    // first_kex_packet_follows y el campo reservado.
    if (offset + 5 > capacity) {
        return false;
    }
    buffer[offset] = 0;
    ++offset;
    if (!ssh_write_uint32(buffer, capacity, &offset, 0)) {
        return false;
    }

    *length = offset;
    return true;
}

// Separa las diez listas de algoritmos del KEXINIT.
bool parse_algorithm_lists(const uint8_t* payload, size_t length, algorithm_lists* lists) {
    size_t offset = 1 + 16;  // tipo de mensaje y cookie
    for (size_t index = 0; index < algorithm_list_count; ++index) {
        if (!ssh_read_string(payload, length, &offset, &lists->lists[index],
                             &lists->lengths[index])) {
            return false;
        }
    }
    return offset + 5 == length;
}

// Comprueba que una lista separada por comas contiene un algoritmo.
bool list_contains(const uint8_t* list, size_t length, const char* algorithm) {
    const size_t algorithm_length = strlen(algorithm);
    size_t start = 0;
    while (start < length) {
        size_t end = start;
        while (end < length && list[end] != ',') {
            ++end;
        }
        if (end - start == algorithm_length &&
            memcmp(list + start, algorithm, algorithm_length) == 0) {
            return true;
        }
        start = end + 1;
    }
    return false;
}

// Anade un bloque con prefijo de longitud al hash del intercambio.
bool hash_update_string(psa_hash_operation_t* operation, const uint8_t* value,
                         size_t length) {
    const uint8_t header[4] = {
        static_cast<uint8_t>((length >> 24) & 0xFF),
        static_cast<uint8_t>((length >> 16) & 0xFF),
        static_cast<uint8_t>((length >> 8) & 0xFF),
        static_cast<uint8_t>(length & 0xFF),
    };
    if (psa_hash_update(operation, header, sizeof(header)) != PSA_SUCCESS) {
        return false;
    }
    if (length > 0 && psa_hash_update(operation, value, length) != PSA_SUCCESS) {
        return false;
    }
    return true;
}

// Deriva una clave de sesion: HASH(K || H || letra || session_id).
bool derive_key(const uint8_t* k_mpint, size_t k_mpint_length, const uint8_t* hash,
                char letter, const uint8_t* session_id, uint8_t* output,
                size_t output_size) {
    if (output == nullptr || output_size == 0 || output_size > SSH_HASH_SIZE) {
        return false;
    }

    psa_hash_operation_t operation = PSA_HASH_OPERATION_INIT;
    psa_status_t status = psa_hash_setup(&operation, PSA_ALG_SHA_256);
    if (status == PSA_SUCCESS) {
        status = psa_hash_update(&operation, k_mpint, k_mpint_length);
    }
    if (status == PSA_SUCCESS) {
        status = psa_hash_update(&operation, hash, SSH_HASH_SIZE);
    }
    if (status == PSA_SUCCESS) {
        status = psa_hash_update(&operation,
                                 reinterpret_cast<const uint8_t*>(&letter), 1);
    }
    if (status == PSA_SUCCESS) {
        status = psa_hash_update(&operation, session_id, SSH_HASH_SIZE);
    }

    // El KDF produce un flujo de bytes: las claves y los IV se toman de su
    // inicio. Se calcula el digest completo en un buffer aparte porque
    // psa_hash_finish() exige un buffer del tamaño del digest.
    uint8_t material[SSH_HASH_SIZE];
    size_t material_length = sizeof(material);
    if (status == PSA_SUCCESS) {
        status = psa_hash_finish(&operation, material, sizeof(material), &material_length);
    }
    if (status != PSA_SUCCESS || material_length != SSH_HASH_SIZE) {
        return false;
    }
    memcpy(output, material, output_size);
    return true;
}

// Espera un mensaje concreto del servidor.
esp_err_t receive_message(ssh_transport_t* transport, uint8_t expected, uint8_t** payload,
                           size_t* length) {
    while (true) {
        uint8_t* message = nullptr;
        size_t message_length = 0;
        const esp_err_t result = ssh_transport_receive(transport, &message, &message_length);
        if (result != ESP_OK) {
            return result;
        }
        if (message_length == 0) {
            continue;
        }
        if (message[0] == expected) {
            *payload = message;
            *length = message_length;
            return ESP_OK;
        }
        if (message[0] == SSH_MSG_DISCONNECT) {
            ESP_LOGW(tag, "The server closed the session during the key exchange");
            return ESP_ERR_INVALID_STATE;
        }
        ESP_LOGD(tag, "Unexpected message %u during the key exchange", message[0]);
    }
}

}  // namespace

extern "C" {

esp_err_t ssh_transport_key_exchange(ssh_transport_t* transport, const char* host,
                                      const char* expected_fingerprint, char* fingerprint,
                                      size_t fingerprint_size) {
    if (transport == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    char server_version[version_capacity] = {0};
    esp_err_t result = exchange_versions(transport, server_version, sizeof(server_version));
    if (result != ESP_OK) {
        return result;
    }

    // Los buffers grandes van al heap: la pila de la tarea del tunel no
    // tiene espacio para ellos (ver "HeapBuffer").
    HeapBuffer client_kexinit_buffer(kexinit_capacity);
    HeapBuffer host_key_buffer(SSH_HOST_KEY_SIZE);
    HeapBuffer signature_blob_buffer(SSH_SIGNATURE_SIZE);
    if (!client_kexinit_buffer || !host_key_buffer || !signature_blob_buffer) {
        ESP_LOGE(tag, "Unable to reserve the key exchange buffers");
        return ESP_ERR_NO_MEM;
    }
    uint8_t* const client_kexinit = client_kexinit_buffer.data();
    uint8_t* const host_key = host_key_buffer.data();
    uint8_t* const signature_blob = signature_blob_buffer.data();

    size_t client_kexinit_length = 0;
    if (!build_kexinit(client_kexinit, kexinit_capacity, &client_kexinit_length)) {
        return ESP_ERR_INVALID_SIZE;
    }
    result = ssh_transport_send(transport, client_kexinit, client_kexinit_length);
    if (result != ESP_OK) {
        return result;
    }

    uint8_t* payload = nullptr;
    size_t payload_length = 0;
    result = receive_message(transport, SSH_MSG_KEXINIT, &payload, &payload_length);
    if (result != ESP_OK) {
        return result;
    }
    if (payload_length > sizeof(transport->server_kexinit)) {
        ESP_LOGE(tag, "The server KEXINIT is too long");
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(transport->server_kexinit, payload, payload_length);
    transport->server_kexinit_length = payload_length;

    algorithm_lists lists;
    if (!parse_algorithm_lists(transport->server_kexinit, transport->server_kexinit_length,
                               &lists)) {
        ESP_LOGE(tag, "The server KEXINIT is malformed");
        return ESP_ERR_INVALID_SIZE;
    }
    if (!list_contains(lists.lists[0], lists.lengths[0], kex_algorithm) ||
        !list_contains(lists.lists[1], lists.lengths[1], host_key_algorithm) ||
        !list_contains(lists.lists[2], lists.lengths[2], cipher_algorithm) ||
        !list_contains(lists.lists[3], lists.lengths[3], cipher_algorithm) ||
        !list_contains(lists.lists[4], lists.lengths[4], mac_algorithm) ||
        !list_contains(lists.lists[5], lists.lengths[5], mac_algorithm) ||
        !list_contains(lists.lists[6], lists.lengths[6], compression_algorithm) ||
        !list_contains(lists.lists[7], lists.lengths[7], compression_algorithm)) {
        ESP_LOGE(tag, "The server does not offer the required algorithms");
        return ESP_ERR_NOT_SUPPORTED;
    }

    // Clave efimera del cliente.
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attributes, 256);
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_DERIVE);
    psa_set_key_algorithm(&attributes, PSA_ALG_ECDH);

    psa_key_id_t ecdh_key = 0;
    psa_status_t status = psa_generate_key(&attributes, &ecdh_key);
    if (status != PSA_SUCCESS) {
        ESP_LOGE(tag, "Unable to generate the ECDH key: %ld", static_cast<long>(status));
        return ESP_FAIL;
    }

    uint8_t client_public[SSH_ECDH_PUBLIC_SIZE];
    size_t client_public_length = sizeof(client_public);
    status = psa_export_public_key(ecdh_key, client_public, sizeof(client_public),
                                    &client_public_length);
    if (status != PSA_SUCCESS || client_public_length != SSH_ECDH_PUBLIC_SIZE) {
        ESP_LOGE(tag, "Unable to export the ECDH public key: %ld", static_cast<long>(status));
        psa_destroy_key(ecdh_key);
        return ESP_FAIL;
    }

    // SSH_MSG_KEX_ECDH_INIT
    uint8_t message[SSH_ECDH_PUBLIC_SIZE + 16];
    size_t offset = 0;
    message[offset] = SSH_MSG_KEX_ECDH_INIT;
    ++offset;
    if (!ssh_write_string(message, sizeof(message), &offset, client_public,
                          client_public_length)) {
        psa_destroy_key(ecdh_key);
        return ESP_ERR_INVALID_SIZE;
    }
    result = ssh_transport_send(transport, message, offset);
    if (result != ESP_OK) {
        psa_destroy_key(ecdh_key);
        return result;
    }

    // SSH_MSG_KEX_ECDH_REPLY
    result = receive_message(transport, SSH_MSG_KEX_ECDH_REPLY, &payload, &payload_length);
    if (result != ESP_OK) {
        psa_destroy_key(ecdh_key);
        return result;
    }

    uint8_t server_public[SSH_ECDH_PUBLIC_SIZE];
    size_t host_key_length = 0;
    size_t server_public_length = 0;
    size_t signature_blob_length = 0;

    offset = 1;
    const uint8_t* value = nullptr;
    size_t value_length = 0;
    if (!ssh_read_string(payload, payload_length, &offset, &value, &value_length) ||
        value_length > SSH_HOST_KEY_SIZE) {
        psa_destroy_key(ecdh_key);
        ESP_LOGE(tag, "The host key is malformed");
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(host_key, value, value_length);
    host_key_length = value_length;

    if (!ssh_read_string(payload, payload_length, &offset, &value, &value_length) ||
        value_length != SSH_ECDH_PUBLIC_SIZE) {
        psa_destroy_key(ecdh_key);
        ESP_LOGE(tag, "The server public key is malformed");
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(server_public, value, value_length);
    server_public_length = value_length;

    if (!ssh_read_string(payload, payload_length, &offset, &value, &value_length) ||
        value_length > SSH_SIGNATURE_SIZE) {
        psa_destroy_key(ecdh_key);
        ESP_LOGE(tag, "The server signature is malformed");
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(signature_blob, value, value_length);
    signature_blob_length = value_length;

    // Secreto compartido.
    uint8_t secret[SSH_ECDH_SECRET_SIZE];
    size_t secret_length = sizeof(secret);
    status = psa_raw_key_agreement(PSA_ALG_ECDH, ecdh_key, server_public,
                                    server_public_length, secret, sizeof(secret),
                                    &secret_length);
    psa_destroy_key(ecdh_key);
    if (status != PSA_SUCCESS || secret_length != SSH_ECDH_SECRET_SIZE) {
        ESP_LOGE(tag, "The ECDH agreement failed: %ld", static_cast<long>(status));
        return ESP_FAIL;
    }

    // Huella de la clave del servidor.
    uint8_t digest[SSH_HASH_SIZE];
    if (ssh_sha256(host_key, host_key_length, digest) != ESP_OK) {
        return ESP_FAIL;
    }
    char encoded[64];
    if (ssh_base64_encode(digest, sizeof(digest), encoded, sizeof(encoded)) != ESP_OK) {
        return ESP_FAIL;
    }
    char actual_fingerprint[64];
    const int fingerprint_length =
        snprintf(actual_fingerprint, sizeof(actual_fingerprint), "SHA256:%s", encoded);
    if (fingerprint_length < 0 ||
        static_cast<size_t>(fingerprint_length) >= sizeof(actual_fingerprint)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (fingerprint != nullptr) {
        if (fingerprint_size <= static_cast<size_t>(fingerprint_length)) {
            return ESP_ERR_INVALID_SIZE;
        }
        memcpy(fingerprint, actual_fingerprint, static_cast<size_t>(fingerprint_length) + 1);
    }
    if (expected_fingerprint != nullptr && expected_fingerprint[0] != '\0') {
        if (strcmp(expected_fingerprint, actual_fingerprint) != 0) {
            ESP_LOGE(tag, "The host key fingerprint does not match the expected one");
            return ESP_ERR_INVALID_STATE;
        }
    }
    ESP_LOGI(tag, "Host key fingerprint: %s", actual_fingerprint);

    // Hash del intercambio.
    uint8_t k_mpint[SSH_ECDH_SECRET_SIZE + 8];
    size_t k_mpint_length = 0;
    if (!ssh_encode_mpint(secret, secret_length, k_mpint, sizeof(k_mpint),
                          &k_mpint_length)) {
        return ESP_ERR_INVALID_SIZE;
    }

    psa_hash_operation_t hash_operation = PSA_HASH_OPERATION_INIT;
    status = psa_hash_setup(&hash_operation, PSA_ALG_SHA_256);
    if (status == PSA_SUCCESS) {
        status = hash_update_string(&hash_operation,
                                    reinterpret_cast<const uint8_t*>(client_version),
                                    strlen(client_version))
                     ? PSA_SUCCESS
                     : PSA_ERROR_CORRUPTION_DETECTED;
    }
    if (status == PSA_SUCCESS) {
        status = hash_update_string(&hash_operation,
                                    reinterpret_cast<const uint8_t*>(server_version),
                                    strlen(server_version))
                     ? PSA_SUCCESS
                     : PSA_ERROR_CORRUPTION_DETECTED;
    }
    // OpenSSH y paramiko hashean el KEXINIT *completo* (byte 0x14 del tipo de
    // mensaje incluido) con su prefijo de longitud: kex_gen_hash() en
    // kexgen.c construye "string(0x14 || payload)". Los dos buffers ya
    // empiezan por ese byte, asi que se hashean tal cual.
    if (status == PSA_SUCCESS) {
        status = hash_update_string(&hash_operation, client_kexinit,
                                    client_kexinit_length)
                     ? PSA_SUCCESS
                     : PSA_ERROR_CORRUPTION_DETECTED;
    }
    if (status == PSA_SUCCESS) {
        status = hash_update_string(&hash_operation, transport->server_kexinit,
                                    transport->server_kexinit_length)
                     ? PSA_SUCCESS
                     : PSA_ERROR_CORRUPTION_DETECTED;
    }
    if (status == PSA_SUCCESS) {
        status = hash_update_string(&hash_operation, host_key, host_key_length)
                     ? PSA_SUCCESS
                     : PSA_ERROR_CORRUPTION_DETECTED;
    }
    if (status == PSA_SUCCESS) {
        status = hash_update_string(&hash_operation, client_public, client_public_length)
                     ? PSA_SUCCESS
                     : PSA_ERROR_CORRUPTION_DETECTED;
    }
    if (status == PSA_SUCCESS) {
        status = hash_update_string(&hash_operation, server_public, server_public_length)
                     ? PSA_SUCCESS
                     : PSA_ERROR_CORRUPTION_DETECTED;
    }
    if (status == PSA_SUCCESS) {
        status = psa_hash_update(&hash_operation, k_mpint, k_mpint_length);
    }

    uint8_t exchange_hash[SSH_HASH_SIZE];
    size_t exchange_hash_length = sizeof(exchange_hash);
    if (status == PSA_SUCCESS) {
        status = psa_hash_finish(&hash_operation, exchange_hash, sizeof(exchange_hash),
                                 &exchange_hash_length);
    }
    if (status != PSA_SUCCESS || exchange_hash_length != SSH_HASH_SIZE) {
        ESP_LOGE(tag, "Unable to calculate the exchange hash");
        return ESP_FAIL;
    }

    // Verificacion de la firma del servidor.
    size_t inner = 0;
    const uint8_t* signature_algorithm = nullptr;
    size_t signature_algorithm_length = 0;
    const uint8_t* signature = nullptr;
    size_t signature_length = 0;
    if (!ssh_read_string(signature_blob, signature_blob_length, &inner, &signature_algorithm,
                         &signature_algorithm_length) ||
        !ssh_read_string(signature_blob, signature_blob_length, &inner, &signature,
                         &signature_length)) {
        ESP_LOGE(tag, "The server signature is malformed");
        return ESP_ERR_INVALID_SIZE;
    }
    if (signature_algorithm_length != 12 ||
        memcmp(signature_algorithm, "rsa-sha2-256", 12) != 0) {
        ESP_LOGE(tag, "Unexpected signature algorithm");
        return ESP_ERR_NOT_SUPPORTED;
    }

    // La firma del servidor se firma sobre el hash de intercambio H, pero el
    // algoritmo "rsa-sha2-256" aplica SHA-256 antes de firmar: la firma es
    // RSA(SHA-256(H)). Por eso se verifica el digest de SHA-256(H) y no H.
    uint8_t signed_hash[SSH_HASH_SIZE];
    if (ssh_sha256(exchange_hash, sizeof(exchange_hash), signed_hash) != ESP_OK) {
        ESP_LOGE(tag, "Unable to hash the exchange hash");
        return ESP_FAIL;
    }

    if (!ssh_rsa_verify_pkcs1_sha256(host_key, host_key_length, signed_hash,
                                      sizeof(signed_hash), signature, signature_length)) {
        ESP_LOGE(tag, "The server signature is invalid");
        return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGI(tag, "The server signature is valid");

    // Derivacion de las claves de sesion.
    uint8_t iv_out[SSH_CIPHER_IV_SIZE];
    uint8_t iv_in[SSH_CIPHER_IV_SIZE];
    uint8_t key_out[SSH_CIPHER_KEY_SIZE];
    uint8_t key_in[SSH_CIPHER_KEY_SIZE];
    uint8_t mac_out[SSH_MAC_KEY_SIZE];
    uint8_t mac_in[SSH_MAC_KEY_SIZE];

    if (!derive_key(k_mpint, k_mpint_length, exchange_hash, 'A', exchange_hash, iv_out,
                    sizeof(iv_out)) ||
        !derive_key(k_mpint, k_mpint_length, exchange_hash, 'B', exchange_hash, iv_in,
                    sizeof(iv_in)) ||
        !derive_key(k_mpint, k_mpint_length, exchange_hash, 'C', exchange_hash, key_out,
                    sizeof(key_out)) ||
        !derive_key(k_mpint, k_mpint_length, exchange_hash, 'D', exchange_hash, key_in,
                    sizeof(key_in)) ||
        !derive_key(k_mpint, k_mpint_length, exchange_hash, 'E', exchange_hash, mac_out,
                    sizeof(mac_out)) ||
        !derive_key(k_mpint, k_mpint_length, exchange_hash, 'F', exchange_hash, mac_in,
                    sizeof(mac_in))) {
        ESP_LOGE(tag, "Unable to derive the session keys");
        return ESP_FAIL;
    }

    memcpy(transport->session_id, exchange_hash, sizeof(transport->session_id));
    transport->session_id_valid = true;

    if (ssh_import_aes_key(key_out, sizeof(key_out), &transport->cipher_key_out) != ESP_OK ||
        ssh_import_aes_key(key_in, sizeof(key_in), &transport->cipher_key_in) != ESP_OK) {
        return ESP_FAIL;
    }
    if (ssh_import_hmac_key(mac_out, sizeof(mac_out), &transport->mac_key_out) != ESP_OK ||
        ssh_import_hmac_key(mac_in, sizeof(mac_in), &transport->mac_key_in) != ESP_OK) {
        return ESP_FAIL;
    }
    transport->mac_ready = true;

    transport->cipher_out = psa_cipher_operation_init();
    transport->cipher_in = psa_cipher_operation_init();
    status = psa_cipher_encrypt_setup(&transport->cipher_out, transport->cipher_key_out,
                                       PSA_ALG_CTR);
    if (status == PSA_SUCCESS) {
        status = psa_cipher_set_iv(&transport->cipher_out, iv_out, sizeof(iv_out));
    }
    if (status == PSA_SUCCESS) {
        status = psa_cipher_decrypt_setup(&transport->cipher_in, transport->cipher_key_in,
                                           PSA_ALG_CTR);
    }
    if (status == PSA_SUCCESS) {
        status = psa_cipher_set_iv(&transport->cipher_in, iv_in, sizeof(iv_in));
    }
    if (status != PSA_SUCCESS) {
        ESP_LOGE(tag, "Unable to start the ciphers: %ld", static_cast<long>(status));
        return ESP_FAIL;
    }
    transport->cipher_ready = true;

    // SSH_MSG_NEWKEYS: los paquetes siguientes ya viajan cifrados.
    const uint8_t newkeys[1] = {SSH_MSG_NEWKEYS};
    result = ssh_transport_send(transport, newkeys, sizeof(newkeys));
    if (result != ESP_OK) {
        return result;
    }
    transport->encrypted_out = true;

    result = receive_message(transport, SSH_MSG_NEWKEYS, &payload, &payload_length);
    if (result != ESP_OK) {
        return result;
    }
    transport->encrypted_in = true;

    ESP_LOGI(tag, "The key exchange with %s is complete", host == nullptr ? "?" : host);
    return ESP_OK;
}

}  // extern "C"
