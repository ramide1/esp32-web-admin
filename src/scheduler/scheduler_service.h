#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "esp_err.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "modules/module_service.h"

namespace esp_admin::scheduler {

enum class ScheduledHttpMethod {
    Get,
    Post,
    Put,
    Patch,
    Delete,
};

struct ScheduledHttpHeader {
    std::string name;
    std::string value;
};

struct ScheduledTask {
    std::uint32_t id{};
    std::string name;
    std::string url;
    ScheduledHttpMethod method{ScheduledHttpMethod::Get};
    std::string body;
    std::vector<ScheduledHttpHeader> headers;
    std::string cron_expression;
    bool enabled{true};
    std::int64_t next_run_at{};
    std::int64_t last_run_at{};
    int last_status_code{};
    std::string last_error;
};

struct SchedulerSettings {
    int timezone_offset_minutes{-180};
};

struct TaskExecutionResult {
    bool success{false};
    int status_code{};
    std::string error_message;
    std::int64_t executed_at{};
};

const char* scheduled_method_name(ScheduledHttpMethod method) noexcept;
std::optional<ScheduledHttpMethod> scheduled_method_from_name(const std::string& name);

class SchedulerService {
public:
    explicit SchedulerService(const modules::ModuleService& modules);
    ~SchedulerService();

    SchedulerService(const SchedulerService&) = delete;
    SchedulerService& operator=(SchedulerService&) = delete;

    esp_err_t start();
    esp_err_t stop();

    std::vector<ScheduledTask> tasks() const;
    std::optional<ScheduledTask> task(std::uint32_t id) const;
    esp_err_t create_task(ScheduledTask task, ScheduledTask& created);
    esp_err_t update_task(std::uint32_t id, const ScheduledTask& task);
    esp_err_t delete_task(std::uint32_t id);

    esp_err_t enqueue_run(std::uint32_t id);
    bool run_pending(std::uint32_t id) const;

    SchedulerSettings settings() const;
    esp_err_t update_settings(const SchedulerSettings& settings);

    bool time_synchronized() const noexcept;
    std::int64_t unix_time() const noexcept;
    esp_err_t validate_task(const ScheduledTask& task, std::string& error_message) const;

private:
    static constexpr const char* nvs_namespace_ = "scheduler";
    static constexpr const char* nvs_state_key_ = "state";
    static constexpr std::size_t maximum_task_count_ = 8;
    static constexpr std::size_t maximum_name_length_ = 64;
    static constexpr std::size_t maximum_url_length_ = 512;
    static constexpr std::size_t maximum_body_length_ = 512;
    static constexpr std::size_t maximum_cron_length_ = 64;
    static constexpr std::size_t maximum_header_count_ = 4;
    static constexpr std::size_t maximum_header_name_length_ = 64;
    static constexpr std::size_t maximum_header_value_length_ = 128;
    static constexpr int minimum_timezone_offset_minutes_ = -720;
    static constexpr int maximum_timezone_offset_minutes_ = 840;

    struct PersistedState {
        std::uint32_t next_id{1};
        SchedulerSettings settings{};
        std::vector<ScheduledTask> tasks;
    };

    static void task_entry(void* argument) noexcept;
    static void sntp_event_handler(void* argument, esp_event_base_t event_base,
                                    int32_t event_id, void* event_data) noexcept;

    void run_loop() noexcept;
    void handle_time_sync() noexcept;
    void refresh_next_runs_locked(std::int64_t now);
    void collect_due_tasks(std::int64_t now, std::vector<ScheduledTask>& due_tasks);
    bool suspend_scheduled_runs();
    bool execute_pending_run();
    TaskExecutionResult execute_task(const ScheduledTask& task);
    void record_execution(std::uint32_t id, const TaskExecutionResult& result);

    esp_err_t load_state(PersistedState& state) const;
    esp_err_t save_state_locked(const PersistedState& state) const;

    const modules::ModuleService& modules_;
    mutable std::mutex state_mutex_;
    PersistedState state_{};
    std::vector<std::uint32_t> pending_runs_;
    std::atomic_bool running_{false};
    std::atomic_bool time_synchronized_{false};
    TaskHandle_t task_{nullptr};
    esp_event_handler_instance_t sntp_event_handler_{nullptr};
};

}  // namespace esp_admin::scheduler
