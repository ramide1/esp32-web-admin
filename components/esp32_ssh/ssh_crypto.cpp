#include "ssh_crypto.h"

#include <cstring>

#include "esp_log.h"

namespace {

constexpr char tag[] = "ssh-crypto";

constexpr const char base64_alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

}  // namespace

extern "C" {

esp_err_t ssh_crypto_init(void) {
    const psa_status_t status = psa_crypto_init();
    if (status != PSA_SUCCESS) {
        ESP_LOGE(tag, "Unable to initialize PSA Crypto: %ld", static_cast<long>(status));
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t ssh_sha256(const uint8_t* data, size_t length, uint8_t* output) {
    if (data == nullptr || output == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t output_length = 32;
    const psa_status_t status =
        psa_hash_compute(PSA_ALG_SHA_256, data, length, output, 32, &output_length);
    if (status != PSA_SUCCESS || output_length != 32) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t ssh_base64_encode(const uint8_t* data, size_t length, char* output,
                             size_t output_size) {
    if (data == nullptr || output == nullptr || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t position = 0;
    for (size_t index = 0; index < length; index += 3) {
        const size_t remaining = length - index;
        const uint32_t triple = (static_cast<uint32_t>(data[index]) << 16) |
                                (remaining > 1 ? (static_cast<uint32_t>(data[index + 1]) << 8) : 0) |
                                (remaining > 2 ? static_cast<uint32_t>(data[index + 2]) : 0);
        const char symbols[4] = {
            base64_alphabet[(triple >> 18) & 0x3F],
            base64_alphabet[(triple >> 12) & 0x3F],
            base64_alphabet[(triple >> 6) & 0x3F],
            base64_alphabet[triple & 0x3F],
        };
        const size_t symbols_count = remaining >= 3 ? 4 : (remaining == 2 ? 3 : 2);
        for (size_t symbol = 0; symbol < symbols_count; ++symbol) {
            if (position + 1 >= output_size) {
                return ESP_ERR_INVALID_SIZE;
            }
            output[position++] = symbols[symbol];
        }
    }

    output[position] = '\0';
    return ESP_OK;
}

bool ssh_constant_time_equal(const uint8_t* a, const uint8_t* b, size_t length) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    uint8_t difference = 0;
    for (size_t index = 0; index < length; ++index) {
        difference = static_cast<uint8_t>(difference | (a[index] ^ b[index]));
    }
    return difference == 0;
}

esp_err_t ssh_import_hmac_key(const uint8_t* key, size_t length, psa_key_id_t* key_id) {
    if (key == nullptr || key_id == nullptr || length == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attributes, PSA_KEY_TYPE_HMAC);
    psa_set_key_usage_flags(&attributes,
                             PSA_KEY_USAGE_SIGN_MESSAGE | PSA_KEY_USAGE_VERIFY_MESSAGE);
    psa_set_key_algorithm(&attributes, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    psa_set_key_bits(&attributes, static_cast<size_t>(length) * 8);

    const psa_status_t status = psa_import_key(&attributes, key, length, key_id);
    if (status != PSA_SUCCESS) {
        ESP_LOGE(tag, "Unable to import the MAC key: %ld", static_cast<long>(status));
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t ssh_import_aes_key(const uint8_t* key, size_t length, psa_key_id_t* key_id) {
    if (key == nullptr || key_id == nullptr || (length != 16 && length != 24)) {
        return ESP_ERR_INVALID_ARG;
    }

    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
    psa_set_key_algorithm(&attributes, PSA_ALG_CTR);
    psa_set_key_bits(&attributes, static_cast<size_t>(length) * 8);

    const psa_status_t status = psa_import_key(&attributes, key, length, key_id);
    if (status != PSA_SUCCESS) {
        ESP_LOGE(tag, "Unable to import the cipher key: %ld", static_cast<long>(status));
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t ssh_mac_compute(psa_key_id_t key, uint32_t sequence, const uint8_t* packet,
                           size_t length, uint8_t* output) {
    if (packet == nullptr || output == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    const uint8_t sequence_bytes[4] = {
        static_cast<uint8_t>((sequence >> 24) & 0xFF),
        static_cast<uint8_t>((sequence >> 16) & 0xFF),
        static_cast<uint8_t>((sequence >> 8) & 0xFF),
        static_cast<uint8_t>(sequence & 0xFF),
    };

    psa_mac_operation_t operation = PSA_MAC_OPERATION_INIT;
    psa_status_t status = psa_mac_sign_setup(&operation, key, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    if (status == PSA_SUCCESS) {
        status = psa_mac_update(&operation, sequence_bytes, sizeof(sequence_bytes));
    }
    if (status == PSA_SUCCESS && length > 0) {
        status = psa_mac_update(&operation, packet, length);
    }
    size_t output_length = 32;
    if (status == PSA_SUCCESS) {
        status = psa_mac_sign_finish(&operation, output, 32, &output_length);
    }
    if (status != PSA_SUCCESS || output_length != 32) {
        ESP_LOGE(tag, "Unable to calculate the packet MAC: %ld", static_cast<long>(status));
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t ssh_mac_verify(psa_key_id_t key, uint32_t sequence, const uint8_t* packet,
                          size_t length, const uint8_t* expected) {
    if (packet == nullptr || expected == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    const uint8_t sequence_bytes[4] = {
        static_cast<uint8_t>((sequence >> 24) & 0xFF),
        static_cast<uint8_t>((sequence >> 16) & 0xFF),
        static_cast<uint8_t>((sequence >> 8) & 0xFF),
        static_cast<uint8_t>(sequence & 0xFF),
    };

    psa_mac_operation_t operation = PSA_MAC_OPERATION_INIT;
    psa_status_t status = psa_mac_verify_setup(&operation, key, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    if (status == PSA_SUCCESS) {
        status = psa_mac_update(&operation, sequence_bytes, sizeof(sequence_bytes));
    }
    if (status == PSA_SUCCESS && length > 0) {
        status = psa_mac_update(&operation, packet, length);
    }
    if (status == PSA_SUCCESS) {
        status = psa_mac_verify_finish(&operation, expected, 32);
    }
    if (status != PSA_SUCCESS) {
        ESP_LOGE(tag, "The packet MAC does not match: %ld", static_cast<long>(status));
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

bool ssh_encode_mpint(const uint8_t* value, size_t length, uint8_t* output,
                      size_t capacity, size_t* output_length) {
    if (value == nullptr || output == nullptr || output_length == nullptr) {
        return false;
    }

    size_t start = 0;
    while (start < length && value[start] == 0) {
        ++start;
    }
    const size_t value_length = length - start;
    const bool needs_padding = value_length > 0 && (value[start] & 0x80) != 0;
    const size_t content_length = value_length + (needs_padding ? 1 : 0);

    if (capacity < 4 + content_length) {
        return false;
    }

    output[0] = static_cast<uint8_t>((content_length >> 24) & 0xFF);
    output[1] = static_cast<uint8_t>((content_length >> 16) & 0xFF);
    output[2] = static_cast<uint8_t>((content_length >> 8) & 0xFF);
    output[3] = static_cast<uint8_t>(content_length & 0xFF);

    size_t position = 4;
    if (needs_padding) {
        output[position++] = 0x00;
    }
    if (value_length > 0) {
        memcpy(output + position, value + start, value_length);
        position += value_length;
    }

    *output_length = position;
    return true;
}

}  // extern "C"
