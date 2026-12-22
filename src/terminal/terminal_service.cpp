#include "terminal/terminal_service.h"

#include <cstdio>
#include <cstring>
#include <ctime>

#include "app_config.h"
#include "esp_chip_info.h"
#include "esp_idf_version.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "modules/module_catalog.h"

namespace esp_admin::terminal {
namespace {

constexpr char tag[] = "terminal";

// The maximum amount of bytes that "cat" prints for a single file.
constexpr std::size_t maximum_cat_bytes = 2048;
// The maximum number of arguments accepted by a command.
constexpr std::size_t maximum_argument_count = 16;
// The maximum length of a command line.
constexpr std::size_t maximum_line_length = 512;

std::string format_bytes(std::size_t bytes) {
    constexpr char units[] = {'B', 'K', 'M', 'G'};
    double amount = static_cast<double>(bytes);
    int unit_index = 0;
    while (amount >= 1024.0 && unit_index < 3) {
        amount /= 1024.0;
        ++unit_index;
    }

    char buffer[32];
    if (unit_index == 0) {
        std::snprintf(buffer, sizeof(buffer), "%lu B",
                      static_cast<unsigned long>(bytes));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.1f %cB", amount, units[unit_index]);
    }
    return buffer;
}

std::string format_duration(std::uint64_t milliseconds) {
    const std::uint64_t total_seconds = milliseconds / 1000ULL;
    const std::uint64_t days = total_seconds / 86400ULL;
    const std::uint64_t hours = (total_seconds % 86400ULL) / 3600ULL;
    const std::uint64_t minutes = (total_seconds % 3600ULL) / 60ULL;
    const std::uint64_t seconds = total_seconds % 60ULL;

    char buffer[64];
    if (days > 0) {
        std::snprintf(buffer, sizeof(buffer), "%llud %lluh %llum %llus",
                      static_cast<unsigned long long>(days),
                      static_cast<unsigned long long>(hours),
                      static_cast<unsigned long long>(minutes),
                      static_cast<unsigned long long>(seconds));
    } else if (hours > 0) {
        std::snprintf(buffer, sizeof(buffer), "%lluh %llum %llus",
                      static_cast<unsigned long long>(hours),
                      static_cast<unsigned long long>(minutes),
                      static_cast<unsigned long long>(seconds));
    } else if (minutes > 0) {
        std::snprintf(buffer, sizeof(buffer), "%llum %llus",
                      static_cast<unsigned long long>(minutes),
                      static_cast<unsigned long long>(seconds));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%llus",
                      static_cast<unsigned long long>(seconds));
    }
    return buffer;
}

std::string format_timestamp(std::int64_t unix_time, int offset_minutes) {
    if (unix_time <= 0) {
        return "sin sincronizar";
    }

    const std::time_t shifted = static_cast<std::time_t>(unix_time + offset_minutes * 60);
    std::tm parts{};
    if (gmtime_r(&shifted, &parts) == nullptr) {
        return "sin sincronizar";
    }

    char buffer[48];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &parts);
    return buffer;
}

std::string format_timezone(int offset_minutes) {
    const char sign = offset_minutes < 0 ? '-' : '+';
    const int absolute = offset_minutes < 0 ? -offset_minutes : offset_minutes;
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "UTC%c%02d:%02d", sign, absolute / 60,
                  absolute % 60);
    return buffer;
}

