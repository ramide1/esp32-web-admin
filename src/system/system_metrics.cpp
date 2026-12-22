#include "system/system_metrics.h"

#include <algorithm>

#include "esp_chip_info.h"
#include "esp_clk_tree.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "soc/clk_tree_defs.h"

namespace esp_admin {
namespace {

const char* chip_model_name(esp_chip_model_t model) noexcept {
    switch (model) {
        case CHIP_ESP32:
            return "ESP32";
        case CHIP_ESP32S2:
            return "ESP32-S2";
        case CHIP_ESP32S3:
            return "ESP32-S3";
        case CHIP_ESP32C3:
            return "ESP32-C3";
        case CHIP_ESP32C2:
            return "ESP32-C2";
        case CHIP_ESP32C6:
            return "ESP32-C6";
        case CHIP_ESP32H2:
            return "ESP32-H2";
        default:
            return "ESP32";
    }
}

std::vector<PartitionInfo> collect_partitions() {
    std::vector<PartitionInfo> partitions;
    esp_partition_iterator_t iterator = esp_partition_find(
        ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, nullptr);
    if (iterator == nullptr) {
        return partitions;
    }

    esp_partition_iterator_t current = iterator;
    while (current != nullptr) {
        const esp_partition_t* partition = esp_partition_get(current);
        if (partition != nullptr) {
            partitions.push_back(PartitionInfo{
                .label = partition->label,
                .type = static_cast<std::uint32_t>(partition->type),
                .subtype = static_cast<std::uint32_t>(partition->subtype),
                .address = partition->address,
                .size = partition->size,
            });
        }

        // ESP-IDF releases the iterator automatically when esp_partition_next()
        // reaches the end, so it must not be released a second time here.
        current = esp_partition_next(current);
    }

    return partitions;
}

}  // namespace

SystemSnapshot SystemMetrics::collect(const StorageUsage& storage_usage) const {
    SystemSnapshot snapshot{};

    esp_chip_info_t chip_info{};
    esp_chip_info(&chip_info);
    snapshot.chip_model = chip_model_name(chip_info.model);
    snapshot.chip_revision = chip_info.revision;
    snapshot.core_count = chip_info.cores;

    std::uint32_t cpu_frequency = 0;
    if (esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_CPU,
                                      ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED,
                                      &cpu_frequency) == ESP_OK) {
        snapshot.cpu_frequency_hz = cpu_frequency;
    }

#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    const std::size_t core_count = std::min<std::size_t>(snapshot.core_count,
                                                        snapshot.cpu_load_percent.size());
    for (std::size_t core = 0; core < core_count; ++core) {
        const auto idle_percent = ulTaskGetIdleRunTimePercentForCore(
            static_cast<BaseType_t>(core));
        const float bounded_idle = std::clamp(static_cast<float>(idle_percent), 0.0f, 100.0f);
        snapshot.cpu_load_percent[core] = 100.0f - bounded_idle;
    }
#endif

    snapshot.heap_total = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
    snapshot.heap_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    snapshot.heap_minimum_free = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    snapshot.heap_largest_free_block = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);

    snapshot.psram_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    snapshot.psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    snapshot.psram_present = snapshot.psram_total > 0;

    std::uint32_t flash_size = 0;
    if (esp_flash_get_size(esp_flash_default_chip, &flash_size) == ESP_OK) {
        snapshot.flash_total = flash_size;
    }

    snapshot.littlefs = storage_usage;
    snapshot.uptime_ms = static_cast<std::uint64_t>(esp_timer_get_time() / 1000);
    snapshot.task_count = uxTaskGetNumberOfTasks();
    snapshot.partitions = collect_partitions();

    return snapshot;
}

MemoryRelease SystemMetrics::release_memory() const {
    MemoryRelease result{};
    result.free_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    result.minimum_free = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    result.largest_free_block = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);

    // Se recorre el heap para comprobar su integridad y recalcular los
    // contadores: los bloques libres contiguos se vuelven a fusionar al
    // liberar las reservas del firmware.
    heap_caps_check_integrity_all(false);

    result.free_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    result.largest_free_block = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    result.minimum_free = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    result.released = result.free_after > result.free_before
                          ? result.free_after - result.free_before
                          : 0;
    // El heap del ESP32 no se encoge: sin reiniciar, lo recuperado es
    // testimonial y el panel ofrece el reinicio.
    result.restart_advised = result.released < 8 * 1024;
    return result;
}

}  // namespace esp_admin
