/*
 * Utilidades criptograficas del cliente SSH.
 *
 * Todas las operaciones usan la API PSA Crypto de mbedtls 4.x, que es la unica
 * interfaz publica disponible en ESP-IDF 6.1.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "psa/crypto.h"

#ifdef __cplusplus
extern "C" {
#endif

// Inicializa PSA Crypto (idempotente).
esp_err_t ssh_crypto_init(void);

// SHA-256 de un bloque de datos.
esp_err_t ssh_sha256(const uint8_t* data, size_t length, uint8_t* output);

// Base64 sin relleno (formato de las huellas de OpenSSH).
esp_err_t ssh_base64_encode(const uint8_t* data, size_t length, char* output,
                             size_t output_size);

// Comparacion en tiempo constante.
bool ssh_constant_time_equal(const uint8_t* a, const uint8_t* b, size_t length);

// Importa una clave HMAC-SHA256 a partir de sus bytes.
esp_err_t ssh_import_hmac_key(const uint8_t* key, size_t length, psa_key_id_t* key_id);

// Importa una clave AES de 128 o 192 bits para usar con CTR.
esp_err_t ssh_import_aes_key(const uint8_t* key, size_t length, psa_key_id_t* key_id);

// Calcula HMAC-SHA256(secuencia || paquete).
esp_err_t ssh_mac_compute(psa_key_id_t key, uint32_t sequence, const uint8_t* packet,
                           size_t length, uint8_t* output);

// Verifica HMAC-SHA256(secuencia || paquete).
esp_err_t ssh_mac_verify(psa_key_id_t key, uint32_t sequence, const uint8_t* packet,
                          size_t length, const uint8_t* expected);

// Codifica un entero grande como "mpint" de SSH (con prefijo de longitud).
bool ssh_encode_mpint(const uint8_t* value, size_t length, uint8_t* output,
                      size_t capacity, size_t* output_length);

#ifdef __cplusplus
}
#endif
