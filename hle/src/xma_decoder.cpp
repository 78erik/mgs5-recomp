#include "hle/xma_decoder.h"

namespace hle::audio {

bool FfmpegXmaDecoder::initialize(uint32_t /*sample_rate*/, uint16_t /*channels*/) {
    // TODO: create FFmpeg/libavcodec XMA decoder context (AVCodec/AVCodecContext),
    // configure parser/packet handling for Xbox 360 XMA frames.
    return false;
}

XmaDecodeResult FfmpegXmaDecoder::decode(const uint8_t* /*data*/, size_t /*size*/) {
    // TODO: feed XMA packet(s), decode to interleaved PCM, track consumed bytes.
    return {};
}

void FfmpegXmaDecoder::reset() {
    // TODO: flush/reset codec state for stream seeks/discontinuities.
}

} // namespace hle::audio