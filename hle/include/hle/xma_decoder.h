#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace hle::audio {

// PCM output from XMA decode (interleaved, signed 16-bit by default).
struct PcmBuffer {
    std::vector<int16_t> samples;
    uint32_t sample_rate = 48000;
    uint16_t channels = 2;
};

struct XmaDecodeResult {
    bool ok = false;
    size_t input_consumed = 0;
    PcmBuffer pcm;
    // TODO: error/status codes, timestamp/frame info.
};

// Narrow decode interface to allow FFmpeg/libavcodec backend and unit-test mocks.
class IXmaDecoder {
public:
    virtual ~IXmaDecoder() = default;

    // Initialize decoder/context for a stream (format params TBD from XMA context).
    virtual bool initialize(uint32_t sample_rate, uint16_t channels) = 0;

    // Decode an XMA packet/chunk into PCM. Threading/streaming semantics TBD.
    virtual XmaDecodeResult decode(const uint8_t* data, size_t size) = 0;

    virtual void reset() = 0;
};

// FFmpeg/libavcodec-backed implementation (Phase 2 target).
class FfmpegXmaDecoder final : public IXmaDecoder {
public:
    bool initialize(uint32_t sample_rate, uint16_t channels) override;
    XmaDecodeResult decode(const uint8_t* data, size_t size) override;
    void reset() override;
};

} // namespace hle::audio