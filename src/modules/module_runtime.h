#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "cJSON.h"
#include "bluetooth/bluetooth_service.h"
#include "camera/camera_service.h"
#include "modules/module_catalog.h"
#include "modules/module_service.h"
#include "modules/section_store.h"
#include "scheduler/scheduler_service.h"
#include "scripting/quickjs_service.h"
#include "storage/filesystem_service.h"
#include "system/system_metrics.h"

namespace esp_admin::modules {

// Resultado de ejecutar una acción de un módulo instalado.
enum class InvokeStatus {
    Ok,
    ModuleNotFound,
    ModuleDisabled,
    PermissionDenied,
    InvalidAction,
    InvalidParameters,
    // El objeto pedido no existe (un documento que aun no se ha guardado).
    // El servidor HTTP lo traduce a 404, no a 500.
    NotFound,
    Failed,
};

struct InvokeResult {
    InvokeStatus status{InvokeStatus::Failed};
    std::string error_code;
    std::string error_message;
    // Objeto JSON serializado con el resultado de la acción. Vacío cuando la
    // acción falló.
    std::string data;
};

// Runtime de los paquetes instalados.
//
// Cada acción comprueba el permiso que declara el manifiesto antes de hacer
// nada: un módulo sin permiso "http" no puede hacer peticiones de red, aunque
// lo pida. Las acciones se ejecutan de forma síncrona dentro de la tarea del
// servidor HTTP, así que todas tienen un tiempo de ejecución acotado.
class ModuleRuntime {
public:
    ModuleRuntime(ModuleCatalog& catalog, ModuleService& modules, FileSystemService& storage,
                  SystemMetrics& metrics, scheduler::SchedulerService& scheduler,
                  bluetooth::BluetoothService& bluetooth, camera::CameraService& camera,
                  SectionStore& sections, scripting::QuickJsService& scripting);

    ModuleRuntime(const ModuleRuntime&) = delete;
    ModuleRuntime& operator=(const ModuleRuntime&) = delete;

    // Ejecuta una acción de un módulo instalado. "params_json" es un objeto
    // JSON (puede estar vacío) con los parámetros de la acción.
    InvokeResult invoke(const std::string& module_id, const std::string& action,
                         const std::string& params_json);

    // Acciones soportadas, para la documentación de la API.
    static const char* const* actions(std::size_t& count);

private:
    InvokeResult invoke_storage(const InstalledModule& module, const std::string& action,
                                const cJSON* params);
    // Documentos JSON de las secciones del panel (cameras, bluetooth): se
    // guardan en NVS, igual que las tareas programadas.
    InvokeResult invoke_section_document(const InstalledModule& module,
                                         const std::string& action, const cJSON* params,
                                         const std::string& name);
    InvokeResult invoke_http(const InstalledModule& module, const std::string& action,
                             const cJSON* params);
    InvokeResult invoke_metrics(const InstalledModule& module, const std::string& action,
                                 const cJSON* params);
    InvokeResult invoke_schedule(const InstalledModule& module, const std::string& action,
                                 const cJSON* params);
    InvokeResult invoke_log(const InstalledModule& module, const std::string& action,
                            const cJSON* params);
    InvokeResult invoke_bluetooth(const InstalledModule& module, const std::string& action,
                                  const cJSON* params);
    InvokeResult invoke_camera(const InstalledModule& module, const std::string& action,
                                const cJSON* params);
    // Ejecuta un script del modulo con QuickJS. El script solo puede pedir las
    // acciones que el modulo ya podria hacer por si mismo: cada llamada del
    // puente vuelve a pasar por invoke(), con sus permisos.
    InvokeResult invoke_script(const InstalledModule& module, const cJSON* params);

    ModuleCatalog& catalog_;
    // Registro de modulos del panel: guarda el estado de las secciones.
    ModuleService& modules_;
    FileSystemService& storage_;
    SystemMetrics& metrics_;
    scheduler::SchedulerService& scheduler_;
    bluetooth::BluetoothService& bluetooth_;
    camera::CameraService& camera_;
    // Documentos de las secciones del panel (cameras, bluetooth), guardados
    // en NVS.
    SectionStore& sections_;
    scripting::QuickJsService& scripting_;
};

}  // namespace esp_admin::modules
