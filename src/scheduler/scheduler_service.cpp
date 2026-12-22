#include "scheduler/scheduler_service.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "scheduler/cron_expression.h"

namespace esp_admin::scheduler {
namespace {

constexpr char tag[] = "scheduler";
constexpr std::int64_t seconds_per_minute = 60;
constexpr int request_timeout_ms = 10000;

using JsonPointer = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

struct HttpClientDeleter {
    void operator()(esp_http_client_handle_t client) const noexcept {
        if (client != nullptr) {
            esp_http_client_cleanup(client);
        }
    }
};

using HttpClientPointer =
    std::unique_ptr<std::remove_pointer_t<esp_http_client_handle_t>, HttpClientDeleter>;

bool contains_control_character(const std::string& value) {
    for (const char character : value) {
        if (std::iscntrl(static_cast<unsigned char>(character)) != 0) {
            return true;
        }
    }
    return false;
}

bool contains_disallowed_body_character(const std::string& value) {
    for (const char character : value) {
        const unsigned char byte = static_cast<unsigned char>(character);
        if (byte == 0) {
            return true;
        }
        if (std::iscntrl(byte) != 0 && character != '\t' && character != '\n' &&
            character != '\r') {
            return true;
        }
    }
    return false;
}

bool valid_header_name(const std::string& name) {
    if (name.empty() || contains_control_character(name) ||
        name.find(':') != std::string::npos) {
        return false;
    }
    for (const char character : name) {
        const bool token_character =
            std::isalnum(static_cast<unsigned char>(character)) != 0 || character == '!' ||
            character == '#' || character == '$' || character == '%' || character == '&' ||
            character == '\'' || character == '*' || character == '+' || character == '-' ||
            character == '.' || character == '^' || character == '_' || character == '`' ||
            character == '|' || character == '~';
        if (!token_character) {
            return false;
        }
    }
    return true;
}

const char* json_string(const cJSON* object, const char* key, const char* fallback = "") {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsString(item) && item->valuestring != nullptr ? item->valuestring : fallback;
}

std::int64_t json_number(const cJSON* object, const char* key, std::int64_t fallback = 0) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsNumber(item) ? static_cast<std::int64_t>(item->valuedouble) : fallback;
}

bool json_bool(const cJSON* object, const char* key, bool fallback = false) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsBool(item) ? cJSON_IsTrue(item) : fallback;
}

esp_http_client_method_t to_http_client_method(ScheduledHttpMethod method) {
    switch (method) {
        case ScheduledHttpMethod::Get:
            return HTTP_METHOD_GET;
        case ScheduledHttpMethod::Post:
            return HTTP_METHOD_POST;
        case ScheduledHttpMethod::Put:
            return HTTP_METHOD_PUT;
        case ScheduledHttpMethod::Patch:
            return HTTP_METHOD_PATCH;
        case ScheduledHttpMethod::Delete:
            return HTTP_METHOD_DELETE;
    }
    return HTTP_METHOD_GET;
}

}  // namespace

const char* scheduled_method_name(ScheduledHttpMethod method) noexcept {
    switch (method) {
        case ScheduledHttpMethod::Get:
            return "GET";
        case ScheduledHttpMethod::Post:
            return "POST";
        case ScheduledHttpMethod::Put:
            return "PUT";
        case ScheduledHttpMethod::Patch:
            return "PATCH";
        case ScheduledHttpMethod::Delete:
            return "DELETE";
    }
    return "GET";
}

std::optional<ScheduledHttpMethod> scheduled_method_from_name(const std::string& name) {
    if (name == "GET") {
        return ScheduledHttpMethod::Get;
    }
    if (name == "POST") {
        return ScheduledHttpMethod::Post;
    }
    if (name == "PUT") {
        return ScheduledHttpMethod::Put;
    }
    if (name == "PATCH") {
        return ScheduledHttpMethod::Patch;
    }
    if (name == "DELETE") {
        return ScheduledHttpMethod::Delete;
    }
    return std::nullopt;
}

SchedulerService::SchedulerService(const modules::ModuleService& modules) : modules_(modules) {}

SchedulerService::~SchedulerService() {
    stop();
}

