#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace esp_admin::scripting {

// Ejecuta JavaScript de los modulos instalados con QuickJS.
//
// Cada ejecucion crea su propio runtime y contexto, con cuotas estrictas
// (memoria y tiempo) que se liberan al terminar:
// - la memoria se limita en el propio asignador del motor: un script no puede
//   dejar sin heap al resto del panel;
// - el tiempo se corta con el manejador de interrupciones del interprete;
// - la recursion se corta con la comprobacion de pila (CONFIG_STACK_CHECK).
//
// El script corre en una tarea propia: el interprete recursa sobre la pila C y
// la tarea del servidor HTTP no tiene pila para eso.
class QuickJsService {
public:
    struct Quota {
        std::size_t memory_bytes{48 * 1024};
        std::uint32_t timeout_ms{5000};
    };

    struct Result {
        bool ok{false};
        // Valor devuelto por el script, en JSON ("null" si no devuelve nada).
        std::string value;
        // Motivo del fallo (excepcion de JS, "interrupted" por tiempo o
        // "no_memory").
        std::string error;
    };

    // Puente al firmware: recibe una accion del runtime de modulos
    // ("storage.read") con sus parametros en JSON y devuelve el JSON del
    // resultado. El llamador decide que acciones se permiten y aplica los
    // permisos del manifiesto.
    using HostCall =
        std::function<std::string(const std::string& action, const std::string& params_json)>;

    QuickJsService() = default;
    QuickJsService(const QuickJsService&) = delete;
    QuickJsService& operator=(const QuickJsService&) = delete;

    // Ejecuta `source` como script global. El script dispone de
    // `module.call(accion, parametros)` para hablar con el firmware.
    Result eval(const std::string& source, const Quota& quota, const HostCall& host);
};

}  // namespace esp_admin::scripting