// Splits a command line into words. Single and double quotes group the
// words that follow them; there is no escape processing beyond "\".
std::vector<std::string> tokenize(const std::string& line) {
    std::vector<std::string> arguments;
    std::string current;
    bool in_word = false;
    char quote = '\0';

    for (std::size_t index = 0; index < line.size(); ++index) {
        const char character = line[index];
        if (quote != '\0') {
            if (character == quote) {
                quote = '\0';
            } else if (character == '\\' && quote == '"' && index + 1 < line.size()) {
                current.push_back(line[++index]);
            } else {
                current.push_back(character);
            }
            continue;
        }

        if (character == '\'' || character == '"') {
            quote = character;
            in_word = true;
            continue;
        }
        if (character == '\\' && index + 1 < line.size()) {
            current.push_back(line[++index]);
            in_word = true;
            continue;
        }
        if (character == ' ' || character == '\t') {
            if (in_word) {
                arguments.push_back(current);
                current.clear();
                in_word = false;
            }
            continue;
        }
        current.push_back(character);
        in_word = true;
    }

    if (in_word) {
        arguments.push_back(current);
    }
    return arguments;
}

CommandResult failure(std::string message) {
    CommandResult result;
    result.ok = false;
    result.exit_code = 1;
    result.output = std::move(message);
    return result;
}

}  // namespace

TerminalService::TerminalService(SystemMetrics& metrics, FileSystemService& storage,
                                 modules::ModuleService& modules,
                                 scheduler::SchedulerService& scheduler,
                                 settings::SettingsService& settings)
    : metrics_(metrics),
      storage_(storage),
      modules_(modules),
      scheduler_(scheduler),
      settings_(settings) {}

std::vector<CommandSummary> TerminalService::commands() {
    return {
        {"help", "Muestra esta lista de comandos", "cmd_help"},
        {"echo <texto>", "Repite el texto indicado", "cmd_echo"},
        {"clear", "Limpia la pantalla del terminal", "cmd_clear"},
        {"uptime", "Tiempo de funcionamiento del dispositivo", "cmd_uptime"},
        {"memory", "Uso de la memoria heap y de la PSRAM", "cmd_memory"},
        {"disk", "Uso del sistema de archivos LittleFS", "cmd_disk"},
        {"system", "Resumen del chip, la CPU y la flash", "cmd_system"},
        {"tasks", "Numero de tareas FreeRTOS activas", "cmd_tasks"},
        {"partitions", "Mapa de particiones de la flash", "cmd_partitions"},
        {"ls [ruta]", "Lista el contenido de una carpeta", "cmd_ls"},
        {"cat <ruta>", "Muestra el contenido de un archivo", "cmd_cat"},
        {"mkdir <ruta>", "Crea una carpeta", "cmd_mkdir"},
        {"rm <ruta>", "Elimina un archivo o una carpeta", "cmd_rm"},
        {"modules", "Estado de los modulos del panel", "cmd_modules"},
        {"schedules", "Tareas programadas configuradas", "cmd_schedules"},
        {"timezone", "Desfase horario del programador", "cmd_timezone"},
        {"locale", "Idioma de la interfaz", "cmd_locale"},
        {"date", "Fecha y hora del dispositivo", "cmd_date"},
        {"version", "Version del firmware", "cmd_version"},
    };
}

CommandResult TerminalService::execute(const std::string& line) {
    if (line.size() > maximum_line_length) {
        return failure("La línea es demasiado larga");
    }

    Arguments arguments = tokenize(line);
    if (arguments.empty()) {
        return CommandResult{};
    }

    const std::string& name = arguments.front();
    Arguments rest(arguments.begin() + 1, arguments.end());
    if (rest.size() > maximum_argument_count) {
        return failure("Demasiados argumentos");
    }

    if (name == "help" || name == "?") return run_help();
    if (name == "echo") return run_echo(rest);
    if (name == "clear") return run_clear();
    if (name == "uptime") return run_uptime();
    if (name == "memory") return run_memory();
    if (name == "disk") return run_disk();
    if (name == "system") return run_system();
    if (name == "tasks") return run_tasks();
    if (name == "partitions") return run_partitions();
    if (name == "ls" || name == "dir") return run_ls(rest);
    if (name == "cat" || name == "type") return run_cat(rest);
    if (name == "mkdir") return run_mkdir(rest);
    if (name == "rm" || name == "del") return run_rm(rest);
    if (name == "modules") return run_modules();
    if (name == "schedules" || name == "cron") return run_schedules();
    if (name == "timezone") return run_timezone();
    if (name == "locale") return run_locale();
    if (name == "date") return run_date();
    if (name == "version" || name == "about") return run_version();

    return failure("Comando desconocido: " + name + ". Escribe 'help' para ver la lista.");
}