esp_err_t SchedulerService::start() {
    if (running_.load(std::memory_order_acquire)) {
        return ESP_ERR_INVALID_STATE;
    }

    PersistedState loaded_state{};
    const esp_err_t load_result = load_state(loaded_state);
    if (load_result != ESP_OK) {
        ESP_LOGW(tag, "Unable to load scheduler state: %s", esp_err_to_name(load_result));
    } else {
        std::lock_guard<std::mutex> lock(state_mutex_);
        state_ = std::move(loaded_state);
    }

    const esp_err_t handler_result = esp_event_handler_instance_register(
        NETIF_SNTP_EVENT, NETIF_SNTP_TIME_SYNC, &SchedulerService::sntp_event_handler, this,
        &sntp_event_handler_);
    if (handler_result != ESP_OK) {
        ESP_LOGE(tag, "Unable to register the SNTP event handler: %s",
                 esp_err_to_name(handler_result));
        return handler_result;
    }

    esp_sntp_config_t sntp_configuration = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    sntp_configuration.wait_for_sync = false;
    sntp_configuration.smooth_sync = false;
    const esp_err_t sntp_result = esp_netif_sntp_init(&sntp_configuration);
    if (sntp_result != ESP_OK) {
        ESP_LOGW(tag, "Unable to initialize SNTP: %s", esp_err_to_name(sntp_result));
    } else {
        ESP_LOGI(tag, "SNTP synchronization started");
    }

    running_.store(true, std::memory_order_release);
    const BaseType_t task_result =
        xTaskCreate(&SchedulerService::task_entry, "scheduler", 8192, this, 3, &task_);
    if (task_result != pdPASS) {
        running_.store(false, std::memory_order_release);
        esp_netif_sntp_deinit();
        esp_event_handler_instance_unregister(NETIF_SNTP_EVENT, NETIF_SNTP_TIME_SYNC,
                                              sntp_event_handler_);
        sntp_event_handler_ = nullptr;
        ESP_LOGE(tag, "Unable to create the scheduler task");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(tag, "Scheduler started with %u task(s)",
             static_cast<unsigned>(tasks().size()));
    return ESP_OK;
}

esp_err_t SchedulerService::stop() {
    running_.store(false, std::memory_order_release);
    if (task_ != nullptr) {
        vTaskDelete(task_);
        task_ = nullptr;
    }

    esp_netif_sntp_deinit();
    if (sntp_event_handler_ != nullptr) {
        esp_event_handler_instance_unregister(NETIF_SNTP_EVENT, NETIF_SNTP_TIME_SYNC,
                                              sntp_event_handler_);
        sntp_event_handler_ = nullptr;
    }
    time_synchronized_.store(false, std::memory_order_release);
    return ESP_OK;
}

std::vector<ScheduledTask> SchedulerService::tasks() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return state_.tasks;
}

std::optional<ScheduledTask> SchedulerService::task(std::uint32_t id) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    const auto iterator = std::find_if(
        state_.tasks.begin(), state_.tasks.end(),
        [id](const ScheduledTask& candidate) { return candidate.id == id; });
    if (iterator == state_.tasks.end()) {
        return std::nullopt;
    }
    return *iterator;
}

esp_err_t SchedulerService::create_task(ScheduledTask task, ScheduledTask& created) {
    std::string error_message;
    const esp_err_t validation_result = validate_task(task, error_message);
    if (validation_result != ESP_OK) {
        ESP_LOGW(tag, "Rejected task: %s", error_message.c_str());
        return validation_result;
    }

    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_.tasks.size() >= maximum_task_count_) {
        return ESP_ERR_NO_MEM;
    }

    const PersistedState previous_state = state_;
    task.id = state_.next_id;
    task.next_run_at = 0;
    task.last_run_at = 0;
    task.last_status_code = 0;
    task.last_error.clear();
    if (time_synchronized_.load(std::memory_order_acquire)) {
        std::string cron_error;
        const std::optional<CronExpression> expression =
            CronExpression::parse(task.cron_expression, cron_error);
        if (expression.has_value()) {
            task.next_run_at = expression->next_occurrence(
                                   unix_time(), state_.settings.timezone_offset_minutes)
                                   .value_or(0);
        }
    }

    state_.tasks.push_back(task);
    if (state_.next_id == std::numeric_limits<std::uint32_t>::max()) {
        state_.next_id = 1;
    } else {
        state_.next_id += 1;
    }

    const esp_err_t save_result = save_state_locked(state_);
    if (save_result != ESP_OK) {
        state_ = previous_state;
        return save_result;
    }

    created = task;
    return ESP_OK;
}

