#include "hle/save_system.h"

namespace hle::save {

SaveStatus StubSaveSystem::set_active_user(uint32_t /*user_index*/) {
    // TODO: bind offline profile/user context and select default content device.
    return SaveStatus::NotSupported;
}

SaveStatus StubSaveSystem::enumerate_slots(std::vector<SaveSlotInfo>& out) {
    out.clear();
    // TODO: enumerate XamContent containers/save slots for active user.
    return SaveStatus::NotSupported;
}

SaveStatus StubSaveSystem::create_slot(std::string_view /*name*/) {
    // TODO: create content container/slot via FS/XContent layer.
    return SaveStatus::NotSupported;
}

SaveStatus StubSaveSystem::read_slot(std::string_view /*name*/, std::vector<uint8_t>& out_data) {
    out_data.clear();
    return SaveStatus::NotSupported;
}

SaveStatus StubSaveSystem::write_slot(std::string_view /*name*/, const uint8_t* /*data*/, size_t /*size*/) {
    // TODO: atomic write + flush semantics.
    return SaveStatus::NotSupported;
}

SaveStatus StubSaveSystem::delete_slot(std::string_view /*name*/) {
    return SaveStatus::NotSupported;
}

SaveStatus StubSaveSystem::flush() {
    // TODO: flush pending save data/containers.
    return SaveStatus::NotSupported;
}

} // namespace hle::save