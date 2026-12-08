// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <ArduinoJson.h>
#include <cstddef>
#include <cstdint>
#include <string>

// Large catalog documents use Core2 PSRAM; the same implementation is tested
// against a host filesystem and allocator.
class CatalogAllocator : public ArduinoJson::Allocator {
public:
    void* allocate(size_t size) override;
    void deallocate(void* pointer) override;
    void* reallocate(void* pointer, size_t size) override;
};

// Call only on the Arduino loop task, after Inventory::begin().
class CatalogManager {
public:
    static constexpr size_t kMaxBytes = 256 * 1024;
    static constexpr size_t kMaxEntries = 2048;
    static constexpr const char* kEmbeddedVersion = "2026.11.22.1";
    CatalogManager();
    bool begin(std::string& warning);
    // The update manager has authenticated the staged bytes before this call.
    // This method validates and durably commits them, retaining the active slot.
    bool install(const std::string& stagedPath, std::string& error);
    bool enrich(std::string& record, std::string& error) const;
    std::string version() const;
    size_t entryCount() const;
    bool hasRuntimeCatalog() const { return active_slot_ >= 0; }

private:
    CatalogAllocator allocator_;
    JsonDocument active_;
    int active_slot_ = -1;
    uint32_t generation_ = 0;
    std::string active_hash_;
};
