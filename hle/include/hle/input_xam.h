#pragma once

#include <cstdint>

namespace hle::input {

// Mirrors key fields used by XINPUT/XAM state paths (layout/flags TBD against runtime).
struct ControllerState {
    uint16_t buttons = 0;
    uint8_t left_trigger = 0;
    uint8_t right_trigger = 0;
    int16_t thumb_lx = 0;
    int16_t thumb_ly = 0;
    int16_t thumb_rx = 0;
    int16_t thumb_ry = 0;
    uint32_t packet_number = 0;
    bool connected = false;
};

struct Capabilities {
    uint8_t type = 0;
    uint8_t sub_type = 0;
    uint16_t flags = 0;
    // TODO: vibration/motor capabilities, full XINPUT_CAPABILITIES parity.
};

class IInputDevice {
public:
    virtual ~IInputDevice() = default;

    // user_index: 0..N-1 (Xbox users/ports). Returns platform/status code TBD.
    virtual uint32_t get_state(uint32_t user_index, ControllerState& out) = 0;
    virtual uint32_t get_capabilities(uint32_t user_index, Capabilities& out) = 0;
    virtual uint32_t set_state(uint32_t user_index, uint16_t left_motor, uint16_t right_motor) = 0;

    // Keystroke path for XamInputGetKeystrokeEx (TODO).
};

class StubInputDevice final : public IInputDevice {
public:
    uint32_t get_state(uint32_t user_index, ControllerState& out) override;
    uint32_t get_capabilities(uint32_t user_index, Capabilities& out) override;
    uint32_t set_state(uint32_t user_index, uint16_t left_motor, uint16_t right_motor) override;
};

} // namespace hle::input