CommandResult TerminalService::run_help() const {
    std::string output = "Comandos disponibles:\n";
    for (const CommandSummary& summary : commands()) {
        output += "  ";
        output += summary.name;
        output += "\n      ";
        output += summary.description;
        output += "\n";
    }
    output += "No hay shell: no se admiten tuberias, redirecciones ni comodines.";
    return CommandResult{true, 0, std::move(output), false};
}

CommandResult TerminalService::run_echo(const Arguments& arguments) const {
    std::string output;
    for (std::size_t index = 0; index < arguments.size(); ++index) {
        if (index > 0) {
            output += " ";
        }
        output += arguments[index];
    }
    return CommandResult{true, 0, std::move(output), false};
}

CommandResult TerminalService::run_clear() const {
    CommandResult result;
    result.clear_screen = true;
    return result;
}

CommandResult TerminalService::run_uptime() const {
    StorageUsage usage;
    storage_.get_usage(usage);
    const SystemSnapshot snapshot = metrics_.collect(usage);

    std::string output = "Activo ";
    output += format_duration(snapshot.uptime_ms);
    output += "\nCores: ";
    output += std::to_string(snapshot.core_count);
    output += " a ";
    output += std::to_string(snapshot.cpu_frequency_hz / 1000000U);
    output += " MHz";
    return CommandResult{true, 0, std::move(output), false};
}

CommandResult TerminalService::run_memory() const {
    StorageUsage usage;
    storage_.get_usage(usage);
    const SystemSnapshot snapshot = metrics_.collect(usage);

    std::string output = "Heap total:     ";
    output += format_bytes(snapshot.heap_total);
    output += "\nHeap libre:     ";
    output += format_bytes(snapshot.heap_free);
    output += "\nHeap mínimo:    ";
    output += format_bytes(snapshot.heap_minimum_free);
    output += "\nBloque mayor:   ";
    output += format_bytes(snapshot.heap_largest_free_block);
    if (snapshot.psram_present) {
        output += "\nPSRAM total:    ";
        output += format_bytes(snapshot.psram_total);
        output += "\nPSRAM libre:    ";
        output += format_bytes(snapshot.psram_free);
    }
    return CommandResult{true, 0, std::move(output), false};
}

CommandResult TerminalService::run_disk() const {
    StorageUsage usage;
    const esp_err_t result = storage_.get_usage(usage);
    if (result != ESP_OK) {
        return failure("No se pudo consultar el uso de LittleFS");
    }

    std::string output = "LittleFS total: ";
    output += format_bytes(usage.total_bytes);
    output += "\nLittleFS usado: ";
    output += format_bytes(usage.used_bytes);
    output += "\nLittleFS libre: ";
    output += format_bytes(usage.free_bytes);
    return CommandResult{true, 0, std::move(output), false};
}

CommandResult TerminalService::run_system() const {
    StorageUsage usage;
    storage_.get_usage(usage);
    const SystemSnapshot snapshot = metrics_.collect(usage);

    std::string output = "Chip:      ";
    output += snapshot.chip_model;
    output += " rev ";
    output += std::to_string(snapshot.chip_revision);
    output += "\nCores:     ";
    output += std::to_string(snapshot.core_count);
    output += " a ";
    output += std::to_string(snapshot.cpu_frequency_hz / 1000000U);
    output += " MHz\nCarga CPU: N0 ";
    output += std::to_string(static_cast<int>(snapshot.cpu_load_percent[0]));
    output += "% N1 ";
    output += std::to_string(static_cast<int>(snapshot.cpu_load_percent[1]));
    output += "%\nFlash:     ";
    output += format_bytes(snapshot.flash_total);
    output += "\nTareas:    ";
    output += std::to_string(snapshot.task_count);
    return CommandResult{true, 0, std::move(output), false};
}

