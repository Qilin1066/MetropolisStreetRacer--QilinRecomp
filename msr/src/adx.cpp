// CRI ADX decoding: adx.hpp.
#include "adx.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace msr {

namespace {
uint32_t be16(const uint8_t* p) { return uint32_t(p[0]) << 8 | p[1]; }
uint32_t be32(const uint8_t* p) { return be16(p) << 16 | be16(p + 2); }
}  // namespace

std::optional<AdxDecoder> AdxDecoder::open(std::span<const uint8_t> adx, std::string& why) {
    if (adx.size() < 0x14 || adx[0] != 0x80 || adx[1] != 0x00) return why = "not an ADX stream", std::nullopt;
    const uint32_t data = be16(&adx[2]) + 4;
    const unsigned encoding = adx[4], block = adx[5], bits = adx[6], channels = adx[7];
    const uint32_t rate = be32(&adx[8]), samples = be32(&adx[12]), highpass = be16(&adx[16]);
    if (encoding != 3 || bits != 4 || block < 3 || channels < 1 || channels > 2)
        return why = "an ADX stream this decoder doesn't do (only encoding 3, 4-bit, one or two channels)", std::nullopt;
    if (rate == 0 || rate > 192000 || highpass > rate / 2) return why = "invalid ADX sample rate or high-pass frequency", std::nullopt;
    if (samples == 0) return why = "an ADX stream without samples", std::nullopt;
    if (data < 0x14 || data > adx.size()) return why = "an ADX stream shorter than its header", std::nullopt;
    // Flags 0x08 and 0x09 (byte 0x13): an encrypted stream, which decoded as loud noise.
    if (adx[0x13] == 0x08 || adx[0x13] == 0x09) return why = "an encrypted ADX stream", std::nullopt;
    // The prediction coefficients, from the high-pass frequency.
    const double a = std::numbers::sqrt2 - std::cos(2.0 * std::numbers::pi * highpass / rate);
    const double b = std::numbers::sqrt2 - 1.0;
    const double c = (a - std::sqrt((a + b) * (a - b))) / b;
    const uint32_t per_block = (block - 2) * 8 / bits;
    const uint64_t blocks = (uint64_t(samples) + per_block - 1) / per_block;
    // A stream cut short (its last block a byte short, say) plays the whole frames it has, rather
    // than none at all: the intro was silent.
    uint32_t playable = samples;
    if (const uint64_t frame = uint64_t{block} * channels; blocks * frame > adx.size() - data) {
        const uint64_t whole = (adx.size() - data) / frame;
        if (whole == 0) return why = "an ADX stream that ends before its first sample", std::nullopt;
        playable = static_cast<uint32_t>(std::min<uint64_t>(samples, whole * per_block));
    }

    AdxDecoder decoder;
    decoder.data_ = adx;
    decoder.at_ = data;
    decoder.remaining_ = playable;
    decoder.per_block_ = per_block;
    decoder.block_ = block;
    decoder.channels_ = channels;
    decoder.rate_ = rate;
    decoder.c1_ = 2.0 * c;
    decoder.c2_ = -c * c;
    why.clear();
    return decoder;
}

size_t AdxDecoder::read(std::span<int16_t> stereo) {
    const size_t frames = std::min<size_t>(remaining_, stereo.size() / 2);
    for (size_t done = 0; done < frames;) {
        // A frame whose scale has its top bit set is CRI's end of stream (0x8001): the sound ends
        // there, rather than decoding the marker as a full-scale burst of noise.
        if (sample_ == 0 && (be16(data_.data() + at_) & 0x8000u)) {
            remaining_ = 0;
            return done;
        }
        const auto run = static_cast<uint32_t>(std::min<size_t>(frames - done, per_block_ - sample_));
        for (unsigned ch = 0; ch < channels_; ++ch) {
            const uint8_t* block = data_.data() + at_ + size_t{block_} * ch;
            const double scale = be16(block);
            auto& history = history_[ch];
            for (uint32_t i = 0; i < run; ++i) {
                const uint32_t index = sample_ + i;
                const unsigned nibble = (block[2 + index / 2] >> ((index & 1u) ? 0 : 4)) & 15u;
                const int error = nibble >= 8 ? int(nibble) - 16 : int(nibble);
                const double sample = error * scale + c1_ * history[0] + c2_ * history[1];
                // The prediction goes on from the sample as output, held to 16 bits (as FFmpeg's
                // and vgmstream's ADX decoders do): after a clipped sample, the unclipped value
                // would carry the overshoot into every sample after it.
                const double clipped = std::clamp(sample, -32768.0, 32767.0);
                history[1] = history[0];
                history[0] = clipped;
                const size_t at = (done + i) * 2;
                const auto pcm = static_cast<int16_t>(std::lround(clipped));
                stereo[at + ch] = pcm;
                if (channels_ == 1) stereo[at + 1] = pcm;
            }
        }
        done += run;
        sample_ += run;
        if (sample_ == per_block_) {
            sample_ = 0;
            at_ += size_t{block_} * channels_;
        }
    }
    remaining_ -= static_cast<uint32_t>(frames);
    return frames;
}

bool decode_adx(std::span<const uint8_t> adx, Pcm& out, std::string& why) {
    auto decoder = AdxDecoder::open(adx, why);
    if (!decoder) return false;
    Pcm decoded{decoder->rate(), std::vector<int16_t>(size_t{decoder->remaining()} * 2)};
    // A CRI end marker can leave part of the PCM buffer unwritten.
    const auto written = static_cast<std::ptrdiff_t>(decoder->read(decoded.left_right) * 2);
    decoded.left_right.erase(decoded.left_right.begin() + written, decoded.left_right.end());
    out = std::move(decoded);
    return true;
}

}  // namespace msr