esp_err_t SchedulerService::update_task(std::uint32_t id, const ScheduledTask& task) {
    std::string error_message;
    const esp_err_t validation_result = validate_task(task, error_message);
    if (validation_result != ESP_OK) {
        ESP_LOGW(tag, "Rejected task update: %s", error_message.c_str());
        return validation_result;
    }

    std::lock_guard<std::mutex> lock(state_mutex_);
    const auto iterator = std::find_if(
        state_.tasks.begin(), state_.tasks.end(),
        [id](const ScheduledTask& candidate) { return candidate.id == id; });
    if (iterator == state_.tasks.end()) {
        return ESP_ERR_NOT_FOUND;
    }

    const PersistedState previous_state = state_;
    ScheduledTask updated = *iterator;
    updated.name = task.name;
    updated.url = task.url;
    updated.method = task.method;
    updated.body = task.body;
    updated.headers = task.headers;
    updated.cron_expression = task.cron_expression;
    updated.enabled = task.enabled;
    updated.next_run_at = 0;

    if (updated.enabled && time_synchronized_.load(std::memory_order_acquire)) {
        std::string cron_error;
        const std::optional<CronExpression> expression =
            CronExpression::parse(updated.cron_expression, cron_error);
        if (expression.has_value()) {
            updated.next_run_at = expression->next_occurrence(
                                      unix_time(), state_.settings.timezone_offset_minutes)
                                      .value_or(0);
        }
    }

    *iterator = updated;
    const esp_err_t save_result = save_state_locked(state_);
    if (save_result != ESP_OK) {
        state_ = previous_state;
        return save_result;
    }
    return ESP_OK;
}

esp_err_t SchedulerService::delete_task(std::uint32_t id) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    const auto iterator = std::find_if(
        state_.tasks.begin(), state_.tasks.end(),
        [id](const ScheduledTask& candidate) { return candidate.id == id; });
    if (iterator == state_.tasks.end()) {
        return ESP_ERR_NOT_FOUND;
    }

    const PersistedState previous_state = state_;
    state_.tasks.erase(iterator);
    const esp_err_t save_result = save_state_locked(state_);
    if (save_result != ESP_OK) {
        state_ = previous_state;
        return save_result;
    }
    return ESP_OK;
}

esp_err_t SchedulerService::enqueue_run(std::uint32_t id) {
    if (!modules_.enabled("cron")) {
        return ESP_ERR_INVALID_STATE;
    }

    std::lock_guard<std::mutex> lock(state_mutex_);
    const bool exists = std::any_of(
        state_.tasks.begin(), state_.tasks.end(),
        [id](const ScheduledTask& candidate) { return candidate.id == id; });
    if (!exists) {
        return ESP_ERR_NOT_FOUND;
    }
    if (std::find(pending_runs_.begin(), pending_runs_.end(), id) != pending_runs_.end()) {
        return ESP_ERR_INVALID_STATE;
    }

    pending_runs_.push_back(id);
    return ESP_OK;
}

bool SchedulerService::run_pending(std::uint32_t id) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return std::find(pending_runs_.begin(), pending_runs_.end(), id) != pending_runs_.end();
}

SchedulerSettings SchedulerService::settings() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return state_.settings;
}

esp_err_t SchedulerService::update_settings(const SchedulerSettings& settings) {
    if (settings.timezone_offset_minutes < minimum_timezone_offset_minutes_ ||
        settings.timezone_offset_minutes > maximum_timezone_offset_minutes_) {
        return ESP_ERR_INVALID_ARG;
    }

    std::lock_guard<std::mutex> lock(state_mutex_);
    const PersistedState previous_state = state_;
    state_.settings = settings;
    if (time_synchronized_.load(std::memory_order_acquire)) {
        refresh_next_runs_locked(unix_time());
    }
    const esp_err_t save_result = save_state_locked(state_);
    if (save_result != ESP_OK) {
        state_ = previous_state;
        return save_result;
    }
    return ESP_OK;
}