CommandResult TerminalService::run_tasks() const {
    StorageUsage usage;
    storage_.get_usage(usage);
    const SystemSnapshot snapshot = metrics_.collect(usage);

    std::string output = "Tareas FreeRTOS activas: ";
    output += std::to_string(uxTaskGetNumberOfTasks());
    output += "\nTareas reportadas:        ";
    output += std::to_string(snapshot.task_count);
    return CommandResult{true, 0, std::move(output), false};
}

CommandResult TerminalService::run_partitions() const {
    StorageUsage usage;
    storage_.get_usage(usage);
    const SystemSnapshot snapshot = metrics_.collect(usage);

    std::string output = "Etiqueta      Offset      Tamano";
    for (const PartitionInfo& partition : snapshot.partitions) {
        char row[64];
        std::snprintf(row, sizeof(row), "%-12s %10llu %10lu", partition.label.c_str(),
                      static_cast<unsigned long long>(partition.address),
                      static_cast<unsigned long>(partition.size));
        output += "\n";
        output += row;
    }
    return CommandResult{true, 0, std::move(output), false};
}

CommandResult TerminalService::run_ls(const Arguments& arguments) const {
    const std::string path = arguments.empty() ? std::string{} : arguments.front();

    // Los datos privados de los modulos (el area privada del firmware y el
    // directorio de datos de cada paquete) no se listan: el gestor de
    // archivos tampoco los muestra.
    if (modules::ModuleCatalog::is_private_data_path(path)) {
        return failure("'" + path + "' esta protegido y no se puede listar");
    }

    std::vector<FileInfo> entries;
    const esp_err_t result = storage_.list_directory(path, entries);
    if (result != ESP_OK) {
        return failure("No se pudo listar '" + path + "'");
    }

    if (entries.empty()) {
        return CommandResult{true, 0, "(carpeta vacia)", false};
    }

    std::string output;
    for (const FileInfo& entry : entries) {
        output += entry.directory ? "d " : "- ";
        output += entry.name;
        if (!entry.directory) {
            output += "  ";
            output += format_bytes(entry.size);
        }
        output += "\n";
    }
    return CommandResult{true, 0, std::move(output), false};
}

CommandResult TerminalService::run_cat(const Arguments& arguments) const {
    if (arguments.empty()) {
        return failure("Falta el nombre del archivo");
    }

    // Los datos privados de los modulos solo se leen desde su propia seccion.
    if (modules::ModuleCatalog::is_private_data_path(arguments.front())) {
        return failure("'" + arguments.front() + "' esta protegido y no se puede leer");
    }

    // El fichero se lee entero con el almacenamiento bloqueado.
    const auto storage_guard = storage_.lock();

    std::FILE* file = nullptr;
    std::size_t size = 0;
    const esp_err_t result = storage_.open_file(arguments.front(), file, size);
    if (result != ESP_OK || file == nullptr) {
        return failure("No se pudo abrir '" + arguments.front() + "'");
    }

    const std::size_t to_read = size < maximum_cat_bytes ? size : maximum_cat_bytes;
    std::string content;
    content.resize(to_read);
    const std::size_t read = to_read == 0 ? 0 : std::fread(content.data(), 1, to_read, file);
    std::fclose(file);
    content.resize(read);

    if (size > maximum_cat_bytes) {
        content += "\n... (archivo truncado, ";
        content += std::to_string(size);
        content += " bytes en total)";
    }
    return CommandResult{true, 0, std::move(content), false};
}

