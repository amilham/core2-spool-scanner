#pragma once

#include <cstddef>
#include <string>
#include <vector>

// All methods run on the Arduino loop task; BLE callbacks queue commands.
class Inventory {
public:
    bool begin(std::string& error);
    bool format(std::string& error);
    // Routine inventory reset preserves the catalog and updater ownership.
    bool clear(std::string& error);
    bool ready() const { return ready_; }
    bool save(const std::string& json, bool& added, std::string& error);
    // Registration counts the initial pending scan once. Editing an existing
    // registration retains its physical scan count.
    bool registerTag(const std::string& json, bool& added, std::string& error);
    size_t count() const { return count_; }
    // Checked export snapshot. Failure is distinct from an empty inventory.
    bool snapshotIds(std::vector<std::string>& ids, std::string& error) const;
    std::vector<std::string> listIds() const;
    bool readRecord(const std::string& id, std::string& json, std::string& error) const;

private:
    bool ready_ = false;
    size_t count_ = 0;
    bool recount(std::string& error);
    bool reconcilePromotions(std::string& error);
    bool saveType2(const std::string& json, bool countScan, bool& added, std::string& error);
};
