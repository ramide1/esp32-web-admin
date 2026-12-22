#include "scripting/quickjs_service.h"

#include "app_config.h"

#if QUICKJS_ENABLED

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "quickjs.h"

namespace esp_admin::scripting {
namespace {

// La tarea del interprete: la pila C se usa en cada llamada de JS.
constexpr std::uint32_t task_stack_bytes = 16 * 1024;
// Limite de pila que vigila el motor: deja margen para el puente en C++.
constexpr std::size_t maximum_js_stack_bytes = 10 * 1024;

struct Job {
    const std::string* source;
    const QuickJsService::Quota* quota;
    const QuickJsService::HostCall* host;
    QuickJsService::Result result;
    SemaphoreHandle_t done;
};

// Se ejecuta periodicamente dentro del interprete: devuelve distinto de cero
// para lanzar la excepcion de interrupcion cuando se agota el tiempo.
int interrupt_handler(JSRuntime* runtime, void* opaque) {
    (void)runtime;
    const auto* deadline = static_cast<const std::int64_t*>(opaque);
    return esp_timer_get_time() > *deadline ? 1 : 0;
}

std::string exception_text(JSContext* context) {
    JSValue exception = JS_GetException(context);
    std::string text;
    const char* message = JS_ToCString(context, exception);
    if (message != nullptr) {
        text = message;
        JS_FreeCString(context, message);
    }
    JS_FreeValue(context, exception);
    return text.empty() ? "error" : text;
}

JSValue host_call(JSContext* context, JSValueConst this_value, int argc, JSValueConst* argv) {
    (void)this_value;
    const auto* bridge =
        static_cast<const QuickJsService::HostCall*>(JS_GetContextOpaque(context));
    if (bridge == nullptr || argc < 1) {
        return JS_UNDEFINED;
    }
    const char* action = JS_ToCString(context, argv[0]);
    if (action == nullptr) {
        return JS_EXCEPTION;
    }
    std::string params = "{}";
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue encoded = JS_JSONStringify(context, argv[1], JS_UNDEFINED, JS_UNDEFINED);
        const char* text = JS_ToCString(context, encoded);
        if (text != nullptr) {
            params = text;
            JS_FreeCString(context, text);
        }
        JS_FreeValue(context, encoded);
    }
    const std::string action_name = action;
    JS_FreeCString(context, action);

    const std::string reply = (*bridge)(action_name, params);
    JSValue parsed = JS_ParseJSON(context, reply.c_str(), reply.size(), "<host>");
    if (JS_IsException(parsed)) {
        JS_FreeValue(context, parsed);
        return JS_NewStringLen(context, reply.c_str(), reply.size());
    }
    return parsed;
}

QuickJsService::Result run_job(const std::string& source, const QuickJsService::Quota& quota,
                               const QuickJsService::HostCall& host) {
    QuickJsService::Result result;
    JSRuntime* runtime = JS_NewRuntime();
    if (runtime == nullptr) {
        result.error = "no_memory";
        return result;
    }
    JS_SetMemoryLimit(runtime, quota.memory_bytes);
    JS_SetMaxStackSize(runtime, maximum_js_stack_bytes);
    std::int64_t deadline =
        esp_timer_get_time() + static_cast<std::int64_t>(quota.timeout_ms) * 1000;
    JS_SetInterruptHandler(runtime, interrupt_handler, &deadline);

    JSContext* context = JS_NewContext(runtime);
    if (context == nullptr) {
        JS_FreeRuntime(runtime);
        result.error = "no_memory";
        return result;
    }
    JS_SetContextOpaque(context, const_cast<QuickJsService::HostCall*>(&host));
    {
        JSValue global = JS_GetGlobalObject(context);
        JSValue module = JS_NewObject(context);
        JS_SetPropertyStr(context, module, "call",
                          JS_NewCFunction(context, host_call, "call", 2));
        JS_SetPropertyStr(context, global, "module", module);
        JS_FreeValue(context, global);
    }

    JSValue value =
        JS_Eval(context, source.data(), source.size(), "module.js", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(value)) {
        result.error = exception_text(context);
    } else {
        result.ok = true;
        JSValue encoded = JS_JSONStringify(context, value, JS_UNDEFINED, JS_UNDEFINED);
        const char* text = JS_ToCString(context, encoded);
        result.value = text != nullptr ? text : "null";
        if (text != nullptr) {
            JS_FreeCString(context, text);
        }
        JS_FreeValue(context, encoded);
    }
    JS_FreeValue(context, value);
    JS_FreeContext(context);
    JS_FreeRuntime(runtime);
    return result;
}

void task_entry(void* argument) {
    auto* job = static_cast<Job*>(argument);
    job->result = run_job(*job->source, *job->quota, *job->host);
    xSemaphoreGive(job->done);
    vTaskDelete(nullptr);
}

}  // namespace

QuickJsService::Result QuickJsService::eval(const std::string& source, const Quota& quota,
                                            const HostCall& host) {
    Job job{&source, &quota, &host, {}, xSemaphoreCreateBinary()};
    if (job.done == nullptr) {
        return {false, {}, "no_memory"};
    }
    const BaseType_t created =
        xTaskCreate(task_entry, "quickjs", task_stack_bytes, &job, 5, nullptr);
    if (created != pdPASS) {
        vSemaphoreDelete(job.done);
        return {false, {}, "no_memory"};
    }
    xSemaphoreTake(job.done, portMAX_DELAY);
    vSemaphoreDelete(job.done);
    return job.result;
}

}  // namespace esp_admin::scripting

#else  // QUICKJS_ENABLED

namespace esp_admin::scripting {

QuickJsService::Result QuickJsService::eval(const std::string& source, const Quota& quota,
                                            const HostCall& host) {
    (void)source;
    (void)quota;
    (void)host;
    return {false, {}, "script_disabled"};
}

}  // namespace esp_admin::scripting

#endif  // QUICKJS_ENABLED