bool SchedulerService::time_synchronized() const noexcept {
    return time_synchronized_.load(std::memory_order_acquire);
}

std::int64_t SchedulerService::unix_time() const noexcept {
    const time_t current_time = std::time(nullptr);
    return current_time > 0 ? static_cast<std::int64_t>(current_time) : 0;
}

void SchedulerService::task_entry(void* argument) noexcept {
    auto* service = static_cast<SchedulerService*>(argument);
    if (service != nullptr) {
        service->run_loop();
    }
    vTaskDelete(nullptr);
}

void SchedulerService::sntp_event_handler(void* argument, esp_event_base_t event_base,
                                           int32_t event_id, void* event_data) noexcept {
    auto* service = static_cast<SchedulerService*>(argument);
    if (service == nullptr || event_base != NETIF_SNTP_EVENT ||
        event_id != NETIF_SNTP_TIME_SYNC) {
        return;
    }
    service->handle_time_sync();
}

void SchedulerService::run_loop() noexcept {
    while (running_.load(std::memory_order_acquire)) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        execute_pending_run();

        if (!modules_.enabled("cron")) {
            suspend_scheduled_runs();
            continue;
        }
        if (!time_synchronized_.load(std::memory_order_acquire)) {
            continue;
        }

        std::vector<ScheduledTask> due_tasks;
        collect_due_tasks(unix_time(), due_tasks);
        for (const ScheduledTask& due_task : due_tasks) {
            TaskExecutionResult result = execute_task(due_task);
            record_execution(due_task.id, result);
        }
    }
}

bool SchedulerService::suspend_scheduled_runs() {
    std::lock_guard<std::mutex> lock(state_mutex_);
    bool changed = false;
    for (ScheduledTask& task : state_.tasks) {
        if (task.next_run_at != 0) {
            task.next_run_at = 0;
            changed = true;
        }
    }
    if (!changed) {
        return false;
    }

    const esp_err_t save_result = save_state_locked(state_);
    if (save_result != ESP_OK) {
        ESP_LOGW(tag, "Unable to persist the suspended run times: %s",
                 esp_err_to_name(save_result));
    }
    return true;
}

bool SchedulerService::execute_pending_run() {
    std::uint32_t id = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (pending_runs_.empty()) {
            return false;
        }
        id = pending_runs_.front();
    }

    const std::optional<ScheduledTask> task = this->task(id);
    if (task.has_value()) {
        const TaskExecutionResult result = execute_task(*task);
        record_execution(id, result);
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        pending_runs_.erase(
            std::remove(pending_runs_.begin(), pending_runs_.end(), id), pending_runs_.end());
    }
    return true;
}

void SchedulerService::handle_time_sync() noexcept {
    time_synchronized_.store(true, std::memory_order_release);
    ESP_LOGI(tag, "System time synchronized");

    std::lock_guard<std::mutex> lock(state_mutex_);
    refresh_next_runs_locked(unix_time());
    const esp_err_t save_result = save_state_locked(state_);
    if (save_result != ESP_OK) {
        ESP_LOGW(tag, "Unable to persist scheduled run times: %s",
                 esp_err_to_name(save_result));
    }
}

void SchedulerService::refresh_next_runs_locked(std::int64_t now) {
    for (ScheduledTask& task : state_.tasks) {
        task.next_run_at = 0;
        if (!task.enabled) {
            continue;
        }

        std::string error_message;
        const std::optional<CronExpression> expression =
            CronExpression::parse(task.cron_expression, error_message);
        if (!expression.has_value()) {
            ESP_LOGW(tag, "Task %u has an invalid cron expression: %s", task.id,
                     error_message.c_str());
            continue;
        }
        task.next_run_at = expression->next_occurrence(
                               now, state_.settings.timezone_offset_minutes)
                               .value_or(0);
    }
}

