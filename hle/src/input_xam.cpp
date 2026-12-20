#include "hle/input_xam.h"

namespace hle::input {

uint32_t StubInputDevice::get_state(uint32_t /*user_index*/, ControllerState& out) {
    // TODO: map host/gamepad backend state to XAM/XInput-compatible structure.
    out = ControllerState{};
    out.connected = false;
    return 0x000003EEu; // ERROR_DEVICE_NOT_CONNECTED placeholder
}

uint32_t StubInputDevice::get_capabilities(uint32_t /*user_index*/, Capabilities& out) {
    out = Capabilities{};
    return 0x000003EEu;
}

uint32_t StubInputDevice::set_state(uint32_t /*user_index*/, uint16_t /*left_motor*/, uint16_t /*right_motor*/) {
    // TODO: rumble/vibration passthrough.
    return 0x000003EEu;
}

} // namespace hle::input