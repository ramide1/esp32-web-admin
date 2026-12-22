#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "modules/module_service.h"
#include "scheduler/scheduler_service.h"
#include "settings/settings_service.h"
#include "storage/filesystem_service.h"
#include "system/system_metrics.h"

namespace esp_admin::terminal {

struct CommandResult {
    bool ok{true};
    int exit_code{0};
    std::string output;
    // Set by the "clear" command so the web terminal can reset its screen.
    bool clear_screen{false};
};

struct CommandSummary {
    std::string name;
    // Spanish description, used by the "help" command printed in the device.
    std::string description;
    // Key of the translation that describes the command. The web panel
    // resolves it with its own dictionary, so the list stays multilingual.
    std::string description_key;
};

// A small read-mostly command interpreter exposed by the web panel.
//
// There is no shell behind it: the line is split into words and dispatched to
// one of the whitelisted commands below. No pipes, redirections, globbing,
// command substitution or environment expansion are supported, so the device
// never hands the line to a system shell.
class TerminalService {
public:
    TerminalService(SystemMetrics& metrics, FileSystemService& storage,
                    modules::ModuleService& modules,
                    scheduler::SchedulerService& scheduler,
                    settings::SettingsService& settings);

    TerminalService(const TerminalService&) = delete;
    TerminalService& operator=(const TerminalService&) = delete;

    // Runs one command line. Unknown or malformed commands return a result
    // with ok == false and a non-zero exit code.
    CommandResult execute(const std::string& line);

    // The list of supported commands, used by "help" and by the web panel.
    static std::vector<CommandSummary> commands();

private:
    using Arguments = std::vector<std::string>;

    CommandResult run_help() const;
    CommandResult run_echo(const Arguments& arguments) const;
    CommandResult run_clear() const;
    CommandResult run_uptime() const;
    CommandResult run_memory() const;
    CommandResult run_disk() const;
    CommandResult run_system() const;
    CommandResult run_tasks() const;
    CommandResult run_partitions() const;
    CommandResult run_ls(const Arguments& arguments) const;
    CommandResult run_cat(const Arguments& arguments) const;
    CommandResult run_mkdir(const Arguments& arguments) const;
    CommandResult run_rm(const Arguments& arguments) const;
    CommandResult run_modules() const;
    CommandResult run_schedules() const;
    CommandResult run_timezone() const;
    CommandResult run_locale() const;
    CommandResult run_date() const;
    CommandResult run_version() const;

    SystemMetrics& metrics_;
    FileSystemService& storage_;
    modules::ModuleService& modules_;
    scheduler::SchedulerService& scheduler_;
    settings::SettingsService& settings_;
};

}  // namespace esp_admin::terminal