void SchedulerService::collect_due_tasks(std::int64_t now,
                                          std::vector<ScheduledTask>& due_tasks) {
    due_tasks.clear();
    std::lock_guard<std::mutex> lock(state_mutex_);
    bool state_changed = false;

    for (ScheduledTask& task : state_.tasks) {
        if (!task.enabled) {
            continue;
        }
        if (task.next_run_at == 0) {
            std::string error_message;
            const std::optional<CronExpression> expression =
                CronExpression::parse(task.cron_expression, error_message);
            if (expression.has_value()) {
                task.next_run_at = expression->next_occurrence(
                                       now, state_.settings.timezone_offset_minutes)
                                       .value_or(0);
                state_changed = true;
            }
        }
        if (task.next_run_at > 0 && task.next_run_at <= now) {
            due_tasks.push_back(task);
            std::string error_message;
            const std::optional<CronExpression> expression =
                CronExpression::parse(task.cron_expression, error_message);
            if (expression.has_value()) {
                task.next_run_at = expression->next_occurrence(
                                       now, state_.settings.timezone_offset_minutes)
                                       .value_or(0);
                state_changed = true;
            }
        }
    }

    if (state_changed) {
        const esp_err_t save_result = save_state_locked(state_);
        if (save_result != ESP_OK) {
            ESP_LOGW(tag, "Unable to persist next run times: %s",
                     esp_err_to_name(save_result));
        }
    }
}

TaskExecutionResult SchedulerService::execute_task(const ScheduledTask& task) {
    TaskExecutionResult result{};
    result.executed_at = unix_time();

    esp_http_client_config_t configuration{};
    configuration.url = task.url.c_str();
    configuration.method = to_http_client_method(task.method);
    configuration.timeout_ms = request_timeout_ms;
    configuration.user_agent = "ESP32-Cron/1.0";
    configuration.crt_bundle_attach = esp_crt_bundle_attach;

    HttpClientPointer client(esp_http_client_init(&configuration));
    if (!client) {
        result.error_message = "No se pudo iniciar el cliente HTTP";
        return result;
    }

    for (const ScheduledHttpHeader& header : task.headers) {
        const esp_err_t header_result =
            esp_http_client_set_header(client.get(), header.name.c_str(), header.value.c_str());
        if (header_result != ESP_OK) {
            result.error_message = "No se pudo aplicar una cabecera HTTP";
            return result;
        }
    }

    const bool sends_body = task.method == ScheduledHttpMethod::Post ||
                            task.method == ScheduledHttpMethod::Put ||
                            task.method == ScheduledHttpMethod::Patch;
    if (sends_body && !task.body.empty()) {
        const esp_err_t body_result = esp_http_client_set_post_field(
            client.get(), task.body.data(), static_cast<int>(task.body.size()));
        if (body_result != ESP_OK) {
            result.error_message = "No se pudo preparar el cuerpo HTTP";
            return result;
        }
    }

    const esp_err_t perform_result = esp_http_client_perform(client.get());
    if (perform_result != ESP_OK) {
        result.error_message = esp_err_to_name(perform_result);
        return result;
    }

    result.status_code = esp_http_client_get_status_code(client.get());
    result.success = result.status_code >= 200 && result.status_code < 400;
    if (!result.success) {
        result.error_message =
            std::string("El servidor respondió HTTP ") + std::to_string(result.status_code);
    }
    return result;
}

void SchedulerService::record_execution(std::uint32_t id, const TaskExecutionResult& result) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    const auto iterator = std::find_if(
        state_.tasks.begin(), state_.tasks.end(),
        [id](const ScheduledTask& candidate) { return candidate.id == id; });
    if (iterator == state_.tasks.end()) {
        return;
    }

    iterator->last_run_at = result.executed_at;
    iterator->last_status_code = result.status_code;
    iterator->last_error = result.error_message;
    const esp_err_t save_result = save_state_locked(state_);
    if (save_result != ESP_OK) {
        ESP_LOGW(tag, "Unable to persist task result: %s", esp_err_to_name(save_result));
    }
}

