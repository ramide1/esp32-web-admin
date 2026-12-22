/*
 * Cliente SSH minimo para publicar el panel del ESP32 a traves de un tunel
 * inverso (pinggy.io).
 *
 * El cliente implementa solo lo necesario para el caso de uso:
 *
 *   - Conexion TCP al servidor SSH y autenticacion con contraseña (puede
 *     estar vacia: el tunel gratuito de pinggy la acepta).
 *   - Peticion de reenvio remoto ("tcpip-forward") del puerto local del
 *     servidor HTTP.
 *   - Lectura de la URL publica que el servidor anuncia en el canal de
 *     sesion.
 *   - Reenvio de los canales "forwarded-tcpip" que abre el servidor por cada
 *     conexion entrante hacia el servidor HTTP local.
 */

#pragma once

#include <atomic>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Contadores de diagnostico del reenvio de canales. Los escribe la tarea del
// tunel y los lee la del servidor HTTP sin bloqueo: cada campo es un uint32_t
// alineado (en el ESP32 la lectura y la escritura son atomicas), asi que la
// foto puede mezclar dos instantes pero nunca esta corrupta. Sirve para
// diagnosticar, no para decidir nada.
typedef struct {
    // Canales reenviados aceptados desde el ultimo arranque.
    uint32_t accepted;
    // Aperturas rechazadas (sin huecos libres o servidor local inaccesible).
    uint32_t rejected;
    // Canales reenviados activos ahora mismo.
    uint32_t active;
    // Maximo de canales activos a la vez desde el ultimo arranque.
    uint32_t maximum_active;
    // Desglose de los activos: que lado falta por cerrar. Un canal que no
    // avanza en ninguno de estos grupos indica donde se atasca el cierre.
    uint32_t active_remote_closed;  // el servidor cerro; falta el socket local
    uint32_t active_local_closed;   // el socket local cerro; falta el servidor
    uint32_t active_both_closed;    // EOF en los dos sentidos
    uint32_t active_open;           // ninguno ha cerrado
} ssh_client_stats_t;

typedef struct {
    // Servidor SSH (por ejemplo "free.pinggy.io").
    const char *host;
    uint16_t port;

    // Usuario SSH. En pinggy.io el usuario codifica el tipo de tunel
    // ("http") o el token de una cuenta ("<token>").
    const char *user;

    // Contrasena de autenticacion SSH. Puede estar vacia.
    const char *password;

    // Comando remoto (opciones de pinggy). Por ejemplo "b:usuario:clave"
    // para proteger el tunel con autenticacion basica. Puede ser NULL.
    const char *remote_command;

    // Huella esperada de la clave del servidor ("SHA256:..."). Si es NULL se
    // acepta la que envíe el servidor y se registra en el log.
    const char *host_key_fingerprint;

    // Destino local del trafico reenviado.
    const char *local_host;
    uint16_t local_port;

    // Tiempo maximo de espera de cada operacion de red, en milisegundos.
    uint32_t timeout_ms;

    // Puntero a una bandera opcional: si se activa, el tunel se cierra. La
    // bandera la escribe otra tarea, asi que es atomica.
    const std::atomic<bool>* stop_requested;

    // Contadores opcionales de diagnostico (NULL si no se quieren).
    ssh_client_stats_t *stats;
} ssh_client_config_t;

// Se llama cuando el servidor anuncia la URL publica del tunel.
typedef void (*ssh_client_url_callback_t)(const char *url, void *context);

// Ejecuta el tunel hasta que la conexion se pierde o se produce un error.
// La funcion bloquea: el llamante debe ejecutarla en su propia tarea.
esp_err_t ssh_client_run(const ssh_client_config_t *config,
                          ssh_client_url_callback_t on_url, void *context);

#ifdef __cplusplus
}
#endif
