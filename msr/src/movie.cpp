// The intro movie: movie.hpp.
#include "movie.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include "adx.hpp"
#include "maple.hpp"
#include "movie_end.hpp"
#include <cstddef>
#include <cstdint>
#include <cstdio>  // pl_mpeg.h uses size_t and FILE without including them

#include "pl_mpeg.h"
#include "qilin/host/audio.hpp"
#include "system.hpp"
#include "video.hpp"

namespace msr {

namespace rt = qilin::rt;

namespace {

// The sound: stream 0xC0's packets, in order, are one ADX stream.
std::vector<uint8_t> movie_sound(std::vector<uint8_t>& sfd) {
    plm_buffer_t* buffer = plm_buffer_create_with_memory(sfd.data(), sfd.size(), 0);
    if (!buffer) return {};
    const std::unique_ptr<plm_demux_t, decltype(&plm_demux_destroy)> demux(plm_demux_create(buffer, 1), plm_demux_destroy);
    if (!demux) {
        plm_buffer_destroy(buffer);
        return {};
    }
    std::vector<uint8_t> adx;
    while (plm_packet_t* p = plm_demux_decode(demux.get()))
        if (p->type == PLM_DEMUX_PACKET_AUDIO_1) adx.insert(adx.end(), p->data, p->data + p->length);
    return adx;
}

bool skip_pressed(uint16_t& held) {
    constexpr uint16_t kSkip = dreamcast::maple::kA | dreamcast::maple::kB | dreamcast::maple::kX | dreamcast::maple::kY |
                               dreamcast::maple::kStart;
    const uint16_t now = dreamcast::video::controls(0).buttons & kSkip;
    const bool pressed = now & ~held;  // a press, not a button held from before
    held = now;
    return pressed;
}

}  // namespace

void play_intro(std::vector<uint8_t> sfd) {
    if (const char* h = std::getenv("QILIN_HEADLESS"); h && *h && *h != '0') {
        rt::log("msr: headless: the intro movie isn't shown");
        return;
    }
    if (sfd.empty()) return;
    const std::unique_ptr<plm_t, decltype(&plm_destroy)> player(plm_create_with_memory(sfd.data(), sfd.size(), 0), plm_destroy);
    plm_t* const plm = player.get();
    if (!plm || !plm_probe(plm, 5000 * 1024)) {
        rt::log("msr: skipping intro, MSR.SFD has no readable MPEG-1 video");
        return;
    }
    plm_set_audio_enabled(plm, 0);
    const auto width = static_cast<uint32_t>(plm_get_width(plm)), height = static_cast<uint32_t>(plm_get_height(plm));
    if (width == 0 || height == 0 || width > 1024 || height > 1024) {
        rt::log("msr: skipping intro with invalid picture size %ux%u", width, height);
        return;
    }
    std::vector<uint8_t> rgba(size_t(width) * height * 4);

    const auto adx = movie_sound(sfd);
    std::string why;
    auto decoder = AdxDecoder::open(adx, why);
    std::optional<qilin::host::AudioOut> out;
    if (decoder) {
        out.emplace(dreamcast::video::audio_device(), decoder->rate());
        dreamcast::video::apply_audio_settings(*out);
    } else {
        rt::log("msr: playing intro without sound: %s", why.c_str());
    }
    const size_t frames = decoder ? decoder->remaining() : 0;
    size_t decoded = 0;
    std::array<int16_t, 4096> pcm;
    uint16_t held = 0;
    dreamcast::video::poll();
    skip_pressed(held);
    using clock = std::chrono::steady_clock;
    clock::time_point start = clock::now();
    bool ended = true;  // the last picture shown, not skipped or cut short
    bool skipped = false;
    while (plm_frame_t* frame = plm_decode_video(plm)) {
        // A stall (iPadOS parking an app sent to the background in poll, video.cpp; a window
        // dragged or resized on Windows, which holds poll; a PC that hitched): the movie's clock
        // stops with it, so the movie goes on where it was. Before, on the desktops, every late
        // picture was shown at once behind its sound and the movie raced to catch up.
        const clock::time_point polled = clock::now();
        dreamcast::video::poll();
        if (const clock::duration parked = clock::now() - polled; parked > std::chrono::milliseconds(250)) start += parked;
        ended = false;
        if (skip_pressed(held)) break;
        if (!(frame->time >= 0) || !std::isfinite(frame->time)) break;
        if (const auto behind = clock::now() - (start + std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(frame->time)));
            behind > std::chrono::milliseconds(250))
            start += behind;
        // A time stamp far ahead of the movie's clock (a damaged stream) would wait that long
        // with nothing shown and no way to skip: the rest of the intro is left out, saying so.
        if (const double ahead = frame->time - std::chrono::duration<double>(clock::now() - start).count(); ahead > 5.0) {
            rt::log("msr: the intro's picture at %.3f s is %.1f s ahead of its clock: the rest isn't shown", frame->time, ahead);
            break;
        }
        const auto due = start + std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(frame->time));
        if (out) {
            dreamcast::video::apply_audio_settings(*out);
            if (const std::string note = out->keep_playing(); !note.empty()) rt::log("%s", note.c_str());
            const double target = out->target_ms() / 1000.0;
            const double elapsed = std::chrono::duration<double>(clock::now() - start).count();
            const auto sample_at = [&](double time) {
                return static_cast<size_t>(std::clamp(time * decoder->rate(), 0.0, double(frames)));
            };
            const size_t oldest = sample_at(elapsed - target);
            const size_t until = sample_at(std::max(frame->time, elapsed) + target);
            while (decoded < until) {
                const bool stale = decoded < oldest;
                const size_t end = stale ? oldest : until;
                const size_t count = decoder->read(std::span(pcm).first(std::min(end - decoded, pcm.size() / 2) * 2));
                if (!count) break;
                if (!stale) out->push(pcm.data(), count, decoder->rate());
                decoded += count;
            }
        }
        // Waited for in short steps, the window answered and a skip taken all the while: one wait
        // of up to 5 s (a picture far ahead) left the intro unskippable and the window frozen.
        while (clock::now() < due) {
            std::this_thread::sleep_until(std::min(due, clock::now() + std::chrono::milliseconds(20)));
            // (A long one: the menu and the controls on the screen answer too, which a new picture sees to otherwise.)
            if (due - clock::now() > std::chrono::milliseconds(50)) dreamcast::video::hold();
            else dreamcast::video::poll();
            if (skip_pressed(held)) {
                skipped = true;
                break;
            }
        }
        if (skipped) break;
        plm_frame_to_rgba(frame, rgba.data(), static_cast<int>(width * 4));
        dreamcast::video::show(width, height, rgba.data());
        ended = true;
    }
    // The sound was pushed only a little ahead of the pictures, and the output closes on return:
    // after the last picture, the rest of it (at most 3 s more) is played out, the last picture
    // held, still skippable. Before, the intro's last notes were cut off.
    if (out && ended) {
        const size_t last = std::min(frames, decoded + static_cast<size_t>(3 * decoder->rate()));
        play_end(std::chrono::duration<double>(clock::now() - start).count(), decoder->rate(), out->target_ms() / 1000.0, decoded, last,
                 [] { return std::chrono::duration<double>(clock::now().time_since_epoch()).count(); },
                 [&](size_t until) {
                     while (decoded < until) {
                         const size_t count = decoder->read(std::span(pcm).first(std::min(until - decoded, pcm.size() / 2) * 2));
                         if (!count) break;
                         out->push(pcm.data(), count, decoder->rate());
                         decoded += count;
                     }
                     return decoded;
                 },
                 [&] {
                     dreamcast::video::hold();  // (a touch brings the controls up, and skips, here too: #16)
                     if (skip_pressed(held)) return false;
                     if (const std::string note = out->keep_playing(); !note.empty()) rt::log("%s", note.c_str());
                     std::this_thread::sleep_for(std::chrono::milliseconds(10));
                     return true;
                 });
    }
}

}  // namespace msr