esp_err_t SchedulerService::load_state(PersistedState& state) const {
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(nvs_namespace_, NVS_READONLY, &handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        state = PersistedState{};
        return ESP_OK;
    }
    if (result != ESP_OK) {
        return result;
    }

    std::size_t size = 0;
    result = nvs_get_blob(handle, nvs_state_key_, nullptr, &size);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        state = PersistedState{};
        return ESP_OK;
    }
    if (result != ESP_OK || size == 0) {
        nvs_close(handle);
        return result == ESP_OK ? ESP_FAIL : result;
    }

    std::vector<std::uint8_t> serialized(size);
    result = nvs_get_blob(handle, nvs_state_key_, serialized.data(), &size);
    nvs_close(handle);
    if (result != ESP_OK) {
        return result;
    }

    JsonPointer root(cJSON_ParseWithLength(reinterpret_cast<const char*>(serialized.data()),
                                           serialized.size()),
                     &cJSON_Delete);
    if (!root) {
        return ESP_FAIL;
    }

    state.next_id = static_cast<std::uint32_t>(std::max<std::int64_t>(1, json_number(root.get(), "next_id", 1)));
    state.settings.timezone_offset_minutes = static_cast<int>(
        json_number(root.get(), "timezone_offset_minutes", -180));

    const cJSON* tasks = cJSON_GetObjectItemCaseSensitive(root.get(), "tasks");
    const cJSON* task = nullptr;
    cJSON_ArrayForEach(task, tasks) {
        if (!cJSON_IsObject(task)) {
            continue;
        }

        ScheduledTask loaded_task{};
        loaded_task.id = static_cast<std::uint32_t>(json_number(task, "id"));
        loaded_task.name = json_string(task, "name");
        loaded_task.url = json_string(task, "url");
        loaded_task.body = json_string(task, "body");
        loaded_task.cron_expression = json_string(task, "cron_expression");
        loaded_task.enabled = json_bool(task, "enabled", true);
        loaded_task.next_run_at = json_number(task, "next_run_at");
        loaded_task.last_run_at = json_number(task, "last_run_at");
        loaded_task.last_status_code = static_cast<int>(json_number(task, "last_status_code"));
        loaded_task.last_error = json_string(task, "last_error");

        const std::optional<ScheduledHttpMethod> method =
            scheduled_method_from_name(json_string(task, "method", "GET"));
        if (method.has_value()) {
            loaded_task.method = *method;
        }

        const cJSON* headers = cJSON_GetObjectItemCaseSensitive(task, "headers");
        const cJSON* header = nullptr;
        cJSON_ArrayForEach(header, headers) {
            if (cJSON_IsObject(header)) {
                loaded_task.headers.push_back(
                    ScheduledHttpHeader{json_string(header, "name"), json_string(header, "value")});
            }
        }

        std::string validation_error;
        if (loaded_task.id != 0 && validate_task(loaded_task, validation_error) == ESP_OK) {
            state.tasks.push_back(std::move(loaded_task));
            state.next_id = std::max(state.next_id, loaded_task.id + 1);
        }
    }

    return ESP_OK;
}

