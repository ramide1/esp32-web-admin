/*
 * Verificacion de firmas RSA del servidor (PKCS#1 v1.5 con SHA-256).
 *
 * La implementacion es propia porque la API PSA de ESP-IDF 6.1 (mbedtls
 * 4.1.0) devuelve PSA_ERROR_INVALID_SIGNATURE al verificar firmas RSA en
 * este ESP32, incluso con vectores de prueba validos: la exponenciacion
 * modular interna de mbedtls produce un resultado distinto del esperado.
 * Como el exponente publico del servidor no es secreto, la operacion se
 * rehace aqui con Montgomery y aritmetica propia sobre limbs de 32 bits.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Verifica una firma RSA (PKCS#1 v1.5, SHA-256) sobre un hash.
//
// "host_key" es el blob de clave publica SSH ("ssh-rsa" + e + n), "hash" el
// hash SHA-256 que se firma y "signature" la firma cruda, cuya longitud debe
// coincidir con el tamano del modulo.
bool ssh_rsa_verify_pkcs1_sha256(const uint8_t* host_key, size_t host_key_length,
                                  const uint8_t* hash, size_t hash_length,
                                  const uint8_t* signature, size_t signature_length);

#ifdef __cplusplus
}
#endif
