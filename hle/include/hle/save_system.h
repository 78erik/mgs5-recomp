#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hle::save {

enum class SaveStatus : uint32_t {
    Ok = 0,
    NotFound,
    IoError,
    InvalidState,
    NotSupported,
};

struct SaveSlotInfo {
    std::string name;
    std::string container_path; // guest or resolved path (TBD)
    uint64_t size_bytes = 0;
    uint64_t modified_time = 0;
};

// Save system boundary over VFS/XContent with offline profile semantics.
// Intended to back XamContent*/profile flows required for MGS5 single-player persistence.
class ISaveSystem {
public:
    virtual ~ISaveSystem() = default;

    // Offline-safe profile/user binding (stubbed until real XAM user/profile integration).
    virtual SaveStatus set_active_user(uint32_t user_index) = 0;

    virtual SaveStatus enumerate_slots(std::vector<SaveSlotInfo>& out) = 0;
    virtual SaveStatus create_slot(std::string_view name) = 0;
    virtual SaveStatus read_slot(std::string_view name, std::vector<uint8_t>& out_data) = 0;
    virtual SaveStatus write_slot(std::string_view name, const uint8_t* data, size_t size) = 0;
    virtual SaveStatus delete_slot(std::string_view name) = 0;
    virtual SaveStatus flush() = 0;

    // TODO: map to XamContent containers/devices, atomic write/rename strategy,
    // mount/resolve behavior, and corruption guards.
};

class StubSaveSystem final : public ISaveSystem {
public:
    SaveStatus set_active_user(uint32_t user_index) override;
    SaveStatus enumerate_slots(std::vector<SaveSlotInfo>& out) override;
    SaveStatus create_slot(std::string_view name) override;
    SaveStatus read_slot(std::string_view name, std::vector<uint8_t>& out_data) override;
    SaveStatus write_slot(std::string_view name, const uint8_t* data, size_t size) override;
    SaveStatus delete_slot(std::string_view name) override;
    SaveStatus flush() override;
};

} // namespace hle::save