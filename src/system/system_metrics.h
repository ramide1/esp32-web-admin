#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "storage/filesystem_service.h"

namespace esp_admin {

struct PartitionInfo {
    std::string label;
    std::uint32_t type{};
    std::uint32_t subtype{};
    std::uint32_t address{};
    std::uint32_t size{};
};

struct SystemSnapshot {
    std::string chip_model;
    std::uint16_t chip_revision{};
    std::uint8_t core_count{};
    std::uint32_t cpu_frequency_hz{};
    std::array<float, 2> cpu_load_percent{};

    std::size_t heap_total{};
    std::size_t heap_free{};
    std::size_t heap_minimum_free{};
    std::size_t heap_largest_free_block{};

    bool psram_present{};
    std::size_t psram_total{};
    std::size_t psram_free{};

    std::size_t flash_total{};
    StorageUsage littlefs{};

    std::uint64_t uptime_ms{};
    std::uint32_t task_count{};
    std::vector<PartitionInfo> partitions;
};

// Resultado de pedir al firmware que suelte la memoria que puede. El heap del
// ESP32 no se encoge por si solo: lo que se libera son las caches del
// firmware, asi que casi siempre conviene reiniciar el dispositivo.
struct MemoryRelease {
    std::size_t free_before{};
    std::size_t free_after{};
    std::size_t released{};
    std::size_t largest_free_block{};
    std::size_t minimum_free{};
    // El firmware no ha podido devolver memoria apreciable: reiniciar es la
    // unica forma de recuperarla.
    bool restart_advised{false};
};

class SystemMetrics {
public:
    SystemSnapshot collect(const StorageUsage& storage_usage) const;

    // Suelta las caches del firmware y mide el heap antes y despues.
    MemoryRelease release_memory() const;
};

}  // namespace esp_admin