esp_err_t SchedulerService::save_state_locked(const PersistedState& state) const {
    JsonPointer root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root) {
        return ESP_ERR_NO_MEM;
    }

    cJSON_AddNumberToObject(root.get(), "version", 1);
    cJSON_AddNumberToObject(root.get(), "next_id", state.next_id);
    cJSON_AddNumberToObject(root.get(), "timezone_offset_minutes",
                            state.settings.timezone_offset_minutes);

    cJSON* tasks = cJSON_AddArrayToObject(root.get(), "tasks");
    if (tasks == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    for (const ScheduledTask& task : state.tasks) {
        cJSON* item = cJSON_CreateObject();
        if (item == nullptr) {
            return ESP_ERR_NO_MEM;
        }
        cJSON_AddNumberToObject(item, "id", task.id);
        cJSON_AddStringToObject(item, "name", task.name.c_str());
        cJSON_AddStringToObject(item, "url", task.url.c_str());
        cJSON_AddStringToObject(item, "method", scheduled_method_name(task.method));
        cJSON_AddStringToObject(item, "body", task.body.c_str());
        cJSON_AddStringToObject(item, "cron_expression", task.cron_expression.c_str());
        cJSON_AddBoolToObject(item, "enabled", task.enabled);
        cJSON_AddNumberToObject(item, "next_run_at", static_cast<double>(task.next_run_at));
        cJSON_AddNumberToObject(item, "last_run_at", static_cast<double>(task.last_run_at));
        cJSON_AddNumberToObject(item, "last_status_code", task.last_status_code);
        cJSON_AddStringToObject(item, "last_error", task.last_error.c_str());

        cJSON* headers = cJSON_AddObjectToObject(item, "headers");
        if (headers == nullptr) {
            cJSON_Delete(item);
            return ESP_ERR_NO_MEM;
        }
        for (const ScheduledHttpHeader& header : task.headers) {
            cJSON* header_item = cJSON_CreateObject();
            if (header_item == nullptr) {
                cJSON_Delete(item);
                return ESP_ERR_NO_MEM;
            }
            cJSON_AddStringToObject(header_item, "name", header.name.c_str());
            cJSON_AddStringToObject(header_item, "value", header.value.c_str());
            cJSON_AddItemToObject(headers, header.name.c_str(), header_item);
        }

        cJSON_AddItemToArray(tasks, item);
    }

    char* serialized = cJSON_PrintUnformatted(root.get());
    if (serialized == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(nvs_namespace_, NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_blob(handle, nvs_state_key_, serialized, std::strlen(serialized));
    }
    if (result == ESP_OK) {
        result = nvs_commit(handle);
    }
    nvs_close(handle);
    cJSON_free(serialized);
    return result;
}

esp_err_t SchedulerService::validate_task(const ScheduledTask& task,
                                           std::string& error_message) const {
    if (task.name.empty() || task.name.size() > maximum_name_length_) {
        error_message = "El nombre debe tener entre 1 y 64 caracteres";
        return ESP_ERR_INVALID_ARG;
    }
    if (contains_control_character(task.name)) {
        error_message = "El nombre contiene caracteres no permitidos";
        return ESP_ERR_INVALID_ARG;
    }

    if (task.url.empty() || task.url.size() > maximum_url_length_) {
        error_message = "La URL debe tener entre 1 y 512 caracteres";
        return ESP_ERR_INVALID_ARG;
    }
    if (contains_control_character(task.url) || task.url.find(' ') != std::string::npos) {
        error_message = "La URL contiene caracteres no permitidos";
        return ESP_ERR_INVALID_ARG;
    }
    if (task.url.rfind("http://", 0) != 0 && task.url.rfind("https://", 0) != 0) {
        error_message = "La URL debe comenzar por http:// o https://";
        return ESP_ERR_INVALID_ARG;
    }

    if (task.body.size() > maximum_body_length_) {
        error_message = "El cuerpo no puede superar 512 bytes";
        return ESP_ERR_INVALID_ARG;
    }
    if (contains_disallowed_body_character(task.body)) {
        error_message = "El cuerpo contiene caracteres de control no permitidos";
        return ESP_ERR_INVALID_ARG;
    }

    if (task.cron_expression.empty() || task.cron_expression.size() > maximum_cron_length_) {
        error_message = "La expresión cron debe tener entre 1 y 64 caracteres";
        return ESP_ERR_INVALID_ARG;
    }
    std::string cron_error;
    if (!CronExpression::parse(task.cron_expression, cron_error).has_value()) {
        error_message = cron_error;
        return ESP_ERR_INVALID_ARG;
    }

    if (task.headers.size() > maximum_header_count_) {
        error_message = "No se permiten más de 4 cabeceras";
        return ESP_ERR_INVALID_ARG;
    }
    for (std::size_t index = 0; index < task.headers.size(); index += 1) {
        const ScheduledHttpHeader& header = task.headers[index];
        if (!valid_header_name(header.name) || header.name.size() > maximum_header_name_length_) {
            error_message = "Una cabecera HTTP tiene un nombre no válido";
            return ESP_ERR_INVALID_ARG;
        }
        if (header.value.size() > maximum_header_value_length_ ||
            contains_control_character(header.value)) {
            error_message = "Una cabecera HTTP tiene un valor no válido";
            return ESP_ERR_INVALID_ARG;
        }
        for (std::size_t comparison = 0; comparison < index; comparison += 1) {
            if (task.headers[comparison].name.size() == header.name.size() &&
                std::equal(task.headers[comparison].name.begin(),
                           task.headers[comparison].name.end(), header.name.begin(),
                           [](char left, char right) {
                               return std::tolower(static_cast<unsigned char>(left)) ==
                                      std::tolower(static_cast<unsigned char>(right));
                           })) {
                error_message = "No se permiten cabeceras HTTP duplicadas";
                return ESP_ERR_INVALID_ARG;
            }
        }
    }

    return ESP_OK;
}

}  // namespace esp_admin::scheduler
