/*
 * Capa de transporte SSH (RFC 4253) del cliente del tunel.
 *
 * Perfil implementado (el unico que ofrece el servidor de pinggy.io con la
 * configuracion de mbedtls del proyecto):
 *
 *   - KEX ecdh-sha2-nistp256 (curva NIST P-256 de PSA Crypto).
 *   - Clave del servidor ssh-rsa con firma rsa-sha2-256.
 *   - Cifrado aes128-ctr y MAC hmac-sha2-256, sin compresion.
 *
 * La criptografia se apoya en la API PSA Crypto de mbedtls 4.x, que es la
 * unica interfaz publica disponible en ESP-IDF 6.1 (las APIs clasicas
 * mbedtls_ecp_*, mbedtls_ecdh_* y mbedtls_rsa_* ya no se publican).
 *
 * Formato de paquete:
 *
 *   uint32  longitud (sin incluir este campo ni el MAC)
 *   uint8   longitud del relleno
 *   byte[]  carga util
 *   byte[]  relleno aleatorio
 *   byte[]  MAC (solo con el canal cifrado)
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

// Tamano maximo de la carga util de un paquete. El mayor paquete que puede
// mandar el servidor es un CHANNEL_DATA del canal de sesion: la ventana que se
// anuncia alli (8192) mas la cabecera del mensaje (9). El resto (KEX, claves y
// firmas) cabe de sobra. Ajustarlo a la ventana real ahorra ~8 KB de heap
// frente al maximo generico de 16 KB.
#define SSH_MAX_PAYLOAD_SIZE (8192 + 256)

// Tamano maximo de un paquete completo (longitud + relleno).
#define SSH_MAX_PACKET_SIZE (SSH_MAX_PAYLOAD_SIZE + 256)

// Tamano del buffer de lectura: paquete completo + longitud + MAC.
#define SSH_READ_BUFFER_SIZE (SSH_MAX_PACKET_SIZE + 64)

// Tamano del buffer de escritura: cabecera + carga util + relleno + MAC.
#define SSH_WRITE_BUFFER_SIZE 4096

// Carga util maxima que se puede enviar en un paquete.
#define SSH_MAX_SEND_PAYLOAD (SSH_WRITE_BUFFER_SIZE - 96)

// Longitud de la clave de sesion AES-128 y del IV.
#define SSH_CIPHER_KEY_SIZE 16
#define SSH_CIPHER_IV_SIZE 16

// Longitud de la clave del MAC (HMAC-SHA256) y del hash del intercambio.
#define SSH_MAC_KEY_SIZE 32
#define SSH_HASH_SIZE 32

// Longitud de la clave publica EC en formato sin comprimir (0x04 || X || Y).
#define SSH_ECDH_PUBLIC_SIZE 65

// Longitud del secreto compartido ECDH (coordenada X).
#define SSH_ECDH_SECRET_SIZE 32

// Tamano maximo de la clave del servidor codificada en DER.
#define SSH_HOST_KEY_SIZE 1024

// Tamano maximo de una firma RSA.
#define SSH_SIGNATURE_SIZE 1024

// Numero maximo de canales SSH: uno es el de sesion y el resto son conexiones
// "forwarded-tcpip" simultaneas. Coincide con "max_open_sockets" del servidor
// HTTP (5): un navegador abre varias conexiones a la vez y con menos huecos se
// rechazan y el navegador ve la conexion cortada.
#define SSH_MAX_CHANNELS 6

// Buffer de datos pendientes de enviar al servidor por canal.
#define SSH_CHANNEL_BUFFER_SIZE 1024

typedef enum {
    SSH_CHANNEL_KIND_SESSION = 0,
    SSH_CHANNEL_KIND_FORWARDED = 1,
} ssh_channel_kind_t;

typedef struct {
    uint32_t local_id;
    uint32_t remote_id;
    uint32_t remote_window;
    uint32_t remote_max_packet;
    uint32_t local_window;
    uint32_t local_consumed;
    ssh_channel_kind_t kind;
    int socket;
    // Datos leidos del servidor que aun no se han escrito en el socket local.
    uint8_t incoming[SSH_CHANNEL_BUFFER_SIZE];
    size_t incoming_length;
    size_t incoming_offset;
    // Datos leidos del socket local que aun no se han enviado al servidor.
    uint8_t pending[SSH_CHANNEL_BUFFER_SIZE];
    size_t pending_length;
    size_t pending_offset;
    bool local_eof;
    bool remote_eof;
    bool remote_eof_forwarded;
    bool close_sent;
    bool active;
    // Ultimo instante (esp_timer, microsegundos) en que el canal movio datos.
    // El bucle de reenvio lo usa para recuperar canales atascados.
    int64_t last_progress_us;
    // Ya se aviso de que el canal no puede enviar por falta de ventana.
    bool stall_reported;
    // Bytes movidos en cada sentido (diagnostico del cierre).
    uint32_t sent_bytes;
    uint32_t received_bytes;
} ssh_channel_t;

typedef struct {
    int socket;
    uint8_t* read_buffer;
    size_t read_length;
    size_t read_position;
    uint8_t* write_buffer;
    uint32_t send_sequence;
    uint32_t receive_sequence;
    bool encrypted_out;
    bool encrypted_in;
    // Cabecera del siguiente paquete ya descifrada y tamano total pendiente.
    // Con el cifrado activo el flujo AES-CTR avanza al descifrar la cabecera:
    // si el socket agota el tiempo de espera a mitad de paquete, la cabecera
    // no se puede volver a descifrar y el paquete se termina en la siguiente
    // llamada.
    bool packet_header_ready;
    size_t packet_total;

    psa_cipher_operation_t cipher_in;
    psa_cipher_operation_t cipher_out;
    psa_key_id_t cipher_key_in;
    psa_key_id_t cipher_key_out;
    bool cipher_ready;

    psa_key_id_t mac_key_in;
    psa_key_id_t mac_key_out;
    bool mac_ready;

    psa_key_id_t host_key;
    bool host_key_ready;

    uint8_t session_id[SSH_HASH_SIZE];
    bool session_id_valid;

    // KEXINIT del servidor: se conserva para calcular el hash del intercambio.
    uint8_t server_kexinit[2048];
    size_t server_kexinit_length;

    ssh_channel_t channels[SSH_MAX_CHANNELS];
    uint32_t next_local_channel_id;

    // Contadores de diagnostico de los canales reenviados: el bucle de reenvio
    // los resume periodicamente en el log en vez de escribir una linea por
    // canal (una rafaga de canales saturaba el UART).
    uint32_t forwarded_accepted;
    uint32_t forwarded_rejected;
    uint32_t forwarded_maximum_active;
    // Tiempo acumulado bloqueado y numero de vueltas del bucle de reenvio.
    uint32_t loop_iterations;
    uint32_t select_timeouts;
    uint64_t send_wait_us;
    uint64_t receive_wait_us;
    uint64_t forwarded_sent_bytes;
} ssh_transport_t;

// Mensajes del protocolo SSH.
#define SSH_MSG_DISCONNECT 1
#define SSH_MSG_IGNORE 2
#define SSH_MSG_UNIMPLEMENTED 3
#define SSH_MSG_DEBUG 4
#define SSH_MSG_SERVICE_REQUEST 5
#define SSH_MSG_SERVICE_ACCEPT 6
#define SSH_MSG_EXT_INFO 7
#define SSH_MSG_KEXINIT 20
#define SSH_MSG_NEWKEYS 21
#define SSH_MSG_KEX_ECDH_INIT 30
#define SSH_MSG_KEX_ECDH_REPLY 31
#define SSH_MSG_USERAUTH_REQUEST 50
#define SSH_MSG_USERAUTH_FAILURE 51
#define SSH_MSG_USERAUTH_SUCCESS 52
#define SSH_MSG_USERAUTH_BANNER 53
#define SSH_MSG_GLOBAL_REQUEST 80
#define SSH_MSG_REQUEST_SUCCESS 81
#define SSH_MSG_REQUEST_FAILURE 82
#define SSH_MSG_CHANNEL_OPEN 90
#define SSH_MSG_CHANNEL_OPEN_CONFIRMATION 91
#define SSH_MSG_CHANNEL_OPEN_FAILURE 92
#define SSH_MSG_CHANNEL_WINDOW_ADJUST 93
#define SSH_MSG_CHANNEL_DATA 94
#define SSH_MSG_CHANNEL_EXTENDED_DATA 95
#define SSH_MSG_CHANNEL_EOF 96
#define SSH_MSG_CHANNEL_CLOSE 97
#define SSH_MSG_CHANNEL_REQUEST 98
#define SSH_MSG_CHANNEL_SUCCESS 99
#define SSH_MSG_CHANNEL_FAILURE 100

// Prepara el transporte: buffers, contexto criptografico y canales.
esp_err_t ssh_transport_init(ssh_transport_t* transport, int socket);

// Libera los recursos del transporte (no cierra el socket).
void ssh_transport_free(ssh_transport_t* transport);

// Envia una carga util como un paquete SSH.
esp_err_t ssh_transport_send(ssh_transport_t* transport, const uint8_t* payload,
                              size_t length);

// Recibe el siguiente paquete y devuelve su carga util en "payload"
// (el buffer interno del transporte). Los mensajes de control (IGNORE, DEBUG,
// EXT_INFO, UNIMPLEMENTED) se descartan automaticamente.
esp_err_t ssh_transport_receive(ssh_transport_t* transport, uint8_t** payload,
                                 size_t* length);

// Ejecuta el intercambio de claves completo y activa el cifrado.
// "expected_fingerprint" puede ser NULL: en ese caso se acepta la clave del
// servidor y se devuelve su huella en "fingerprint".
esp_err_t ssh_transport_key_exchange(ssh_transport_t* transport, const char* host,
                                      const char* expected_fingerprint,
                                      char* fingerprint, size_t fingerprint_size);

// Extrae una cadena con prefijo de longitud de la carga util.
bool ssh_read_string(const uint8_t* payload, size_t length, size_t* offset,
                     const uint8_t** value, size_t* value_length);

// Escribe una cadena con prefijo de longitud en el buffer de escritura.
bool ssh_write_string(uint8_t* buffer, size_t capacity, size_t* offset,
                      const void* value, size_t value_length);

// Escribe un entero de 32 bits en big endian.
bool ssh_write_uint32(uint8_t* buffer, size_t capacity, size_t* offset, uint32_t value);

#ifdef __cplusplus
}
#endif