CommandResult TerminalService::run_mkdir(const Arguments& arguments) const {
    if (arguments.empty()) {
        return failure("Falta el nombre de la carpeta");
    }

    // Los datos privados de los modulos no se tocan desde el terminal.
    if (modules::ModuleCatalog::is_private_data_path(arguments.front())) {
        return failure("'" + arguments.front() + "' esta protegido y no se puede modificar");
    }

    const esp_err_t result = storage_.create_directory(arguments.front());
    if (result == ESP_OK) {
        return CommandResult{true, 0, "Carpeta creada: " + arguments.front(), false};
    }
    return failure("No se pudo crear '" + arguments.front() + "'");
}

CommandResult TerminalService::run_rm(const Arguments& arguments) const {
    if (arguments.empty()) {
        return failure("Falta la ruta a eliminar");
    }

    const esp_err_t result = storage_.delete_entry(arguments.front());
    if (result == ESP_OK) {
        return CommandResult{true, 0, "Eliminado: " + arguments.front(), false};
    }
    if (result == ESP_ERR_NOT_SUPPORTED) {
        return failure("'" + arguments.front() + "' esta protegido y no se puede eliminar");
    }
    if (result == ESP_ERR_NOT_FOUND) {
        return failure("No existe: " + arguments.front());
    }
    return failure("No se pudo eliminar '" + arguments.front() + "'");
}

CommandResult TerminalService::run_modules() const {
    const std::vector<modules::ModuleDescriptor> descriptors = modules_.modules();
    if (descriptors.empty()) {
        return CommandResult{true, 0, "No hay modulos registrados", false};
    }

    std::string output;
    for (const modules::ModuleDescriptor& descriptor : descriptors) {
        output += descriptor.enabled ? "[x] " : "[ ] ";
        output += descriptor.id;
        if (descriptor.required) {
            output += " (obligatorio)";
        }
        output += "\n";
    }
    return CommandResult{true, 0, std::move(output), false};
}

CommandResult TerminalService::run_schedules() const {
    const std::vector<scheduler::ScheduledTask> tasks = scheduler_.tasks();
    if (tasks.empty()) {
        return CommandResult{true, 0, "No hay tareas programadas", false};
    }

    std::string output;
    for (const scheduler::ScheduledTask& task : tasks) {
        output += std::to_string(task.id);
        output += "  ";
        output += task.name;
        output += "  [";
        output += task.enabled ? "activa" : "pausada";
        output += "]  ";
        output += task.cron_expression;
        output += "  ";
        output += scheduler::scheduled_method_name(task.method);
        output += "\n";
    }
    return CommandResult{true, 0, std::move(output), false};
}

CommandResult TerminalService::run_timezone() const {
    const scheduler::SchedulerSettings settings = scheduler_.settings();
    std::string output = "Desfase: ";
    output += std::to_string(settings.timezone_offset_minutes);
    output += " minutos (";
    output += format_timezone(settings.timezone_offset_minutes);
    output += ")";
    return CommandResult{true, 0, std::move(output), false};
}

CommandResult TerminalService::run_locale() const {
    std::string output = "Idioma: ";
    output += settings_.locale();
    output += "\nDisponibles: ";
    for (const std::string& locale : settings::SettingsService::available_locales()) {
        output += locale;
        output += " ";
    }
    return CommandResult{true, 0, std::move(output), false};
}

CommandResult TerminalService::run_date() const {
    const scheduler::SchedulerSettings settings = scheduler_.settings();
    std::string output = format_timestamp(scheduler_.unix_time(),
                                          settings.timezone_offset_minutes);
    output += " (";
    output += format_timezone(settings.timezone_offset_minutes);
    output += ")";
    output += "\nSincronizado: ";
    output += scheduler_.time_synchronized() ? "si" : "no";
    return CommandResult{true, 0, std::move(output), false};
}

CommandResult TerminalService::run_version() const {
    std::string output = config::site_name;
    output += " - panel de administracion local\n";
    output += "ESP-IDF: ";
    output += esp_get_idf_version();
    return CommandResult{true, 0, std::move(output), false};
}

}  // namespace esp_admin::terminal
