// The Vulkan 1.3 renderer of the tile accelerator's scenes (renderer.hpp).
//
// A scene is turned into one vertex buffer of triangles and a list of draws
// on the CPU (strips expanded, culled and flat-shaded there, which keeps the
// pipelines few: one per blend state), then drawn in one pass with dynamic
// rendering. Depth, its write and its compare are dynamic state.
#include "renderer.hpp"
#include "aspect.hpp"
#include "clock.hpp"
#include "volume_tree.hpp"

#include <algorithm>
#include <array>
#include <new>
#include <functional>
#include <compare>
#include <string_view>
#include <charconv>
#include <bit>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <deque>
#include <iterator>
#include <list>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "guest.hpp"
#include "path.hpp"
#include "qilin/host/file_store.hpp"
#include "qilin/host/file_writer.hpp"
#include "qilin/host/image.hpp"
#include "qilin/host/pipeline_cache.hpp"
#include "shaders.inc"
#include "system.hpp"
#include "texture.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>
#else
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace dreamcast::renderer {

using qilin::host::Buffer;
using qilin::host::check;
using qilin::host::Gpu;
using qilin::host::Image;
namespace rt = qilin::rt;

namespace {

constexpr VkFormat kColourFormat = VK_FORMAT_R8G8B8A8_UNORM;

struct HostVertex {
    float x, y, z;
    float u, v;
    float base[4], offset[4];
};

// One slot is being assembled while the previous submission can still
// read the other. Storage grows geometrically and keeps the written prefix.
template <typename T, VkBufferUsageFlagBits Usage>
class GeometryStream {
public:
    explicit GeometryStream(const Gpu& gpu) : gpu_(gpu) {}

    void begin(unsigned slot) {
        active_ = &slots_[slot];
        count_ = 0;
    }

    size_t size() const { return count_; }
    T* data() const { return static_cast<T*>(active_->mapped); }
    const T& operator[](size_t index) const { return data()[index]; }
    VkBuffer buffer() const { return active_->buffer; }

    T* append(size_t n) {
        const VkDeviceSize need = VkDeviceSize{count_ + n} * sizeof(T);
        if (need > active_->size) grow(need);
        T* out = data() + count_;
        count_ += n;
        return out;
    }

    void push_back(const T& value) { *append(1) = value; }

    // Room for n more, whose first `used` count once they are written: a strip asks once, not at each vertex.
    T* room(size_t n) {
        T* out = append(n);
        count_ -= n;
        return out;
    }
    void added(size_t used) { count_ += used; }

    void destroy() {
        for (Buffer& slot : slots_) slot.destroy(gpu_);
    }

private:
    void grow(VkDeviceSize need) {
        constexpr VkDeviceSize kInitial = 64u << 10;
        const VkDeviceSize size = std::max({need, active_->size + active_->size / 2, kInitial});
        Buffer next = Buffer::host_visible(gpu_, size, Usage, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        if (count_) std::memcpy(next.mapped, active_->mapped, count_ * sizeof(T));
        active_->destroy(gpu_);
        *active_ = next;
    }

    const Gpu& gpu_;
    Buffer slots_[2]{};
    Buffer* active_ = nullptr;
    size_t count_ = 0;
};

struct Push {
    float screen[4];
    uint32_t flags;
    float alpha_ref;
    uint32_t sort_word;  // sorted translucent draws: blend factors (31-26), draw order (17-0)
    float shift;    // the draw's x on screen: x times screen[3] plus this (the widened picture, Source::widen)
    float clip[4];  // the user tile clip, scene pixels: x0, y0, x1, y1 (exclusive)
};

// The ISP/TSP instruction word and the TSP instruction word.
constexpr uint32_t depth_mode(uint32_t isp) { return isp >> 29; }
constexpr uint32_t cull_mode(uint32_t isp) { return (isp >> 27) & 3u; }
constexpr bool z_write_off(uint32_t isp) { return (isp >> 26) & 1u; }
constexpr uint32_t src_blend(uint32_t tsp) { return tsp >> 29; }
constexpr uint32_t dst_blend(uint32_t tsp) { return (tsp >> 26) & 7u; }
constexpr uint32_t fog_mode(uint32_t tsp) { return (tsp >> 22) & 3u; }
constexpr bool colour_clamp(uint32_t tsp) { return (tsp >> 21) & 1u; }
constexpr bool use_alpha(uint32_t tsp) { return (tsp >> 20) & 1u; }
constexpr bool ignore_texture_alpha(uint32_t tsp) { return (tsp >> 19) & 1u; }
constexpr uint32_t shading(uint32_t tsp) { return (tsp >> 6) & 3u; }
constexpr uint32_t u_size(uint32_t tsp) { return 8u << ((tsp >> 3) & 7u); }
constexpr uint32_t v_size(uint32_t tsp) { return 8u << (tsp & 7u); }
// Filter, clamp and flip, then the mip-map D adjust: what a sampler is made from.
constexpr uint32_t sampler_bits(uint32_t tsp) { return ((tsp >> 13) & 0x3Fu) | ((tsp >> 8) & 0xFu) << 6; }

// A quad drawn one texel a pixel, upright, at whole or half pixels (Toy Racer's title: 63.5 to 575.5) and one
// depth: a tile of a picture, a letter, a panel (a strip A, B, C, D whose A-B and A-C are sides, whichever way
// round). The console samples it at the texels' centres alone. Drawn larger, there are samples between the
// outermost centres and its edges too, where filtering takes in what lies beyond: the other end of a repeated
// texture, or the tile kept beside this one in the same texture. A line showed along the edge
// (MetropolisStreetRacer--QilinRecomp#15).
bool pixel_quad(const ta::Vertex* v, uint32_t width, uint32_t height) {
    const bool across = v[1].y == v[0].y && v[2].x == v[0].x;
    if (!across && !(v[1].x == v[0].x && v[2].y == v[0].y)) return false;
    const auto& h = across ? v[1] : v[2];  // the corner beside the first, and the one above or below it
    const auto& d = across ? v[2] : v[1];
    if (v[3].x != h.x || v[3].y != d.y || h.x == v[0].x || d.y == v[0].y) return false;
    if (h.u[0] == v[0].u[0] || h.v[0] != v[0].v[0] || d.v[0] == v[0].v[0] || d.u[0] != v[0].u[0] ||
        v[3].u[0] != h.u[0] || v[3].v[0] != d.v[0]) return false;
    if (std::abs(h.u[0] - v[0].u[0]) * float(width) != std::abs(h.x - v[0].x) ||
        std::abs(d.v[0] - v[0].v[0]) * float(height) != std::abs(d.y - v[0].y)) return false;
    for (size_t i = 0; i < 4; ++i) {
        const auto& p = v[i];
        if (p.z != v[0].z || std::floor(p.x * 2) != p.x * 2 || std::floor(p.y * 2) != p.y * 2 ||
            !(p.u[0] >= 0.0f && p.u[0] <= 1.0f && p.v[0] >= 0.0f && p.v[0] <= 1.0f)) return false;
    }
    return true;
}
// Its colours run evenly over it (one colour, or a shade from side to side), which cutting it keeps. A flat
// strip's triangles have their last corners' colours: those of the two must be one.
bool even_colours(const ta::Vertex* v, bool gouraud) {
    for (size_t c = 0; c < 4; ++c)
        if (!gouraud) {
            if (v[2].base[0][c] != v[3].base[0][c] || v[2].offset[0][c] != v[3].offset[0][c]) return false;
        } else if (std::abs(v[0].base[0][c] + v[3].base[0][c] - v[1].base[0][c] - v[2].base[0][c]) > 1e-4f ||
            std::abs(v[0].offset[0][c] + v[3].offset[0][c] - v[1].offset[0][c] - v[2].offset[0][c]) > 1e-4f) return false;
    return true;
}

// The stencil's use, for the opaque modifier volumes: bit 1 says the polygon
// seen at a pixel is one they affect (its PCW's bit 7, and in the two-volume
// mode its two volumes); bit 0 is flipped by each face of one volume in
// front of it (odd: inside), then moved into bit 2 (inside some volume)
// before the next volume; where bits 1 and 2 are set, the cheap shadow
// darkens, or the polygon's second volume is drawn.
// An exclusion volume (its last polygon's instruction 2, "outside"): its
// area is what lies outside it, so bit 2 is set where bit 0 is clear
// (exclude, over the whole render), then bit 0 cleared (clear_parity).
enum class Stencil : uint8_t { off, mark_none, mark_shadow, volume, resolve, shade, exclude, clear_parity };

struct Draw {
    uint32_t first = 0, count = 0;  // indices (three a triangle)
    uint32_t pipeline = 0;          // the pipeline's key
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint32_t flags = 0;
    uint32_t depth = 0;
    bool depth_write = false;
    Stencil stencil = Stencil::off;
    uint32_t clip = 0;  // the user tile clip's rectangle, a byte each (tiles), when the flags use it
    uint32_t sort_word = 0;  // pvr.frag's, for a sorted translucent draw
    bool overlay = false;    // a 2D overlay: not widened with the scene (Source::widen), centred
    hud::Placement hud;
    bool round_view = false;  // drawn everywhere but in a view that keeps its place (hud::round_view)
    bool same_state(const Draw& o) const {
        return pipeline == o.pipeline && set == o.set && flags == o.flags && depth == o.depth && depth_write == o.depth_write &&
               stencil == o.stencil && clip == o.clip && sort_word == o.sort_word && overlay == o.overlay && hud == o.hud && round_view == o.round_view;
    }
};

// A pipeline's key: bit 0 blending, 1-3 and 4-6 its factors, 7 punch-through,
// 8 no colour written (the modifier volumes).
constexpr uint32_t pipeline_key(bool blend, uint32_t src, uint32_t dst, bool punch) {
    return (blend ? 1u | src << 1 | dst << 4 : 0u) | (punch ? 0x80u : 0u);
}
constexpr uint32_t kVolumeKey = 0x100u;
// 9: the translucent list in auto-sort mode, onto the per-pixel lists (no colour written).
constexpr uint32_t kSortedKey = 0x200u;
// The per-pixel lists' nodes: 20 bytes each after the clip-local header.
constexpr VkDeviceSize kNodeBytes = 20, kNodesHeader = 32;  // SortNode in sort_node.glsl
constexpr VkDeviceSize kSortMemoryBudget = 128u << 20;
constexpr uint32_t kNoNode = 0;  // (a head is its node's index plus one)
// A node's sort word: blend factors (31-26), sample coverage (25-18),
// draw order (17-0). The node size is the same at every MSAA level.
constexpr uint32_t kSortOrderMask = 0x0003FFFFu;
// A draw's flag (pvr.frag's bit 6): darken where inside a translucent modifier volume.
constexpr uint32_t kInVolumesFlag = 0x40u;
constexpr uint32_t kMaxVolumes = 64;  // pvr.frag's array
// A draw's flags (pvr.frag's): bit 7 table fog; 8 and 9 drop the pixels
// inside, or outside, the translucent modifier volumes (a two-volume
// polygon's first and second volume); 10-11 the user tile clip (2: drawn
// only inside it, 3: only outside); 12 vertex fog; 13 the fog table's second
// mode; 14 the colour clamp; 15 a bump map (the texture's S and R lit by
// the offset colour's K1-K3 and Q).
constexpr uint32_t kTableFogFlag = 0x80u, kOutsideVolumesFlag = 0x100u, kInsideVolumesFlag = 0x200u, kVertexFogFlag = 0x1000u,
                   kTableFog2Flag = 0x2000u, kClampFlag = 0x4000u, kBumpFlag = 0x8000u;
constexpr uint32_t kClipShift = 10;
// Bits 16-19: the mip-map D adjust, for a device whose samplers have no LOD bias (Metal).
constexpr uint32_t kLodAdjustShift = 16;
// The frame's buffer for pvr.frag, in floats: a header of 8, the table fog's
// colour (4), vertex fog's colour (4), the colour clamp's maximum (4) and
// minimum (4), the table fog's density (1, then 3 unused) and table (128
// words), then the translucent modifier volumes (8 each, kMaxVolumes of
// them), then their triangles.
constexpr size_t kFogColourAt = 8, kFogVertexColourAt = 12, kClampMaxAt = 16, kClampMinAt = 20, kFogDensityAt = 24, kFogTableAt = 28,
                 kVolumesAt = 156, kTrianglesAt = kVolumesAt + kMaxVolumes * 8;

VkBlendFactor blend_factor(uint32_t f, bool source) {
    switch (f) {
    case 0: return VK_BLEND_FACTOR_ZERO;
    case 1: return VK_BLEND_FACTOR_ONE;
    case 2: return source ? VK_BLEND_FACTOR_DST_COLOR : VK_BLEND_FACTOR_SRC_COLOR;  // the other side's colour
    case 3: return source ? VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 4: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 5: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 6: return VK_BLEND_FACTOR_DST_ALPHA;
    default: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    }
}

struct PackKey {
    uint32_t width = 0, height = 0;
    uint64_t hash = 0;
    auto operator<=>(const PackKey&) const = default;
};

struct PackKeyHash {
    size_t operator()(const PackKey& key) const {
        return std::hash<uint64_t>{}(key.hash ^ (uint64_t{key.width} << 32) ^ key.height);
    }
};

constexpr uint32_t kTextureSetsPerPool = 1024;
struct TextureSetPool {
    VkDescriptorPool handle = VK_NULL_HANDLE;
    uint32_t live = 0;
};

struct Texture {
    Image image;
    uint64_t generation = 0;
    uint64_t palette_hash = 0;
    uint32_t bytes = 0;
    uint64_t used = 0;  // the frame it was last checked in
    PackKey pack;  // the original texture's identity (zero dimensions: no replacement)
    bool pack_retry = false;  // accepted later when the decoder queue has room
    uint32_t halved = 0;      // drawn this many times half as large, for want of graphics memory
    struct Set {
        uint32_t bits;  // the sampler's
        VkDescriptorSet set;
        TextureSetPool* pool;  // the one it came from, to give it back
    };
    std::vector<Set> sets;
};

// A texture no render has used for this many is let go (its image, memory
// and descriptor sets): the cache holds what the game is drawing with, not
// everything it ever drew (levels, menus and movies would otherwise add up
// until the device's allocation count ran out). One that comes back is
// decoded again. Looked at every kEvictEvery renders.
constexpr uint64_t kTextureAge = 1200, kEvictEvery = 64;

uint64_t hash_words(const uint32_t* w, uint32_t n, uint64_t h) {
    for (uint32_t k = 0; k < n; ++k) h = (h ^ w[k]) * 0x100000001B3ull;
    return h;
}
uint64_t hash_bytes(const uint8_t* b, size_t n, uint64_t h) {
    for (size_t k = 0; k < n; ++k) h = (h ^ b[k]) * 0x100000001B3ull;
    return h;
}

}  // namespace

std::string pack_name(uint32_t width, uint32_t height, uint64_t hash) {
    char name[64];
    std::snprintf(name, sizeof name, "%ux%u_%016llx.png", width, height, static_cast<unsigned long long>(hash));
    return name;
}

static bool parse_pack_name(const std::string& name, uint32_t& width, uint32_t& height, uint64_t& hash) {
    const auto x = name.find('x'), underscore = name.find('_');
    if (x == 0 || x > 5 || underscore <= x + 1 || underscore > x + 6 ||
        name.size() - underscore != 21 || (!name.ends_with(".png") && !name.ends_with(".PNG")))
        return false;
    const auto parse = [](std::string_view text, auto& value, int base) {
        const auto end = text.data() + text.size();
        const auto result = std::from_chars(text.data(), end, value, base);
        return result.ec == std::errc{} && result.ptr == end;
    };
    const std::string_view text = name;
    uint32_t w = 0, h = 0;
    uint64_t key = 0;
    if (!parse(text.substr(0, x), w, 10) || !parse(text.substr(x + 1, underscore - x - 1), h, 10) ||
        !parse(text.substr(underscore + 1, 16), key, 16) || !w || !h)
        return false;
    width = w, height = h, hash = key;
    return true;
}

bool pack_hash(const std::string& name, uint64_t& hash) {
    uint32_t width, height;
    return parse_pack_name(name, width, height, hash);
}

namespace {

// The pipeline cache's file: this header, then the driver's data. The data
// is given back only to the device and driver that wrote it, and only whole
// (the driver checks its own header too, but not every driver checks it well).
constexpr char kCacheMagic[8] = {'Q', 'D', 'C', 'P', 'C', 'A', 'C', 'H'};
constexpr uint32_t kCacheVersion = 1;
struct CacheHeader {
    char magic[8];
    uint32_t version, vendor, device, driver;
    uint8_t uuid[VK_UUID_SIZE];
    uint64_t bytes, hash;
};
static_assert(sizeof(CacheHeader) == 56);
CacheHeader cache_header(const VkPhysicalDeviceProperties& p, const uint8_t* data, size_t size) {
    CacheHeader h{};
    std::memcpy(h.magic, kCacheMagic, sizeof h.magic);
    h.version = kCacheVersion, h.vendor = p.vendorID, h.device = p.deviceID, h.driver = p.driverVersion;
    std::memcpy(h.uuid, p.pipelineCacheUUID, VK_UUID_SIZE);
    h.bytes = size;
    h.hash = 0xcbf29ce484222325ull;  // FNV-1a
    for (size_t i = 0; i < size; ++i) h.hash = (h.hash ^ data[i]) * 0x100000001b3ull;
    return h;
}

// The calling thread below the ones that pace frames: what it does only has
// to be done eventually (Mario Kart Double Dash's priority.cpp, its
// background level). Best effort.
void lower_this_thread() {
#if defined(_WIN32)
    // (Lowest: in the game's program, which raises itself to above normal
    // (dreamcast/src/program.cpp), that is other programs' normal, where below
    // normal would still be above it.)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#else
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 10);  // (per thread on Linux)
#endif
}

// The levels below a replacement's largest, each the average of 2x2 of the
// one above (a side of 1 stays 1), after it in `px`.
bool mip_chain(std::vector<uint32_t>& px, uint32_t width, uint32_t height, uint32_t levels) {
    size_t total = size_t{width} * height;
    for (uint32_t l = 1; l < levels; ++l)
        total += size_t{std::max(width >> l, 1u)} * std::max(height >> l, 1u);
    try {
        px.resize(total);
    } catch (const std::bad_alloc&) {
        return false;
    }
    size_t from = 0;
    for (uint32_t l = 1; l < levels; ++l) {
        const uint32_t w = std::max(width >> (l - 1), 1u), h = std::max(height >> (l - 1), 1u);
        const uint32_t nw = std::max(w / 2, 1u), nh = std::max(h / 2, 1u);
        const size_t to = from + size_t{w} * h;
        for (uint32_t y = 0; y < nh; ++y)
            for (uint32_t x = 0; x < nw; ++x) {
                uint32_t sum[4] = {};
                for (uint32_t dy = 0; dy < 2; ++dy)
                    for (uint32_t dx = 0; dx < 2; ++dx) {
                        const uint32_t v = px[from + size_t{std::min(2 * y + dy, h - 1)} * w + std::min(2 * x + dx, w - 1)];
                        for (unsigned c = 0; c < 4; ++c) sum[c] += v >> (8 * c) & 0xFFu;
                    }
                uint32_t v = 0;
                for (unsigned c = 0; c < 4; ++c) v |= ((sum[c] + 2) / 4) << (8 * c);
                px[to + size_t{y} * nw + x] = v;
            }
        from = to;
    }
    return true;
}

// A texture pack's replacement, ready to upload: every level, from the largest.
struct PackImage {
    uint32_t width = 0, height = 0, levels = 1;
    std::vector<uint32_t> pixels;
};

// Texture packs' replacements read, decoded and given their mip levels on a
// thread of their own: the render never waits for the disk or the PNG
// decoder (a texture is drawn as the game has it until its replacement is
// ready). Requests carry the packs' epoch: what was asked for before the
// packs changed is dropped when it's taken.
class PackLoader {
public:
    PackLoader(uint32_t max_dimension, uint64_t epoch)
        : max_dimension_(max_dimension), epoch_(epoch), thread_([this] { run(); }) {}
    ~PackLoader() {
        {
            std::lock_guard<std::mutex> lock(m_);
            stop_ = true;
        }
        work_.notify_all();
        thread_.join();
    }
    PackLoader(const PackLoader&) = delete;
    PackLoader& operator=(const PackLoader&) = delete;

    // `mipmapped`: the original is, so the replacement is where its sides halve to 1x1.
    bool request(const PackKey& key, const std::filesystem::path& file, bool mipmapped) {
        {
            const std::lock_guard lock(m_);
            if (queue_.size() + done_.size() + busy_ >= 3) return false;
            queue_.push_back({epoch_, key, file, mipmapped});
        }
        work_.notify_one();
        return true;
    }

    void set_epoch(uint64_t epoch) {
        {
            const std::lock_guard lock(m_);
            epoch_ = epoch;
            queue_.clear();
            done_.clear();
        }
        idle_.notify_all();
    }
    // What has been read for `epoch`, moved into `out`.
    void take(uint64_t epoch, std::vector<std::pair<PackKey, PackImage>>& out) {
        std::lock_guard<std::mutex> lock(m_);
        for (auto& [e, key, image] : done_)
            if (e == epoch) out.emplace_back(key, std::move(image));
        done_.clear();
    }
    // Until everything asked for has been read.
    void wait_idle() {
        std::unique_lock<std::mutex> lock(m_);
        idle_.wait(lock, [&] { return queue_.empty() && !busy_; });
    }

private:
    struct Job {
        uint64_t epoch;
        PackKey key;
        std::filesystem::path file;
        bool mipmapped;
    };
    void run() {
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(m_);
                work_.wait(lock, [&] { return stop_ || !queue_.empty(); });
                if (stop_) return;
                job = std::move(queue_.front());
                queue_.pop_front();
                busy_ = true;
            }
            PackImage image;
            std::string error;
            const bool loaded = qilin::host::load_png(job.file, image.width, image.height, image.pixels, error, max_dimension_);
            if (loaded) {
                const bool halves = !(image.width & (image.width - 1)) && !(image.height & (image.height - 1));
                image.levels = job.mipmapped && halves ? uint32_t(std::bit_width(std::max(image.width, image.height))) : 1u;
                if (!mip_chain(image.pixels, image.width, image.height, image.levels)) image.levels = 1;
            } else {
                std::fprintf(stderr, "texture pack: cannot read %s: %s\n", qilin::utf8_path(job.file).c_str(), error.c_str());
            }
            {
                std::lock_guard<std::mutex> lock(m_);
                if (loaded && job.epoch == epoch_) done_.emplace_back(job.epoch, job.key, std::move(image));
                busy_ = false;
            }
            idle_.notify_all();
        }
    }

    std::mutex m_;
    std::condition_variable work_, idle_;
    std::deque<Job> queue_;
    std::vector<std::tuple<uint64_t, PackKey, PackImage>> done_;
    bool stop_ = false, busy_ = false;
    const uint32_t max_dimension_;
    uint64_t epoch_;
    std::thread thread_;  // last: it starts once the rest is made
};

}  // namespace

float fog_density(uint32_t reg) { return float(reg >> 8 & 0xFFu) / 128.0f * std::exp2(float(static_cast<int8_t>(reg & 0xFFu))); }

float table_fog(float density, const uint32_t* table, float inv_w) {
    const float coef = density * inv_w;
    if (!(coef >= 1.0f)) return float(table[0] >> 8 & 0xFFu);
    int index = 127;
    float frac = 1.0f;
    if (coef < 256.0f) {
        int e = 0;
        const float steps = (std::frexp(coef, &e) * 2.0f - 1.0f) * 16.0f;
        index = 16 * (e - 1) + int(steps), frac = steps - std::floor(steps);
    }
    const float hi = float(table[index] >> 8 & 0xFFu), lo = float(table[index] & 0xFFu);
    return hi + (lo - hi) * frac;
}

struct Renderer::Impl {
    Gpu& gpu;
    uint32_t scale;
    VkFormat depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;  // or D24 with S8, what the device has
    struct Target {
        Image colour;
        uint64_t revision = 0;  // zero until drawn, otherwise the render that last updated it
        float widen = 1.0f;  // drawn as Source::widen said
        uint32_t scale = 0;
    };
    uint32_t samples = 1;  // a pixel's, for multisampling (set_msaa): 1 is none
    std::map<uint32_t, Target> targets;  // by frame buffer address
    Target* current = nullptr;
    // Replaced images can still be in a display submission on the same
    // queue. Retire them against the next render's fence, which follows it.
    Image retired_target, submitted_target;
    Image depth{};
    // With multisampling (set_msaa): what each render draws into, shared by
    // every frame buffer as the depth buffer is, cleared at the render's start
    // and resolved into its picture at the end; its samples are never kept
    // (every render starts its area afresh, so there's nothing to keep).
    Image multisampled{};
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    Buffer readback_buffer{};  // reused by every read_back
    // The translucent modifier volumes, for the fragment shader's test
    // (pvr.frag): a header, the volumes, their triangles.
    Buffer volume_buffer{};
    std::vector<float> volume_data;
    // Scratch shared by volumes in the frame and kept for the next frame.
    std::vector<volume_tree::Triangle> volume_triangles;
    std::vector<volume_tree::Node> volume_nodes;
    VkDescriptorSetLayout volume_layout = VK_NULL_HANDLE;
    VkDescriptorPool volume_pool = VK_NULL_HANDLE;
    VkDescriptorSet volume_set = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    std::list<TextureSetPool> set_pools;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkShaderModule vert = VK_NULL_HANDLE, frag = VK_NULL_HANDLE, frag_punch = VK_NULL_HANDLE, frag_sorted = VK_NULL_HANDLE;
    VkShaderModule frag_sorted_msaa = VK_NULL_HANDLE;
    // The translucent list's per-pixel sort (auto-sort mode), where the device
    // has fragment-shader atomics: the lists' heads (one a pixel) and nodes,
    // the node count read back to make the lists longer when a frame wanted
    // more, and sort.comp, which sorts and blends them into the picture.
    bool sorting = false;
    bool per_pixel_sort = true;  // set_per_pixel_sort: off, the triangle sort even where the device can do better
    Buffer heads{}, nodes{}, node_count{};
    uint32_t node_capacity = 0;
    uint32_t expected_nodes = 0;  // (Renderer::expect_sort_room)
    VkDeviceSize sort_buffer_limit = 0;
    uint32_t last_sort_pixels = 0, overflow_pixels = 0;
    uint64_t retry_sort_at = 0;
    VkSampleCountFlags sort_sample_counts = VK_SAMPLE_COUNT_1_BIT;
    VkShaderModule sort_module = VK_NULL_HANDLE, sort_msaa_module = VK_NULL_HANDLE;
    VkDescriptorSetLayout sort_set_layout = VK_NULL_HANDLE;
    VkPipelineLayout sort_layout = VK_NULL_HANDLE;
    VkPipeline sort_pipeline = VK_NULL_HANDLE, sort_msaa_pipeline = VK_NULL_HANDLE;
    VkDescriptorPool sort_pool = VK_NULL_HANDLE;
    VkDescriptorSet sort_set = VK_NULL_HANDLE;
    VkSampler sort_sampler = VK_NULL_HANDLE;  // MSAA background; independent of texture-filter settings
    // Bumped whenever a buffer or image the frame's set or the sort's set
    // names is made again: a new one can come back with the old one's handle,
    // so the sets are written again by this, not by comparing handles.
    uint64_t remade = 1, volume_set_written = 0, sort_set_written = 0;
    VkImageView sort_set_view = VK_NULL_HANDLE;  // the frame buffer the sort's set names (both stay alive: a switch rewrites it)
    std::unordered_map<uint64_t, VkPipeline> pipelines;  // by samples a pixel (high) and key: those of another count are kept for its return
    // The driver's pipeline cache, kept on disk (keep_pipelines): written by
    // `saver` when asked to (save_pipelines_soon: the menu open, the game
    // paused), never in the middle of play, whose disk and processor it would
    // take; and at the end. The menu's and the display's pipelines are made
    // from it too, so its size, not only the renderer's own, says it grew.
    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;
    std::filesystem::path cache_file;
    std::thread saver;
    std::mutex save_mutex, file_mutex;
    std::condition_variable save_wake;
    bool save_wanted = false, save_asked = false, save_quit = false;
    size_t kept_bytes = 0;  // the cache's size as last read or written (file_mutex)
    bool save_refused = false;  // the last write failed (a full disk): tried again at new pipelines and at the end, not over and over
    std::unordered_map<uint32_t, VkSampler> samplers;
    std::unordered_map<uint64_t, Texture> textures;
    Texture white{};
    struct TextureBinding {
        uint64_t frame = 0, key = 0;
        VkDescriptorSet set = VK_NULL_HANDLE;
        uint32_t width = 0, height = 0;  // the texture's as it is drawn: a pack's, or one made smaller
    };
    TextureBinding texture_bindings[256]{};
    template <uint32_t Count>
    struct PaletteHash {
        uint32_t entries[Count]{};
        uint64_t used = 0, hash = 0;
        uint32_t format = 0;

        uint64_t get(const uint32_t* palette, uint32_t palette_format, uint64_t render_number) {
            if (used == render_number) return hash;
            if (!used || format != palette_format || std::memcmp(entries, palette, sizeof entries) != 0) {
                std::memcpy(entries, palette, sizeof entries);
                format = palette_format;
                hash = hash_words(entries, Count, 0xCBF29CE484222325ull ^ format);
            }
            used = render_number;
            return hash;
        }
    };
    // 4-bit and 8-bit textures can share palette RAM but hash different spans.
    PaletteHash<16> palettes4[64];
    PaletteHash<256> palettes8[4];
    // Texture packs (set_texture_packs): the replacements found in the load
    // folder, by hash; what was dumped this run; images and sets a
    // replacement took the place of, freed once the GPU's work is done.
    std::filesystem::path pack_load, pack_dump;
    bool pack_dump_enabled = false;
    std::unordered_map<PackKey, std::filesystem::path, PackKeyHash> pack_files;
    std::set<uint64_t> dumped;
    // Written on the file writer's thread, which may outlive this: what became of each is told here.
    struct Dumps {
        std::mutex m;
        std::vector<std::pair<uint64_t, qilin::host::NewPng>> done;
        size_t bytes = 0;  // still to be written
    };
    std::shared_ptr<Dumps> dumps = std::make_shared<Dumps>();
    std::vector<Texture> retired;
    // The replacements read so far (the loader's), up to kPackCache bytes,
    // the oldest let go first (read again if wanted again); those asked for;
    // the packs' epoch, which a change of them moves on.
    static constexpr size_t kPackCache = size_t{256} << 20;
    std::unique_ptr<PackLoader> loader;
    std::unordered_map<PackKey, PackImage, PackKeyHash> pack_ready;
    std::deque<PackKey> pack_order;
    size_t pack_bytes = 0;
    std::set<PackKey> pack_requested;
    std::set<PackKey> pack_refused;  // no graphics memory for them: the game's own are drawn
    bool said_halved = false;
    uint64_t pack_epoch = 0;
    uint64_t frame = 0;
    Stats stats{};
    float anisotropy = 1.0f;  // for filtered textures (set_anisotropy)
    bool cheap = false;    // SHADOW_SCALE's bit 8: cheap shadows; clear, the two-volume mode
    bool opaque_volumes = false;  // this scene has opaque modifier volumes, drawn into the stencil
    bool translucent_volumes = false;  // and translucent modifier volumes for translucent polygons

    // The frame being built: its vertices, the triangles as indices into
    // them (three each; a Gouraud strip's vertices are shared by its
    // triangles), and the draws, each a range of the indices.
    GeometryStream<HostVertex, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT> vertices{gpu};
    GeometryStream<uint32_t, VK_BUFFER_USAGE_INDEX_BUFFER_BIT> indices{gpu};
    float z_max = 0.0f;
    bool collect_depths = false;
    std::vector<uint32_t> translucent_depths;

    uint32_t add_vertex(const HostVertex& h) {
        const uint32_t index = uint32_t(vertices.size());
        z_max = std::max(z_max, h.z);
        vertices.push_back(h);
        return index;
    }

    // A vertex used by one triangle only: its own index.
    void emit(const HostVertex& h) { indices.push_back(add_vertex(h)); }
    std::vector<Draw> draws;
    struct Upload {
        VkImage image;
        VkBuffer buffer;
        uint32_t width, height, levels;
        VkDeviceSize at;
        bool fresh;
    };
    std::vector<Upload> uploads;
    std::vector<VkImageMemoryBarrier2> upload_barriers;
    struct UploadMemory {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceSize at = 0;
        uint32_t* pixels = nullptr;
    };
    // The single render fence keeps at most one submission in flight.
    // Alternate staging storage after each submission so the next scene
    // can decode while that submission still reads the other slot.
    struct UploadStaging {
        struct Chunk {
            Buffer buffer;
            uint64_t last_used = 0;
            uint64_t last_heavily_used = 0;
        };
        std::vector<Chunk> chunks;
        size_t chunk = 0;
        VkDeviceSize used = 0;

        void begin(const Gpu& device, uint64_t frame_number) {
            // Each slot has its own render parity. Check both over one pair.
            if (frame_number % kEvictEvery < 2) {
                while (!chunks.empty() && frame_number - chunks.back().last_used >= kTextureAge) {
                    chunks.back().buffer.destroy(device);
                    chunks.pop_back();
                }
            }
            chunk = 0;
            used = 0;
        }
    } staging[2];
    unsigned frame_slot = 0;
    std::vector<uint8_t> raw;
    std::vector<uint8_t> names;  // the same as a texture pack's name goes by it (texture_for)
    std::vector<uint32_t> dump_texels;

    // QILIN_RENDER_STATS: where a render's time goes, logged every ten
    // seconds: the scene built on the CPU, the wait for the last render's
    // GPU work, the commands recorded and submitted, and that work's own time
    // on the GPU (two timestamps around it; not where the queue can't time),
    // and the longest from one render's start to the next's (a stalled game
    // thread).
    using TimingClock = std::chrono::steady_clock;
    bool timing = false;
    VkQueryPool timestamps = VK_NULL_HANDLE;
    bool timestamps_pending = false;
    double tick_ms = 0.0;
    uint64_t timestamp_mask = ~0ull;
    struct Timing {
        uint32_t renders = 0, gpu_renders = 0;
        double build_ms = 0, wait_ms = 0, record_ms = 0, gpu_ms = 0, gpu_worst_ms = 0, worst_ms = 0, gap_ms = 0;
    } timing_sum;
    TimingClock::time_point timing_next{}, timing_last{};

    static double ms_between(TimingClock::time_point a, TimingClock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    }

    void start_timing() {
        const char* e = std::getenv("QILIN_RENDER_STATS");
        timing = e && *e && *e != '0';
        if (!timing) return;
        uint32_t families = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(gpu.physical, &families, nullptr);
        std::vector<VkQueueFamilyProperties> props(families);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu.physical, &families, props.data());
        const uint32_t bits = gpu.family < families ? props[gpu.family].timestampValidBits : 0u;
        if (bits && gpu.properties.limits.timestampPeriod > 0.0f) {
            VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qi.queryCount = 2;
            check(vkCreateQueryPool(gpu.device, &qi, nullptr, &timestamps), "vkCreateQueryPool");
            tick_ms = double(gpu.properties.limits.timestampPeriod) / 1e6;
            timestamp_mask = bits >= 64 ? ~0ull : (1ull << bits) - 1u;
        } else {
            rt::log("renderer: this queue can't time its work: QILIN_RENDER_STATS without GPU times");
        }
        timing_next = TimingClock::now() + std::chrono::seconds(10);
    }

    // After the render fence: the finished render's GPU time.
    void collect_timestamps() {
        if (!timestamps_pending) return;
        timestamps_pending = false;
        uint64_t t[2] = {};
        if (vkGetQueryPoolResults(gpu.device, timestamps, 0, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
        const double ms = double((t[1] - t[0]) & timestamp_mask) * tick_ms;
        timing_sum.gpu_ms += ms, timing_sum.gpu_worst_ms = std::max(timing_sum.gpu_worst_ms, ms);
        ++timing_sum.gpu_renders;
    }

    void note_timing(TimingClock::time_point start, TimingClock::time_point waiting, TimingClock::time_point waited, TimingClock::time_point end) {
        Timing& s = timing_sum;
        ++s.renders;
        s.build_ms += ms_between(start, waiting), s.wait_ms += ms_between(waiting, waited), s.record_ms += ms_between(waited, end);
        s.worst_ms = std::max(s.worst_ms, ms_between(start, end));
        if (timing_last != TimingClock::time_point{}) s.gap_ms = std::max(s.gap_ms, ms_between(timing_last, start));
        timing_last = start;
        if (end < timing_next) return;
        timing_next = end + std::chrono::seconds(10);
        const double n = std::max(s.renders, 1u), g = std::max(s.gpu_renders, 1u);
        rt::log("renderer: %u renders, CPU %.3f ms each (scene %.3f, waiting for the GPU %.3f, recording %.3f; worst %.2f), "
                "GPU %.3f ms each (worst %.2f); longest between renders %.1f ms",
                s.renders, (s.build_ms + s.wait_ms + s.record_ms) / n, s.build_ms / n, s.wait_ms / n, s.record_ms / n, s.worst_ms,
                s.gpu_ms / g, s.gpu_worst_ms, s.gap_ms);
        s = {};
    }

    Impl(Gpu& g, uint32_t s) : gpu(g), scale(s) {}

    VkShaderModule module(const uint32_t* words, size_t bytes) {
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = bytes;
        ci.pCode = words;
        VkShaderModule m;
        check(vkCreateShaderModule(gpu.device, &ci, nullptr, &m), "vkCreateShaderModule");
        return m;
    }

    void create() {
        VkPipelineCacheCreateInfo cci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        check(vkCreatePipelineCache(gpu.device, &cci, nullptr, &pipeline_cache), "vkCreatePipelineCache");
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pci.queueFamilyIndex = gpu.family;
        check(vkCreateCommandPool(gpu.device, &pci, nullptr, &pool), "vkCreateCommandPool");
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        check(vkAllocateCommandBuffers(gpu.device, &cai, &cmd), "vkAllocateCommandBuffers");
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        check(vkCreateFence(gpu.device, &fci, nullptr, &fence), "vkCreateFence");
        start_timing();

        VkDescriptorSetLayoutBinding b{};
        b.binding = 0;
        b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b.descriptorCount = 1;
        b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo sli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sli.bindingCount = 1;
        sli.pBindings = &b;
        check(vkCreateDescriptorSetLayout(gpu.device, &sli, nullptr, &set_layout), "vkCreateDescriptorSetLayout");
        // The frame's buffer (0), and the per-pixel lists' heads (1) and nodes (2).
        VkDescriptorSetLayoutBinding vb[3]{};
        for (uint32_t k = 0; k < 3; ++k) {
            vb[k].binding = k;
            vb[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            vb[k].descriptorCount = 1;
            vb[k].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        sli.bindingCount = 3;
        sli.pBindings = vb;
        check(vkCreateDescriptorSetLayout(gpu.device, &sli, nullptr, &volume_layout), "vkCreateDescriptorSetLayout");
        const VkDescriptorPoolSize vsize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3};
        VkDescriptorPoolCreateInfo vpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        vpi.maxSets = 1;
        vpi.poolSizeCount = 1;
        vpi.pPoolSizes = &vsize;
        check(vkCreateDescriptorPool(gpu.device, &vpi, nullptr, &volume_pool), "vkCreateDescriptorPool");
        VkDescriptorSetAllocateInfo vai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        vai.descriptorPool = volume_pool;
        vai.descriptorSetCount = 1;
        vai.pSetLayouts = &volume_layout;
        check(vkAllocateDescriptorSets(gpu.device, &vai, &volume_set), "vkAllocateDescriptorSets");
        VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        const VkDescriptorSetLayout set_layouts[2] = {set_layout, volume_layout};
        pli.setLayoutCount = 2;
        pli.pSetLayouts = set_layouts;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &range;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &layout), "vkCreatePipelineLayout");

        vert = module(kPvrVert, sizeof kPvrVert);
        frag = module(kPvrFrag, sizeof kPvrFrag);
        frag_punch = module(kPvrFragPunch, sizeof kPvrFragPunch);
        create_sort();

        // Depth with a stencil: one of these two every device has.
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(gpu.physical, VK_FORMAT_D32_SFLOAT_S8_UINT, &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) depth_format = VK_FORMAT_D24_UNORM_S8_UINT;

        // What untextured polygons sample (the shader has one sampler whatever it draws).
        white.image = Image::create(gpu, 1, 1, kColourFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    }

    // The per-pixel sort's parts. Without fragment-shader atomics the
    // translucent list in auto-sort mode is sorted by triangle instead
    // (sort_translucent). The lists' buffers start small and are bound at
    // once (the frame's set names them whether or not a frame sorts).
    void create_sort() {
        sorting = gpu.fragment_atomics && !std::getenv("QILIN_SORT_BY_TRIANGLE");
        sort_buffer_limit = gpu.properties.limits.maxStorageBufferRange;
        heads = Buffer::device_local(gpu, 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        nodes = Buffer::device_local(gpu, kNodesHeader + kNodeBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        node_count = Buffer::host_visible(gpu, 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        std::memset(node_count.mapped, 0, 4);
        if (!sorting) return;
        frag_sorted = module(kPvrFragSorted, sizeof kPvrFragSorted);
        // MSAA lists need post-depth sample coverage and a sampleable colour
        // attachment. Otherwise retain the existing triangle-sort fallback.
        if (gpu.post_depth_coverage && (!gpu.portability || gpu.sample_shading)) {
            VkImageFormatProperties properties{};
            if (vkGetPhysicalDeviceImageFormatProperties(gpu.physical, kColourFormat, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0, &properties) == VK_SUCCESS) {
                sort_sample_counts |= properties.sampleCounts;
                frag_sorted_msaa = gpu.portability ? module(kPvrFragSortedMsaaPerSample, sizeof kPvrFragSortedMsaaPerSample)
                                                   : module(kPvrFragSortedMsaa, sizeof kPvrFragSortedMsaa);
            }
        }
        sort_module = module(kSortComp, sizeof kSortComp);
        sort_msaa_module = module(kSortCompMsaa, sizeof kSortCompMsaa);
        VkDescriptorSetLayoutBinding b[4]{};
        for (uint32_t k = 0; k < 4; ++k) {
            b[k].binding = k;
            b[k].descriptorType = k == 0 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
                                  k == 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            b[k].descriptorCount = 1;
            b[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo sli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sli.bindingCount = 4;
        sli.pBindings = b;
        check(vkCreateDescriptorSetLayout(gpu.device, &sli, nullptr, &sort_set_layout), "vkCreateDescriptorSetLayout");
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &sort_set_layout;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &range;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &sort_layout), "vkCreatePipelineLayout");
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = sort_module;
        ci.stage.pName = "main";
        ci.layout = sort_layout;
        check(vkCreateComputePipelines(gpu.device, pipeline_cache, 1, &ci, nullptr, &sort_pipeline), "vkCreateComputePipelines");
        ci.stage.module = sort_msaa_module;
        check(vkCreateComputePipelines(gpu.device, pipeline_cache, 1, &ci, nullptr, &sort_msaa_pipeline), "vkCreateComputePipelines (MSAA)");
        const VkDescriptorPoolSize sizes[3] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2},
                                                {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 1;
        dpi.poolSizeCount = 3;
        dpi.pPoolSizes = sizes;
        check(vkCreateDescriptorPool(gpu.device, &dpi, nullptr, &sort_pool), "vkCreateDescriptorPool");
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = sort_pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &sort_set_layout;
        check(vkAllocateDescriptorSets(gpu.device, &ai, &sort_set), "vkAllocateDescriptorSets");
        VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_NEAREST;
        sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(vkCreateSampler(gpu.device, &sampler_info, nullptr, &sort_sampler), "vkCreateSampler (MSAA background)");
    }

    // Reserve one head and one first-fragment node per clipped pixel. Keep
    // room for overlapping fragments and grow that pool from the previous
    // frame's spill count, within the descriptor and memory limits.
    bool size_lists(uint32_t pixels) {
        const VkDeviceSize head_bytes = VkDeviceSize{pixels} * 4;
        const VkDeviceSize reserved_heads = std::max(heads.size, head_bytes);
        if (reserved_heads > sort_buffer_limit || reserved_heads + kNodesHeader >= kSortMemoryBudget) return false;
        const auto node_bytes = std::min(sort_buffer_limit, kSortMemoryBudget - reserved_heads);
        if (node_bytes <= kNodesHeader) return false;
        const auto limit = static_cast<uint32_t>((node_bytes - kNodesHeader) / kNodeBytes);
        if (pixels > limit) return false;
        // The last sorted render's measurement, whatever its clip: a picture drawn in parts of
        // different sizes (Toy Racer's races) never has two renders of one size in a row.
        const uint32_t measured = std::exchange(last_sort_pixels, 0);
        const uint64_t wanted = measured ? uint64_t{measured} + *static_cast<const uint32_t*>(node_count.mapped) : 0;
        // Start with some room for overlap before there's a measurement. Even when the pool fills, every pixel keeps its first fragment.
        const uint64_t initial = uint64_t{pixels} + pixels / 4u;
        if (wanted > limit) {
            overflow_pixels = measured;  // (the clip that overflowed, not the one about to be drawn)
            retry_sort_at = frame + 120;
        }
        if (pixels == overflow_pixels && frame < retry_sort_at) return false;
        const uint64_t demand = wanted > node_capacity ? wanted + wanted / 4u : node_capacity;
        const auto capacity = static_cast<uint32_t>(std::min<uint64_t>(std::max({demand, initial, uint64_t{expected_nodes}}), limit));
        if (heads.size < head_bytes) {
            ++remade;
            heads.destroy(gpu);
            heads = Buffer::device_local(gpu, head_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        }
        if (capacity != node_capacity) {
            ++remade;
            nodes.destroy(gpu);
            nodes = Buffer::device_local(gpu, kNodesHeader + VkDeviceSize{capacity} * kNodeBytes,
                                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            node_capacity = capacity;
        }
        last_sort_pixels = pixels;
        return true;
    }

    // The frame buffer's image (created, or created again larger). The old
    // one may still be on the display: it is retired against the next
    // render's fence, without waiting for the display or idling the GPU.
    // Without the graphics memory for it, the multisampling goes first, then the resolution, by
    // halves (the game ended there): so until another is asked for, said once (take_refusal).
    Target& target(uint32_t key, float width, uint32_t height) {
        for (;;) {
            if (Target* const t = try_target(key, width, height)) return *t;
            if (samples > 1) {
                samples_most = samples / 2;
                set_msaa(asked_samples);
                refusal = samples > 1 ? "Anti-aliasing is lowered to MSAA " + std::to_string(samples) + "x" : std::string("MSAA is off");
            } else if (scale > 1) {
                scale_most = std::max(scale / 2, 1u);
                scale = scale_most;
                refusal = "The internal resolution is lowered to " + std::to_string(scale) + "x";
            } else {
                qilin::host::die("the graphics card has no memory left, even for the game's own resolution: close other programs");
            }
            refusal += ": the graphics card has no memory left for more";
            std::fprintf(stderr, QILIN_APP ": %s\n", refusal.c_str());
        }
    }
    uint32_t asked_scale = 0, scale_most = UINT32_MAX;     // set_scale's, and the most there is memory for
    unsigned asked_samples = 1, samples_most = UINT32_MAX;  // set_msaa's
    std::string refusal;

    void set_scale(uint32_t wanted) {
        if (wanted != asked_scale) asked_scale = wanted, scale_most = UINT32_MAX;
        scale = std::min(wanted, scale_most);
    }

    // Read by the per-pixel sort, copied from by resolve_clip, or else kept in no memory where the device can.
    VkImageUsageFlags multisampled_usage() const {
        const VkImageUsageFlags read = (sorting && (sort_sample_counts & samples) ? VkImageUsageFlags{VK_IMAGE_USAGE_SAMPLED_BIT} : 0u) |
                                       (gpu.portability ? VkImageUsageFlags{VK_IMAGE_USAGE_TRANSFER_SRC_BIT} : 0u);
        return VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (read ? read : VkImageUsageFlags{VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT});
    }

    Target* try_target(uint32_t key, float width, uint32_t height) {
        Target& t = targets[key];
        // Its height only ever grown: renders of one frame may see it a line
        // taller or shorter (Toy Racer's last line is inside one part's clip
        // only), and what the others drew must stay. Its width is the
        // picture's, which changes only when the widening does.
        const auto& limits = gpu.properties.limits;
        const uint32_t max_w = std::min({limits.maxImageDimension2D, limits.maxFramebufferWidth, limits.maxViewportDimensions[0]}),
                       max_h = std::min({limits.maxImageDimension2D, limits.maxFramebufferHeight, limits.maxViewportDimensions[1]});
        const uint32_t w = aspect::extent(double(width) * scale, max_w),
                       h = std::max(aspect::extent(double(height) * scale, max_h), t.scale == scale ? t.colour.height : 0u);
        if (!t.colour.image || t.colour.width != w || t.colour.height != h || t.scale != scale) {
            Image replacement;
            if (!Image::try_create(replacement, gpu, w, h, kColourFormat,
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                (sorting ? VkImageUsageFlags(VK_IMAGE_USAGE_STORAGE_BIT) : VkImageUsageFlags(0))))
                return nullptr;
            // Keep the previous picture available when only its height grew.
            if (t.colour.width != w || t.scale != scale) t.revision = 0;
            // (One already retired for this picture: this one is of a size refused since, never drawn.)
            if (retired_target.image) t.colour.destroy(gpu);
            else retired_target = t.colour;
            t.colour = replacement;
            t.scale = scale;
            ++remade;
        }
        // The shared attachments: as large as the largest frame buffer, with
        // the samples asked for (set_msaa destroys them when that changes).
        // Nothing outlives a render in them: transient.
        if (!depth.image || depth.width < w || depth.height < h) {
            wait();  // only this renderer's work uses them
            const uint32_t grown_w = std::max(w, depth.width), grown_h = std::max(h, depth.height);
            depth.destroy(gpu);
            if (!Image::try_create(depth, gpu, grown_w, grown_h, depth_format,
                                   VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT, 1, samples))
                return nullptr;
        }
        if (samples > 1 && (!multisampled.image || multisampled.width < w || multisampled.height < h)) {
            wait();
            ++remade;
            const uint32_t grown_w = std::max(w, multisampled.width), grown_h = std::max(h, multisampled.height);
            multisampled.destroy(gpu);
            if (!Image::try_create(multisampled, gpu, grown_w, grown_h, kColourFormat,
                                         multisampled_usage(), 1, samples))
                return nullptr;
        }
        return &t;
    }

    void wait() {
        qilin::host::wait_fence(gpu.device, fence, "a picture");
        collect_timestamps();
    }

    VkPipeline pipeline(uint32_t key) {
        if (const auto it = pipelines.find(uint64_t{samples} << 32 | key); it != pipelines.end()) return it->second;
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vert;
        stages[0].pName = "main";
        stages[1] = stages[0];
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = key & 0x80u ? frag_punch : key & kSortedKey ? (samples > 1 ? frag_sorted_msaa : frag_sorted) : frag;
        const VkVertexInputBindingDescription binding{0, sizeof(HostVertex), VK_VERTEX_INPUT_RATE_VERTEX};
        const VkVertexInputAttributeDescription attributes[4] = {
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(HostVertex, x)},
            {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(HostVertex, u)},
            {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(HostVertex, base)},
            {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(HostVertex, offset)},
        };
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        vi.vertexBindingDescriptionCount = 1;
        vi.pVertexBindingDescriptions = &binding;
        vi.vertexAttributeDescriptionCount = 4;
        vi.pVertexAttributeDescriptions = attributes;
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;  // culled on the CPU, by the hardware's rule
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = static_cast<VkSampleCountFlagBits>(samples);  // (in the map's key)
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = VK_TRUE;  // write and compare are dynamic
        VkPipelineColorBlendAttachmentState att{};
        att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (key & 1u) {
            att.blendEnable = VK_TRUE;
            att.srcColorBlendFactor = att.srcAlphaBlendFactor = blend_factor((key >> 1) & 7u, true);
            att.dstColorBlendFactor = att.dstAlphaBlendFactor = blend_factor((key >> 4) & 7u, false);
            att.colorBlendOp = att.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &att;
        if (key & (kVolumeKey | kSortedKey)) att.colorWriteMask = 0;
        const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
                                          VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP,
                                          VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
                                          VK_DYNAMIC_STATE_STENCIL_REFERENCE};
        VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dy.dynamicStateCount = uint32_t(std::size(dynamic));
        dy.pDynamicStates = dynamic;
        VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        ri.colorAttachmentCount = 1;
        ri.pColorAttachmentFormats = &kColourFormat;
        ri.depthAttachmentFormat = depth_format;
        ri.stencilAttachmentFormat = depth_format;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.pNext = &ri;
        ci.stageCount = 2;
        ci.pStages = stages;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vp;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &ms;
        ci.pDepthStencilState = &ds;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &dy;
        ci.layout = layout;
        VkPipeline p;
        const TimingClock::time_point making = TimingClock::now();
        check(vkCreateGraphicsPipelines(gpu.device, pipeline_cache, 1, &ci, nullptr, &p), "vkCreateGraphicsPipelines");
        stats.shaders_ms += ms_between(making, TimingClock::now());
        pipelines.emplace(uint64_t{samples} << 32 | key, p);
        if (!cache_file.empty()) {  // (written when the game pauses, or ends)
            const std::lock_guard g(save_mutex);
            save_wanted = true;
            save_refused = false;
        }
        return p;
    }

    // The pipeline cache from `file`, if this device and driver wrote it and
    // it is whole (merged into the one in use), and the saver started.
    size_t keep_pipelines(const std::filesystem::path& file) {
        const std::lock_guard writing(file_mutex);
        cache_file = file;
        if (file.empty()) {
            const std::lock_guard lock(save_mutex);
            save_wanted = false;
            return 0;
        }
        cache_file = qilin::host::pipeline_cache::own_file(gpu.properties, file, {kCacheMagic, sizeof(CacheHeader::magic)});
        std::string bytes;
        size_t given = 0;
        if (qilin::host::read_file(cache_file, bytes) && bytes.size() > sizeof(CacheHeader)) {
            CacheHeader h;
            std::memcpy(&h, bytes.data(), sizeof h);
            const auto* data = reinterpret_cast<const uint8_t*>(bytes.data()) + sizeof h;
            const size_t size = bytes.size() - sizeof h;
            const CacheHeader want = cache_header(gpu.properties, data, size);
            if (std::memcmp(&h, &want, sizeof h) == 0) {
                VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
                ci.initialDataSize = size;
                ci.pInitialData = data;
                VkPipelineCache from = VK_NULL_HANDLE;
                if (vkCreatePipelineCache(gpu.device, &ci, nullptr, &from) == VK_SUCCESS) {
                    if (vkMergePipelineCaches(gpu.device, pipeline_cache, 1, &from) == VK_SUCCESS) given = size;
                    vkDestroyPipelineCache(gpu.device, from, nullptr);
                }
            }
        }
        kept_bytes = cache_bytes();
        if (!saver.joinable()) {
            try {
                saver = std::thread([this] { save_loop(); });
            } catch (const std::system_error&) {
                // (None to be had: the pipelines are still written at the end.)
            }
        }
        return given;
    }
    void save_loop() {
        lower_this_thread();  // never ahead of a frame
        std::unique_lock lock(save_mutex);
        for (;;) {
            save_wake.wait(lock, [&] { return save_asked || save_quit; });
            if (save_quit) return;  // (the end writes it: destroy)
            save_asked = false;
            lock.unlock();
            save_pipelines();
            lock.lock();
        }
    }
    void save_pipelines_soon() {
        {
            const std::lock_guard lock(save_mutex);
            if (save_refused) return;  // (the disk took none: again at new pipelines, and at the end)
            save_asked = true;
        }
        save_wake.notify_all();
    }
    size_t cache_bytes() const {
        size_t size = 0;
        return vkGetPipelineCacheData(gpu.device, pipeline_cache, &size, nullptr) == VK_SUCCESS ? size : 0;
    }
    // Written whole or not at all: to a file beside it, then put in its place.
    void save_pipelines() {
        if (qilin::host::device_lost()) return;  // (the file has those up to its last save)
        const std::lock_guard g(file_mutex);
        {
            const std::lock_guard lock(save_mutex);
            if (cache_file.empty() || (!save_wanted && cache_bytes() == kept_bytes)) return;
            // New pipelines can request a second save while this one writes.
            save_wanted = false;
        }
        if (write_pipeline_cache()) return;
        const std::lock_guard lock(save_mutex);
        if (!save_wanted) save_wanted = save_refused = true;  // (else: new pipelines meanwhile)
    }

    // (Without memory for its tens of megabytes it is a save that failed: thrown out of `saver`, it ended the game.)
    bool write_pipeline_cache() try {
        size_t size = 0;
        if (vkGetPipelineCacheData(gpu.device, pipeline_cache, &size, nullptr) != VK_SUCCESS || size == 0) return false;
        std::string data;
        if (size > data.max_size() - sizeof(CacheHeader)) return false;
        data.resize(sizeof(CacheHeader) + size);
        auto* payload = reinterpret_cast<uint8_t*>(data.data() + sizeof(CacheHeader));
        const VkResult result = vkGetPipelineCacheData(gpu.device, pipeline_cache, &size, payload);
        // A growing cache can return a smaller, reusable snapshot.
        if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || size == 0 || size > data.size() - sizeof(CacheHeader))
            return false;
        const CacheHeader h = cache_header(gpu.properties, payload, size);
        std::memcpy(data.data(), &h, sizeof h);
        if (!qilin::host::atomic_write(cache_file, {data.data(), sizeof h + size})) return false;
        kept_bytes = cache_bytes();
        return true;
    } catch (const std::bad_alloc&) {
        return false;
    }

    VkSampler sampler(uint32_t bits) {
        if (const auto it = samplers.find(bits); it != samplers.end()) return it->second;
        // bits: 0-1 the filter, 2 clamp V, 3 clamp U, 4 flip V, 5 flip U, 6-9
        // the D adjust. Clamping wins over flipping.
        const auto mode = [&](bool clamp, bool flip) {
            return clamp ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : flip ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT : VK_SAMPLER_ADDRESS_MODE_REPEAT;
        };
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = bits & 3u ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        // Mip-maps: the nearest level for point and bilinear filtering, both
        // levels blended for trilinear (filters 2 and 3, the hardware's two
        // passes); the D adjust (in quarters, 4 = 1) scales the level of
        // detail, a bias of its log2. A texture without levels has one.
        sci.mipmapMode = (bits & 3u) >= 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.maxLod = VK_LOD_CLAMP_NONE;
        if (const uint32_t d_adjust = (bits >> 6) & 0xFu; d_adjust && gpu.sampler_lod_bias) sci.mipLodBias = std::log2(float(d_adjust) / 4.0f);
        sci.addressModeU = mode(bits & 8u, bits & 32u);
        sci.addressModeV = mode(bits & 4u, bits & 16u);
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        // Anisotropic filtering, an enhancement: only where the game filters
        // (a point-sampled texture keeps its hard texels).
        if ((bits & 3u) && anisotropy > 1.0f) sci.anisotropyEnable = VK_TRUE, sci.maxAnisotropy = anisotropy;
        VkSampler s;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &s), "vkCreateSampler");
        samplers.emplace(bits, s);
        return s;
    }

    // A texture's descriptor set for a sampler: from any pool with room (an
    // evicted texture's sets go back to theirs), the newest first, or a new pool.
    VkDescriptorSet set_for(Texture& t, uint32_t bits) {
        for (const Texture::Set& s : t.sets)
            if (s.bits == bits) return s.set;
        VkDescriptorSet set = VK_NULL_HANDLE;
        TextureSetPool* from = nullptr;
        const auto allocate = [&](TextureSetPool& descriptor_pool) {
            if (descriptor_pool.live == kTextureSetsPerPool) return false;
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool = descriptor_pool.handle;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &set_layout;
            const auto result = vkAllocateDescriptorSets(gpu.device, &ai, &set);
            if (result == VK_ERROR_OUT_OF_POOL_MEMORY || result == VK_ERROR_FRAGMENTED_POOL) return false;
            check(result, "vkAllocateDescriptorSets");
            ++descriptor_pool.live;
            from = &descriptor_pool;
            return true;
        };
        bool found = false;
        for (auto p = set_pools.rbegin(); p != set_pools.rend() && !found; ++p) found = allocate(*p);
        if (!found) {
            const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kTextureSetsPerPool};
            VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
            pci.maxSets = kTextureSetsPerPool;
            pci.poolSizeCount = 1;
            pci.pPoolSizes = &size;
            VkDescriptorPool p;
            check(vkCreateDescriptorPool(gpu.device, &pci, nullptr, &p), "vkCreateDescriptorPool");
            set_pools.push_back({p});
            if (!allocate(set_pools.back())) qilin::host::die("no descriptor set from a new pool");
        }
        const VkDescriptorImageInfo info{sampler(bits), t.image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo = &info;
        vkUpdateDescriptorSets(gpu.device, 1, &w, 0, nullptr);
        t.sets.push_back({bits, set, from});
        return set;
    }

    void release_texture_sets(Texture& texture) {
        for (const Texture::Set& s : texture.sets) {
            check(vkFreeDescriptorSets(gpu.device, s.pool->handle, 1, &s.set), "vkFreeDescriptorSets");
            --s.pool->live;
        }
        texture.sets.clear();
    }

    // Only after the render fence. Keep one empty pool for the next scene.
    void trim_set_pools() {
        bool kept_empty = false;
        for (auto it = set_pools.begin(); it != set_pools.end();) {
            if (it->live) {
                ++it;
            } else if (!kept_empty) {
                kept_empty = true;
                ++it;
            } else {
                vkDestroyDescriptorPool(gpu.device, it->handle, nullptr);
                it = set_pools.erase(it);
            }
        }
    }

    // The textures no render has used for `age` renders, let go. Only
    // after wait(): no work in flight can be using them.
    void evict_textures(uint64_t age = kTextureAge) {
        for (auto it = textures.begin(); it != textures.end();) {
            Texture& t = it->second;
            if (frame - t.used < age) {
                ++it;
                continue;
            }
            release_texture_sets(t);
            t.image.destroy(gpu);
            it = textures.erase(it);
            ++stats.evicted;
        }
    }

    // What texture packs' replacements took the place of: after wait().
    void free_retired() {
        for (Texture& t : retired) {
            release_texture_sets(t);
            t.image.destroy(gpu);
        }
        retired.clear();
    }

    // Everything this render doesn't need, given back to the driver: whether there was anything. Not
    // between a render's recording and its submission's end.
    bool make_room() {
        wait();
        const size_t held = textures.size() + retired.size() + (submitted_target.image ? 1u : 0u);
        submitted_target.destroy(gpu);
        free_retired();
        evict_textures(1);
        return textures.size() != held;
    }

    // What the last picture didn't use, given back (between renders): the textures let go.
    uint32_t release_unused() {
        wait();
        free_retired();
        const uint32_t before = stats.evicted;
        evict_textures(1);
        trim_set_pools();
        stats.cached = uint32_t(textures.size());
        return stats.evicted - before;
    }

    // A texture's image without the memory for it: what isn't needed goes first, and then false (a texture
    // pack's picture gives way to the game's own, that to one half as large): the game ended here.
    bool make_texture_image(Image& image, uint32_t width, uint32_t height, uint32_t levels) {
        constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        const auto made = [&] { return Image::try_create(image, gpu, width, height, kColourFormat, usage, levels, 1, true); };
        return made() || (make_room() && made());
    }
    void say_refusal(std::string what) {
        refusal = std::move(what) + ": the graphics card has no memory left for more";
        std::fprintf(stderr, QILIN_APP ": %s\n", refusal.c_str());
    }

    UploadMemory allocate_upload(size_t texels) {
        const VkDeviceSize bytes = VkDeviceSize{texels} * sizeof(uint32_t);
        UploadStaging& s = staging[frame_slot];
        if (s.chunk < s.chunks.size() && bytes > s.chunks[s.chunk].buffer.size - s.used && s.used) {
            ++s.chunk;
            s.used = 0;
        }
        if (s.chunk == s.chunks.size()) s.chunks.emplace_back();
        UploadStaging::Chunk& chunk = s.chunks[s.chunk];
        Buffer& buffer = chunk.buffer;
        // Resize only an untouched chunk. Already queued uploads keep their
        // buffer and offset until this render's submission has completed.
        if (!s.used) {
            constexpr VkDeviceSize kMiB = 1u << 20;
            const VkDeviceSize floor = s.chunk == 0 ? kMiB :
                2 * std::min(s.chunks[s.chunk - 1].buffer.size, 4 * kMiB);
            const VkDeviceSize capacity = std::max(bytes, floor);
            const bool oversized = frame - chunk.last_heavily_used >= kTextureAge && capacity <= buffer.size / 2;
            if (buffer.size < bytes || oversized) {
                buffer.destroy(gpu);
                buffer = Buffer::host_visible(gpu, capacity, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
                chunk.last_heavily_used = frame;
            }
        }
        const VkDeviceSize at = s.used;
        s.used += bytes;
        chunk.last_used = frame;
        if (s.used >= buffer.size / 2) chunk.last_heavily_used = frame;
        return {buffer.buffer, at, static_cast<uint32_t*>(buffer.mapped) + at / sizeof(uint32_t)};
    }

    static size_t mip_texels(uint32_t width, uint32_t height, uint32_t levels) {
        size_t n = 0;
        for (uint32_t l = 0; l < levels; ++l) n += size_t{std::max(width >> l, 1u)} * std::max(height >> l, 1u);
        return n;
    }

    void record_upload(const Image& image, const UploadMemory& source, bool fresh) {
        if (image.levels > 16) throw rt::Stop{rt::Stop::Unsupported, 0, image.levels};  // the copy's regions (draw)
        uploads.push_back({image.image, source.buffer, image.width, image.height, image.levels, source.at, fresh});
        ++stats.uploads;
    }

    void queue_upload(const Image& image, const uint32_t* rgba, bool fresh) {
        const size_t n = mip_texels(image.width, image.height, image.levels);
        const UploadMemory source = allocate_upload(n);
        std::memcpy(source.pixels, rgba, n * sizeof(uint32_t));
        record_upload(image, source, fresh);
    }

    void record_uploads() {
        if (uploads.empty()) return;

        // Each upload targets a different image. Transition them together so
        // the transfers can run without barriers between independent copies.
        upload_barriers.resize(uploads.size());
        for (size_t i = 0; i < uploads.size(); ++i) {
            const Upload& u = uploads[i];
            VkImageMemoryBarrier2& barrier = upload_barriers[i];
            barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            if (!u.fresh) {
                barrier.srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT;
                barrier.srcAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
            }
            barrier.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
            barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            barrier.oldLayout = u.fresh ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = u.image;
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, u.levels, 0, 1};
        }
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.imageMemoryBarrierCount = uint32_t(upload_barriers.size());
        dependency.pImageMemoryBarriers = upload_barriers.data();
        vkCmdPipelineBarrier2(cmd, &dependency);

        for (const Upload& u : uploads) {
            VkBufferImageCopy regions[16]{};
            VkDeviceSize at = u.at;
            for (uint32_t l = 0; l < u.levels; ++l) {
                const uint32_t w = std::max(u.width >> l, 1u), h = std::max(u.height >> l, 1u);
                regions[l].bufferOffset = at;
                regions[l].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1};
                regions[l].imageExtent = {w, h, 1};
                at += VkDeviceSize{w} * h * 4;
            }
            vkCmdCopyBufferToImage(cmd, u.buffer, u.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, u.levels, regions);
        }

        for (VkImageMemoryBarrier2& barrier : upload_barriers) {
            barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
            barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            barrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
            barrier.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
        vkCmdPipelineBarrier2(cmd, &dependency);
    }

    void request_pack(Texture& texture, const PackKey& key, const std::filesystem::path& file, bool mipmapped) {
        if (!loader) loader = std::make_unique<PackLoader>(std::min(4096u, gpu.properties.limits.maxImageDimension2D), pack_epoch);
        texture.pack_retry = !pack_requested.contains(key) && !loader->request(key, file, mipmapped);
        if (!texture.pack_retry) pack_requested.insert(key);
    }

    // The texture a polygon names, decoded again if video memory or its
    // palette changed since it last was.
    Texture& texture_for(const Source& src, uint32_t tsp, uint32_t tcw) {
        tcw &= ~texture::kMirroredAddressBit;
        // A mip-mapped texture is square: the chip ignores its V size and takes the U size for it
        // (Dreamcast/Dev.Box System Architecture, the TSP instruction word). One whose sizes
        // differed ended the game.
        if (texture::mipmapped(tcw)) tsp = (tsp & ~7u) | ((tsp >> 3) & 7u);
        texture::Params p;
        p.tcw = tcw, p.width = u_size(tsp), p.height = v_size(tsp);
        p.stride = texture::stride_select(tcw) ? src.stride : 0;
        p.palette_format = src.palette_format, p.palette = src.palette;
        const uint64_t key = uint64_t{tcw} | uint64_t{tsp & 0x3Fu} << 32 | uint64_t{p.stride} << 38;
        Texture& t = textures[key];
        if (t.used == frame) return t;
        t.used = frame;
        const bool fresh = !t.image.image;
        if (fresh) t.bytes = texture::bytes(p);
        const uint64_t generation = src.generation(texture::address(tcw), t.bytes);
        uint64_t palette_hash = 0;
        if (texture::paletted(tcw)) {
            if (!src.palette) throw rt::Stop{rt::Stop::Unsupported, 0, tcw};
            const uint32_t base = texture::palette_base(tcw);
            if (texture::format(tcw) == texture::kPalette4)
                palette_hash = palettes4[base / 16].get(src.palette + base, src.palette_format, frame);
            else
                palette_hash = palettes8[base / 256].get(src.palette + base, src.palette_format, frame);
        }
        if (!fresh && generation == t.generation && palette_hash == t.palette_hash) {
            if (t.pack_retry) {
                const auto replacement = pack_files.find(t.pack);
                if (replacement != pack_files.end())
                    request_pack(t, t.pack, replacement->second, texture::levels(p) > 1);
            }
            return t;
        }
        t.generation = generation, t.palette_hash = palette_hash;
        struct Timed {
            double& ms;
            TimingClock::time_point from = TimingClock::now();
            ~Timed() { ms += ms_between(from, TimingClock::now()); }
        } const timed{stats.textures_ms};
        raw.resize(t.bytes);
        src.read(texture::address(tcw), raw.data(), t.bytes);
        const uint32_t levels = texture::levels(p);
        const PackImage* replacement = nullptr;
        std::filesystem::path dump_file;
        uint64_t hash = 0;
        t.pack = {};
        t.pack_retry = false;
        if (!pack_files.empty() || pack_dump_enabled) {  // hashed only when there's something to match or dump
            // Named by what is drawn of it: not by the leftovers in the bytes nothing reads, nor by
            // the palette's place and the entries beside its own (issue #16).
            const auto name_of = [&](uint32_t format_bits, uint64_t colours) {
                const uint32_t shape[] = {format_bits, tsp & 0x3Fu, p.stride, uint32_t(colours), uint32_t(colours >> 32)};
                return hash_words(shape, 5, hash_bytes(names.data(), names.size(), 0xCBF29CE484222325ull));
            };
            names.assign(raw.begin(), raw.end());
            texture::blank_unread(p, names.data());
            uint64_t colours = 0;
            if (texture::paletted(tcw)) {
                uint32_t entries[256];
                texture::palette_read(p, names.data(), entries);
                colours = hash_words(entries, texture::palette_count(tcw), 0xCBF29CE484222325ull ^ (p.palette_format & 3u));
            }
            const uint32_t format_bits = (tcw & (texture::paletted(tcw) ? 0xF8000000u : 0xFE000000u)) >> 21;
            hash = name_of(format_bits, colours);
            if (pack_dump_enabled && !dumped.contains(hash)) {
                dump_file = pack_dump / pack_name(p.width, p.height, hash);
                std::error_code ec;
                if (std::filesystem::is_regular_file(dump_file, ec)) {
                    dumped.insert(hash);
                    dump_file.clear();
                }
            }
            PackKey pack{p.width, p.height, hash};
            auto it = pack_files.find(pack);
            if (it == pack_files.end() && !pack_files.empty() &&
                (names != raw || format_bits != tcw >> 21 || colours != palette_hash)) {
                // A pack made before that has the names given then, with everything in them: as it was
                // read, or (0.21 to 0.22) with a mip-mapped 16-bit texture's first 6 bytes zeroed.
                const auto look = [&] {
                    const PackKey old{p.width, p.height, name_of(tcw >> 21, palette_hash)};
                    const auto named = pack_files.find(old);
                    if (named != pack_files.end()) pack = old, it = named;
                    return named != pack_files.end();
                };
                names.assign(raw.begin(), raw.end());
                if (!look() && texture::mipmapped(tcw) && !texture::vq(tcw) && !texture::paletted(tcw)) {
                    std::fill_n(names.begin(), 6, uint8_t{0});
                    look();
                }
            }
            if (it != pack_files.end() && !pack_refused.contains(pack)) {
                t.pack = pack;
                if (const auto ready = pack_ready.find(pack); ready != pack_ready.end()) {
                    replacement = &ready->second;
                    ++stats.replaced;
                } else if (!pack_requested.contains(pack)) {
                    request_pack(t, pack, it->second, levels > 1);
                }
            }
        }
        // A replacement of another size (or none now, after one): a new
        // image; the old one and its sets go once the GPU is done with them.
        bool new_image = false;
        const auto image_for = [&](uint32_t width, uint32_t height, uint32_t image_levels) {
            if (t.image.image && t.image.width == width && t.image.height == height && t.image.levels == image_levels) return true;
            Image next;
            if (!make_texture_image(next, width, height, image_levels)) return false;
            if (t.image.image) {
                Texture old;
                old.image = t.image, old.sets = std::move(t.sets);
                retired.push_back(std::move(old));
                t.sets.clear();
            }
            t.image = next;
            return new_image = true;
        };
        if (replacement && !image_for(replacement->width, replacement->height, replacement->levels)) {
            // Not asked for again until the packs change.
            if (pack_refused.empty()) say_refusal("Some of the texture pack's pictures are left out");
            pack_refused.insert(t.pack);
            t.pack = {};
            replacement = nullptr;
            --stats.replaced;
        }
        if (!replacement) {
            const auto own = [&] {
                const uint32_t w = std::max(p.width >> t.halved, 1u), h = std::max(p.height >> t.halved, 1u);
                return image_for(w, h, levels > t.halved ? levels - t.halved : 1u);
            };
            while (!own()) {
                if (std::max(p.width, p.height) >> t.halved <= 1)
                    qilin::host::die("the graphics card has no memory left, even for a texture of the game's: close other programs");
                if (!std::exchange(said_halved, true)) say_refusal("Some textures are drawn smaller");
                ++t.halved;
            }
        }
        if (new_image && fresh) ++stats.textures;
        UploadMemory original;
        const bool smaller = !replacement && t.halved;  // (made smaller in ordinary memory first)
        if (!replacement || !dump_file.empty()) {
            const size_t texels = mip_texels(p.width, p.height, levels);
            uint32_t* decoded;
            if (dump_file.empty() && !smaller) {
                original = allocate_upload(texels);
                decoded = original.pixels;
            } else {
                // The PNG writer reads from ordinary CPU memory, even if
                // the original is also needed for this render.
                dump_texels.resize(texels);
                decoded = dump_texels.data();
            }
            for (uint32_t l = 0, at = 0; l < levels; ++l) {
                texture::decode_level(p, raw.data(), l, decoded + at);
                at += std::max(p.width >> l, 1u) * std::max(p.height >> l, 1u);
            }
            if (!dump_file.empty()) dump_texture(dump_file, p.width, p.height, decoded, hash);
        }
        if (replacement) queue_upload(t.image, replacement->pixels.data(), new_image);
        else if (smaller) {
            // Its own smaller levels where it has them, else its largest halved.
            size_t from = 0;
            if (levels > t.halved) from = mip_texels(p.width, p.height, t.halved);
            else {
                dump_texels.resize(size_t{p.width} * p.height);
                if (!mip_chain(dump_texels, p.width, p.height, t.halved + 1)) throw std::bad_alloc();
                from = mip_texels(p.width, p.height, t.halved);
            }
            queue_upload(t.image, dump_texels.data() + from, new_image);
        }
        else if (!dump_file.empty()) queue_upload(t.image, dump_texels.data(), new_image);
        else record_upload(t.image, original, new_image);
        return t;
    }

    // Made and written on the file writer's thread (a new scene's hundreds of textures stopped the picture).
    void dump_texture(const std::filesystem::path& file, uint32_t width, uint32_t height, const uint32_t* pixels, uint64_t hash) {
        constexpr size_t kMost = 64u << 20;
        const size_t texels = size_t{width} * height, bytes = texels * 4;
        bool full = false;
        {
            const std::lock_guard lock(dumps->m);
            full = dumps->bytes && dumps->bytes + bytes > kMost;
            dumps->bytes += bytes;
        }
        if (full) (void)qilin::host::file_writer().wait();  // (a disk slower than the game: the memory doesn't grow without end)
        dumped.insert(hash);
        qilin::host::file_writer().post([to = dumps, file, width, height, hash, bytes, copy = std::vector<uint32_t>(pixels, pixels + texels)] {
            std::string error;
            const auto result = qilin::host::save_new_png(file, width, height, copy.data(), error);
            if (result == qilin::host::NewPng::failed)
                std::fprintf(stderr, "texture pack: cannot dump %s: %s\n", qilin::utf8_path(file).c_str(), error.c_str());
            const std::lock_guard lock(to->m);
            to->bytes -= bytes;
            to->done.emplace_back(hash, result);
        });
    }
    // One that couldn't be written may be dumped the next time it is decoded.
    void take_dumps() {
        const std::lock_guard lock(dumps->m);
        for (const auto& [hash, result] : dumps->done) {
            if (result == qilin::host::NewPng::failed) dumped.erase(hash);
            else if (result == qilin::host::NewPng::written) ++stats.dumped;
        }
        dumps->done.clear();
    }

    const TextureBinding& binding_for(const Source& src, uint32_t tsp, uint32_t tcw, uint32_t sampler) {
        const uint32_t variant = (tsp & 0x3Fu) | sampler << 6;
        const uint64_t key = uint64_t{tcw} | uint64_t{variant} << 32;
        const uint32_t bucket = ((tcw ^ (variant * 0x85EBCA6Bu)) * 0x9E3779B1u) >> 24;
        TextureBinding& binding = texture_bindings[bucket];
        // Stride and palette format are fixed within a render. On the next
        // render the texture cache checks VRAM and palette changes again.
        if (binding.frame == frame && binding.key == key) return binding;
        Texture& texture = texture_for(src, tsp, tcw);
        binding = {frame, key, set_for(texture, sampler), texture.image.width, texture.image.height};
        return binding;
    }

    // Texture packs: see Renderer::set_texture_packs.
    void set_texture_packs(const std::filesystem::path& load, const std::filesystem::path& dump, bool again = false) {
        if (load == pack_load && dump == pack_dump && !again) return;
        pack_load = load, pack_dump = dump;
        pack_files.clear(), dumped.clear();
        ++pack_epoch;
        if (loader) loader->set_epoch(pack_epoch);
        pack_ready.clear(), pack_order.clear(), pack_requested.clear(), pack_refused.clear();
        pack_bytes = 0;
        std::error_code ec;
        pack_dump_enabled = !dump.empty();
        if (pack_dump_enabled) {
            std::filesystem::create_directories(dump, ec);
            if (ec) {
                std::fprintf(stderr, "texture pack: cannot make dump folder %s: %s\n", qilin::utf8_path(dump).c_str(), ec.message().c_str());
                pack_dump_enabled = false;
                ec.clear();
            }
        }
        if (!load.empty() && std::filesystem::is_directory(load, ec)) {
            for (auto it = std::filesystem::recursive_directory_iterator(load, std::filesystem::directory_options::skip_permission_denied, ec);
                 !ec && it != std::filesystem::recursive_directory_iterator();
                 it.increment(ec)) {
                PackKey key;
                std::error_code entry_error;
                if (!it->is_regular_file(entry_error) ||
                    !parse_pack_name(qilin::utf8_path(it->path().filename()), key.width, key.height, key.hash)) continue;
                const auto [at, added] = pack_files.emplace(key, it->path());
                if (!added) {
                    if (it->path() < at->second) at->second = it->path();
                    std::fprintf(stderr, "texture pack: duplicate replacement, using %s\n", qilin::utf8_path(at->second).c_str());
                }
            }
            if (ec) std::fprintf(stderr, "texture pack: cannot finish scanning %s: %s\n", qilin::utf8_path(load).c_str(), ec.message().c_str());
        }
        for (auto& [k, t] : textures) t.generation = ~uint64_t{0};  // decoded (and looked up) again when next used
        stats.pack_files = uint32_t(pack_files.size());
    }

    // The replacements read since the last render: kept, and the textures
    // waiting for them decoded again when next drawn.
    void collect_pack_images() {
        if (!loader) return;
        std::vector<std::pair<PackKey, PackImage>> got;
        loader->take(pack_epoch, got);
        for (auto& [key, image] : got) {
            pack_bytes += image.pixels.size() * sizeof(uint32_t);
            pack_order.push_back(key);
            pack_ready[key] = std::move(image);
            for (auto& [k, t] : textures)
                if (t.pack == key) t.generation = ~uint64_t{0};
        }
        while (pack_bytes > kPackCache && pack_order.size() > 1) {
            const PackKey oldest = pack_order.front();
            pack_order.pop_front();
            pack_bytes -= pack_ready[oldest].pixels.size() * sizeof(uint32_t);
            pack_ready.erase(oldest);
            pack_requested.erase(oldest);  // read again if a texture wants it again
        }
    }

    static bool sane(const ta::Vertex& a, int volume) {
        constexpr float kFar = 1e6f;  // pixels: far beyond any picture
        return std::isfinite(a.z) && std::fabs(a.x) < kFar && std::fabs(a.y) < kFar &&
               std::isfinite(a.u[volume]) && std::isfinite(a.v[volume]);
    }
    static constexpr float kMinZ = 1e-12f;
    static float clean_z(float z) { return z > 0.0f && std::isfinite(z) ? z : kMinZ; }

    // A polygon affected by the modifier volumes: its PCW's bit 7 (and, in
    // the two-volume mode, its two volumes, bit 6).
    bool modified(const ta::Strip& s) const { return (s.pcw & 0x80u) && (cheap || s.two_volumes); }

    // A strip's triangles in one of its volumes (0, or 1: the second, drawn
    // where the modifier volumes enclose it, in the two-volume mode).
    // A 2D overlay, kept its shape when the picture is widened: flat (every
    // vertex at one depth), and in front of the world (the depth test off, or
    // a depth the world never reaches: both games' HUDs and menus are at 1/w
    // from 0.5, their worlds below 0.15), and not a fill across the whole
    // picture (a fade, a flash: widened with the scene to cover it). A
    // picture across the whole screen stays a 4:3 picture, never stretched.
    static bool overlay(const Source& src, const ta::Strip& s, const ta::Vertex* v) {
        if (!hud::overlay(src.width, s, v) || hud::player_fill(src.hud_viewports, s, v)) return false;
        // Something covering more than the whole screen (18 Wheeler's fades between scenes, a
        // sprite twice its width) is a fill over the picture, spread with the scene to cover it.
        float x0 = v[0].x, x1 = v[0].x, y0 = v[0].y, y1 = v[0].y;
        for (uint32_t k = 1; k < s.count; ++k)
            x0 = std::min(x0, v[k].x), x1 = std::max(x1, v[k].x), y0 = std::min(y0, v[k].y), y1 = std::max(y1, v[k].y);
        return !(x0 <= 0.0f && x1 - x0 > float(src.width) && y0 <= 0.0f && y1 >= float(src.height));
    }
    // Flat: every vertex at one depth, or a sprite (a rectangle facing the
    // screen; the games' 2D sprites can give their corners unrelated depths).
    static bool flat(const ta::Strip& s, const ta::Vertex* v) {
        if (s.sprite) return true;
        for (uint32_t k = 1; k < s.count; ++k)
            if (v[k].z != v[0].z) return false;
        return true;
    }
    // A 2D panel set against the screen's left or right edge, its full height
    // (18 Wheeler's stage map, beside the harbour it flies over, with the
    // stage's name across both): the game composed the picture for its 4:3
    // frame, so it is shown so, never widened; widened, the panel would end in
    // the middle of the screen with the world beyond it. (Something wider
    // than the screen, a wipe passing over it, isn't a panel.)
    static bool side_panel(const Source& src) {
        const ta::Scene& scene = *src.scene;
        const float w = float(src.width), h = float(src.height);
        for (const ta::List list : {ta::kOpaque, ta::kPunchThrough, ta::kTranslucent})
            for (const ta::Strip& s : scene.strips(list)) {
                if (s.count < 3 || !s.textured) continue;
                const ta::Vertex* v = scene.vertices.data() + s.first;
                if (!overlay(src, s, v)) continue;
                float x0 = v[0].x, x1 = v[0].x, y0 = v[0].y, y1 = v[0].y;
                for (uint32_t k = 1; k < s.count; ++k)
                    x0 = std::min(x0, v[k].x), x1 = std::max(x1, v[k].x), y0 = std::min(y0, v[k].y), y1 = std::max(y1, v[k].y);
                if (y0 <= 0.0f && y1 >= h && x1 - x0 < w && (x0 <= 0.0f || x1 >= w)) return true;
            }
        return false;
    }
    // A picture with nothing of a world in it, every polygon flat (the menus
    // and their backdrops, the logos, a loading screen; a world always has
    // polygons at more than one depth): it is the game's 4:3 picture, shown
    // so, never widened. Widened, its parts that the game puts at or past its
    // screen's edges (a menu's buttons running off it) would end in the middle
    // of the wider screen.
    static bool flat_picture(const ta::Scene& scene) {
        if (!scene.modifiers(ta::kOpaqueModifier).empty() || !scene.modifiers(ta::kTranslucentModifier).empty()) return false;
        bool any = false;
        for (const ta::List list : {ta::kOpaque, ta::kPunchThrough, ta::kTranslucent})
            for (const ta::Strip& s : scene.strips(list)) {
                if (s.count < 3) continue;
                if (!flat(s, scene.vertices.data() + s.first)) return false;
                any = true;
            }
        return any;
    }

    void add_strip(const Source& src, const ta::Strip& s, const ta::Vertex* v, bool background, int vol = 0, hud::Placement placement = {}) {
        if (s.count < 3) return;
        const uint32_t tsp = s.tsp[vol];
        const bool translucent = s.list == ta::kTranslucent, punch = s.list == ta::kPunchThrough;
        const bool second_volumes = !cheap && !background && modified(s);  // its second volume is drawn too
        Draw d;
        d.pipeline = pipeline_key(translucent, src_blend(tsp), dst_blend(tsp), punch);
        d.flags = (s.textured ? 1u : 0u) | (s.pcw & 0x04u ? 2u : 0u) | (use_alpha(tsp) ? 4u : 0u) | (ignore_texture_alpha(tsp) ? 8u : 0u) |
                  shading(tsp) << 4;
        if (s.textured && texture::format(s.tcw[vol]) == texture::kBump) d.flags |= kBumpFlag;
        if (s.textured && !gpu.sampler_lod_bias) d.flags |= ((tsp >> 8) & 0xFu) << kLodAdjustShift;
        d.depth = background ? 7u : depth_mode(s.isp);
        d.depth_write = !z_write_off(s.isp);
        d.hud = placement;
        d.overlay = !background && (placement.frame || hud::in_view(src.hud_viewports, s.pcw, s.clip) ||
                                  (src.ui_scene ? !hud::screen_fill(src.width, s, v)
                                                : (src.widen != 1.0f || placement.player >= 0) && overlay(src, s, v)));
        d.round_view = !background && !d.overlay && src.widen != 1.0f && hud::round_view(src.hud_viewports, s.pcw, s.clip);
        if (opaque_volumes && !translucent) d.stencil = !background && modified(s) ? Stencil::mark_shadow : Stencil::mark_none;
        if (vol == 1 && !translucent) {
            // Where the first volume's surface is the one seen and inside a
            // volume: the same triangles at the same depth, over it.
            d.depth = 2, d.depth_write = false, d.stencil = Stencil::shade;
        }
        // A translucent polygon tests itself against the translucent modifier
        // volumes, pixel by pixel (pvr.frag): darkened inside them (cheap
        // shadows), or each volume drawn only on its own side of them.
        if (translucent_volumes && translucent && !background && modified(s)) {
            if (cheap) d.flags |= kInVolumesFlag;
            else d.flags |= vol == 0 ? kOutsideVolumesFlag : kInsideVolumesFlag;
        } else if (translucent && second_volumes && vol == 1) {
            return;  // no translucent modifier volume: nothing is inside one
        }
        switch (fog_mode(tsp)) {
        case 0: d.flags |= kTableFogFlag; break;
        case 1: d.flags |= kVertexFogFlag; break;
        case 3: d.flags |= kTableFog2Flag; break;
        default: break;  // 2: no fog
        }
        if (colour_clamp(tsp)) d.flags |= kClampFlag;
        // The user tile clip (PCW bits 17-16): 0 none; 1 is reserved, and clips nothing.
        if (const uint32_t clip = (s.pcw >> 16) & 3u; clip >= 2 && !background) {
            d.flags |= clip << kClipShift;
            d.clip = uint32_t{s.clip[0]} | uint32_t{s.clip[1]} << 8 | uint32_t{s.clip[2]} << 16 | uint32_t{s.clip[3]} << 24;
        }
        if (d.overlay && src.widen > 1.0f && !placement.frame && placement.player < 0) {
            // Kept to the game's own screen, the centred 4:3 part (in the game's pixels, pvr.frag): what
            // it puts past its edges (text waiting to slide in, a backdrop drawn a tile too wide) stays
            // out of sight, as on the console. An inside clip of its own is cut to the screen too; an
            // outside one is kept as it is.
            const uint32_t x1 = std::clamp((src.width + 31) / 32, 1u, 64u) - 1, y1 = std::clamp((src.height + 31) / 32, 1u, 16u) - 1;
            const uint32_t own = (s.pcw >> 16) & 3u;
            if (own < 2) {  // none (or the reserved 1)
                d.flags |= 2u << kClipShift;
                d.clip = x1 << 16 | y1 << 24;
            } else if (own == 2) {
                d.clip = (d.clip & 0xFFFFu) | std::min(d.clip >> 16 & 0xFFu, x1) << 16 | std::min(d.clip >> 24, y1) << 24;
            }
        }
        d.first = uint32_t(indices.size());
        const bool gouraud = s.pcw & 0x02u;
        // A sprite (a strip A, B, D, C of its own, ta.cpp) is culled when small (mode 1) as a polygon is;
        // its facing isn't tested.
        const uint32_t cull = background ? 0u : s.sprite ? (cull_mode(s.isp) == 1 ? 1u : 0u) : cull_mode(s.isp);
        // Gouraud: each of the strip's vertices once (when a triangle that's
        // kept first names it, so a dropped one's never reaches the buffer),
        // its triangles by index. Flat: each triangle's own three, its last
        // vertex's colour on all of them.
        const float ui = d.overlay && !d.hud.frame ? aspect::ui_scale(src.widen) : 1.0f;
        const float scale_x = d.hud.frame && !d.hud.frame_vertical ? src.widen : ui;
        const float move_y = d.overlay ? (1.0f - ui) * float(src.height) * 0.5f : 0.0f;
        const bool tile = s.textured && s.count == 4 && !background && !s.two_volumes && (scale > 1 || ui != 1.0f) && !d.hud.frame &&
                          !d.hud.frame_sliced && ((tsp >> 13) & 3u) != 0 && !texture::mipmapped(s.tcw[vol]) &&
                          pixel_quad(v, u_size(tsp), v_size(tsp));
        const bool cut = tile && even_colours(v, gouraud);
        // A tile is clamped to its texture too, not repeated: all there is for one of uneven colours, and with
        // multisampling a pixel partly covered is sampled at its centre, which can lie a little past the cut.
        const uint32_t sampler = sampler_bits(tsp) | (tile ? 12u : 0u);
        HostVertex* const first_vertex = vertices.room(cut ? 16 : gouraud ? s.count : size_t{s.count - 2} * 3);
        HostVertex* next_vertex = first_vertex;
        uint32_t* const first_index = indices.room(cut ? 54 : size_t{s.count - 2} * 3);
        uint32_t* triangle = first_index;
        const uint32_t vertex_base = uint32_t(vertices.size());
        const auto add = [&](const ta::Vertex& a, const ta::Vertex& c) {
            HostVertex& h = *next_vertex;
            h.x = a.x * scale_x, h.y = a.y * ui + move_y + d.hud.y, h.z = clean_z(a.z), h.u = a.u[vol], h.v = a.v[vol];
            if (d.hud.frame_sliced) {
                const auto& r = src.hud_viewports.safe[0];
                const float edge = src.hud_viewports.frame_tile, fit = aspect::ui_scale(src.widen);
                h.x = hud::frame_coordinate(a.x, r.x, r.x + r.width, edge, src.widen, fit);
                h.y = hud::frame_coordinate(a.y, r.y, r.y + r.height, edge, 1, fit);
            }
            std::memcpy(h.base, c.base[vol], sizeof h.base), std::memcpy(h.offset, c.offset[vol], sizeof h.offset);
            z_max = std::max(z_max, h.z);
            return vertex_base + uint32_t(next_vertex++ - first_vertex);
        };
        // Consecutive triangles share two corners. Keep their emitted
        // indices in a sliding window, including across rejected triangles.
        uint32_t emitted[3] = {~0u, ~0u, ~0u};
        // Check each vertex once.
        uint32_t valid = uint32_t(sane(v[0], vol)) << 1 | uint32_t(sane(v[1], vol));
        // A pixel_quad is cut in nine: its middle between the outermost texels' centres, and round it a border
        // that keeps to those centres, so that nothing from beyond its own texels is filtered in.
        uint32_t strip_triangles = s.count - 2;
        if (cut) {
            bool shown = sane(v[0], vol) && sane(v[1], vol) && sane(v[2], vol) && sane(v[3], vol);
            if (!shown) stats.dropped += 2;
            const float area = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y);
            if (shown && cull != 0 && (cull == 1 ? std::fabs(area) < src.cull_value : cull == 2 ? area < 0.0f : area > 0.0f)) {
                stats.culled += 2;
                shown = false;
            }
            if (shown) {
                const TextureBinding& texture = binding_for(src, tsp, s.tcw[vol], sampler);
                const bool across = v[1].y == v[0].y;
                // Half a texel, as a part of the way from the first corner to the second and to the third.
                const auto inset = [&](const ta::Vertex& to) {
                    const float half = to.u[0] != v[0].u[0] ? 0.5f / (float(std::max(texture.width, 1u)) * std::fabs(to.u[0] - v[0].u[0]))
                                                            : 0.5f / (float(std::max(texture.height, 1u)) * std::fabs(to.v[0] - v[0].v[0]));
                    return std::min(half, 0.5f);
                };
                const float near_b = inset(v[1]), near_c = inset(v[2]);
                const float along_b[4] = {0.0f, near_b, 1.0f - near_b, 1.0f}, along_c[4] = {0.0f, near_c, 1.0f - near_c, 1.0f};
                const auto mix = [](float a, float b, float c, float to_b, float to_c) { return a + (b - a) * to_b + (c - a) * to_c; };
                for (uint32_t row = 0; row < 4; ++row)
                    for (uint32_t column = 0; column < 4; ++column) {
                        const float b = along_b[column], c = along_c[row];
                        ta::Vertex p = v[0];
                        if (across) p.x = mix(v[0].x, v[1].x, v[0].x, b, 0), p.y = mix(v[0].y, v[0].y, v[2].y, 0, c);
                        else p.x = mix(v[0].x, v[0].x, v[2].x, 0, c), p.y = mix(v[0].y, v[1].y, v[0].y, b, 0);
                        const float in_b = std::clamp(b, near_b, 1.0f - near_b), in_c = std::clamp(c, near_c, 1.0f - near_c);
                        p.u[vol] = mix(v[0].u[vol], v[1].u[vol], v[2].u[vol], in_b, in_c);
                        p.v[vol] = mix(v[0].v[vol], v[1].v[vol], v[2].v[vol], in_b, in_c);
                        if (gouraud)
                            for (uint32_t k = 0; k < 4; ++k) {
                                p.base[vol][k] = mix(v[0].base[vol][k], v[1].base[vol][k], v[2].base[vol][k], b, c);
                                p.offset[vol][k] = mix(v[0].offset[vol][k], v[1].offset[vol][k], v[2].offset[vol][k], b, c);
                            }
                        add(p, gouraud ? p : v[3]);
                    }
                const float depth_sum = 3.0f * clean_z(v[0].z);  // (as the strip's triangles have it)
                for (uint32_t row = 0; row < 3; ++row)
                    for (uint32_t column = 0; column < 3; ++column) {
                        const uint32_t at = vertex_base + row * 4 + column;
                        for (const uint32_t corner : {0u, 1u, 4u, 1u, 5u, 4u}) *triangle++ = at + corner;
                        if (collect_depths) translucent_depths.insert(translucent_depths.end(), 2, std::bit_cast<uint32_t>(depth_sum));
                    }
                stats.triangles += 2;
            }
            strip_triangles = 0;
        }
        for (uint32_t i = 0; i < strip_triangles; ++i) {
            const ta::Vertex* t[3] = {&v[i], &v[i + 1], &v[i + 2]};
            // A vertex off in the infinite (or not a number) is the game's
            // business on the console, where the hardware draws nothing of
            // it; a GPU's rasteriser may not cope. Such triangles are dropped.
            emitted[0] = emitted[1], emitted[1] = emitted[2], emitted[2] = ~0u;
            valid = (valid << 1 | uint32_t(sane(*t[2], vol))) & 7u;
            if (valid != 7u) {
                ++stats.dropped;
                continue;
            }
            if (cull != 0) {
                // The triangle's signed area on the screen (its determinant); a strip's odd triangles
                // wind the other way. Mode 1 culls the small ones, below FPU_CULL_VAL.
                float area = (t[1]->x - t[0]->x) * (t[2]->y - t[0]->y) - (t[2]->x - t[0]->x) * (t[1]->y - t[0]->y);
                if (i & 1u) area = -area;
                if (cull == 1 ? std::fabs(area) < src.cull_value : cull == 2 ? area < 0.0f : area > 0.0f) {
                    ++stats.culled;
                    continue;
                }
            }
            for (uint32_t k = 0; k < 3; ++k) {
                if (!gouraud) {
                    *triangle++ = add(*t[k], *t[2]);
                    continue;
                }
                uint32_t& at = emitted[k];
                if (at == ~0u) at = add(*t[k], *t[k]);
                *triangle++ = at;
            }
            if (collect_depths) {
                // The coordinates passed sane(), so only nonpositive depths
                // need the same replacement as the emitted vertices.
                const float z = (t[0]->z > 0.0f ? t[0]->z : kMinZ) +
                                (t[1]->z > 0.0f ? t[1]->z : kMinZ) +
                                (t[2]->z > 0.0f ? t[2]->z : kMinZ);
                translucent_depths.push_back(std::bit_cast<uint32_t>(z));
            }
            ++stats.triangles;
        }
        vertices.added(size_t(next_vertex - first_vertex)), indices.added(size_t(triangle - first_index));
        d.count = uint32_t(indices.size()) - d.first;
        if (d.count == 0) return;
        d.set = s.textured ? binding_for(src, tsp, s.tcw[vol], sampler).set : set_for(white, 0);
        // (Fragments of one draw at the same depth are blended in the order the GPU met them, which two
        // runs needn't share: sun glares lying over each other. An exact run draws each on its own, in order.)
        if (!draws.empty() && draws.back().same_state(d) && !(translucent && exact_time()) && draws.back().first + draws.back().count == d.first) draws.back().count += d.count;
        else draws.push_back(d);
    }

    // The translucent modifier volumes, for pvr.frag: a header (the volume
    // count, the shadow's factor, the depth scale, the picture's pixels per
    // scene pixel), then per volume its
    // bounds on screen and its triangles' range, then the triangles (a vec4
    // of conservative xy bounds followed by three x/y/z/clip vec4s).
    // False if there are none.
    bool volumes_dropped_logged = false;  // collect_translucent_volumes said once that a scene had too many
    bool volume_bounds = true;
    bool collect_translucent_volumes(const Source& src, const ta::Scene& scene) {
        volume_data.assign(kTrianglesAt, 0.0f);
        uint32_t volumes = 0, first = 0;
        bool excluded[kMaxVolumes] = {};  // an exclusion volume: its area is outside it (pvr.frag)
        float box[4] = {1e30f, 1e30f, -1e30f, -1e30f};
        const auto end_volume = [&](bool exclusion) {
            const uint32_t count = uint32_t((volume_data.size() - kTrianglesAt) / 16) - first;
            if (count == 0) return;
            if (volumes == kMaxVolumes) {
                // More than pvr.frag holds: the rest are left out (their polygons drawn as outside
                // every volume, unshadowed) rather than ending the game over a busy scene.
                volume_data.resize(kTrianglesAt + size_t{first} * 16);
                box[0] = box[1] = 1e30f, box[2] = box[3] = -1e30f;
                if (!volumes_dropped_logged) {
                    volumes_dropped_logged = true;
                    rt::log("renderer: a scene has more than %u translucent modifier volumes: the rest aren't drawn", kMaxVolumes);
                }
                return;
            }
            float* v = volume_data.data() + kVolumesAt + volumes * 8;
            std::memcpy(v, box, sizeof box);
            const uint32_t range[2] = {first, count};
            std::memcpy(v + 4, range, sizeof range);
            excluded[volumes] = exclusion;
            ++volumes, first += count;
            box[0] = box[1] = 1e30f, box[2] = box[3] = -1e30f;
        };
        for (const ta::Modifier& m : scene.modifiers(ta::kTranslucentModifier)) {
            // The user tile clip, in each triangle's first corner's fourth
            // word (pvr.frag): the mode (bits 21-20), then the rectangle in
            // tiles (x min 6 bits, y min 4, x max 6, y max 4).
            const uint32_t mode = (m.pcw >> 16) & 3u;  // (1 is reserved, and clips nothing)
            const uint32_t clip_word = mode < 2 ? 0u
                                                 : mode << 20 | uint32_t{m.clip[0] & 0x3Fu} << 14 | uint32_t{m.clip[1] & 0xFu} << 10 |
                                                       uint32_t{m.clip[2] & 0x3Fu} << 4 | uint32_t{m.clip[3] & 0xFu};
            float clip_bits;
            std::memcpy(&clip_bits, &clip_word, 4);
            for (uint32_t t = m.first; t < m.first + m.count; ++t) {
                const float* f = scene.modifier_triangles.data() + size_t{t} * 9;
                const float left = std::min({f[0], f[3], f[6]}), top = std::min({f[1], f[4], f[7]});
                const float right = std::max({f[0], f[3], f[6]}), bottom = std::max({f[1], f[4], f[7]});
                // Leave a native pixel around each face for floating-point
                // edge rounding; exact coverage/depth/clip tests stay in GLSL.
                if (volume_bounds)
                    volume_data.insert(volume_data.end(), {left - 1.0f, top - 1.0f, right + 1.0f, bottom + 1.0f});
                else
                    volume_data.insert(volume_data.end(), {-1e30f, -1e30f, 1e30f, 1e30f});
                for (int k = 0; k < 3; ++k) {
                    const float x = f[3 * k], y = f[3 * k + 1];
                    volume_data.insert(volume_data.end(), {x, y, clean_z(f[3 * k + 2]), k == 0 ? clip_bits : 0.0f});
                    box[0] = std::min(box[0], x), box[1] = std::min(box[1], y), box[2] = std::max(box[2], x), box[3] = std::max(box[3], y);
                }
            }
            if (m.isp & 0x60000000u) end_volume(((m.isp >> 29) & 3u) == 2u);
        }
        end_volume(false);
        if (volumes == 0) {
            volume_data.resize(kTrianglesAt);
            return false;
        }
        // Build each volume independently: parity is XOR within a volume,
        // while different volumes are combined with OR in the shader.
        for (uint32_t v = 0; v < volumes; ++v) {
            uint32_t range[4]{};
            std::memcpy(range, volume_data.data() + kVolumesAt + v * 8 + 4, sizeof range);
            auto& triangles = volume_triangles;
            triangles.resize(range[1]);
            std::memcpy(triangles.data(), volume_data.data() + kTrianglesAt + size_t{range[0]} * 16,
                        triangles.size() * sizeof triangles[0]);
            volume_tree::build(triangles, volume_nodes);
            std::memcpy(volume_data.data() + kTrianglesAt + size_t{range[0]} * 16, triangles.data(),
                        triangles.size() * sizeof triangles[0]);
            range[2] = uint32_t((volume_data.size() - kTrianglesAt) / 4);
            range[3] = range[2] + uint32_t(volume_nodes.size()) * 2;
            if (excluded[v]) range[1] |= 0x80000000u;  // (the count itself is the CPU's alone)
            for (auto& node : volume_nodes) {
                node.escape = range[2] + node.escape * 2;
                node.first += range[0];
                const size_t at = volume_data.size();
                volume_data.resize(at + 8);
                std::memcpy(volume_data.data() + at, &node, sizeof node);
            }
            std::memcpy(volume_data.data() + kVolumesAt + v * 8 + 4, range, sizeof range);
        }
        const uint32_t head[2] = {volumes, 0};
        std::memcpy(volume_data.data(), head, sizeof head);
        volume_data[2] = float(src.shadow_scale & 0xFFu) / 256.0f;
        return true;
    }

    // The opaque modifier volumes into the stencil, one volume at a time
    // (a volume ends with the polygon whose ISP word has a volume
    // instruction, bits 30-29), then what being inside one does to the
    // surface the volumes affect: with cheap shadows, its colour times
    // SHADOW_SCALE's low byte, in 256ths; in the two-volume mode, its
    // polygon's second volume drawn instead of the first.
    void add_volumes(const Source& src, const ta::Scene& scene) {
        Draw faces;
        faces.pipeline = kVolumeKey;
        faces.set = set_for(white, 0);
        faces.depth = 4;  // greater: a face nearer than the surface (z = 1/w)
        faces.stencil = Stencil::volume;
        float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;  // the volume's bounds on screen
        bool any = false, drawn_apart = false;  // drawn_apart: some of this volume's faces are already in draws
        auto rectangle = [&](Draw d, float l, float t, float r, float b, float shade) {
            d.first = uint32_t(indices.size()), d.count = 6;
            const float corners[6][2] = {{l, t}, {r, t}, {l, b}, {r, t}, {r, b}, {l, b}};
            for (const auto& c : corners) {
                HostVertex v{};
                v.x = c[0], v.y = c[1], v.z = 1.0f;
                v.base[0] = v.base[1] = v.base[2] = shade, v.base[3] = 1.0f;
                emit(v);
            }
            draws.push_back(d);
        };
        auto end_volume = [&](bool exclusion) {
            if (faces.count == 0 && !drawn_apart) return;
            if (faces.count != 0) draws.push_back(faces);
            Draw resolve = faces;
            resolve.flags = 0, resolve.clip = 0, resolve.round_view = false;  // bit 0 is set only where the faces counted
            resolve.depth = 7;  // always
            if (exclusion) {  // outside the volume, over what the shading pass covers
                resolve.stencil = Stencil::exclude;
                rectangle(resolve, 0.0f, 0.0f, float(src.width), float(src.height), 1.0f);
                resolve.stencil = Stencil::clear_parity;
            } else {
                resolve.stencil = Stencil::resolve;
            }
            rectangle(resolve, std::floor(x0), std::floor(y0), std::ceil(x1), std::ceil(y1), 1.0f);
            faces.count = 0, any = true, drawn_apart = false;
            x0 = y0 = 1e30f, x1 = y1 = -1e30f;
        };
        for (const ta::Modifier& m : scene.modifiers(ta::kOpaqueModifier)) {
            // The user tile clip: the faces count only inside (or outside) it,
            // so the volume's effect is kept to that side.
            Draw clipped = faces;
            clipped.flags = 0, clipped.clip = 0, clipped.round_view = src.widen != 1.0f && hud::round_view(src.hud_viewports, m.pcw, m.clip);
            if (const uint32_t clip = (m.pcw >> 16) & 3u; clip >= 2) {  // (1 is reserved, and clips nothing)
                clipped.flags = clip << kClipShift;
                clipped.clip = uint32_t{m.clip[0]} | uint32_t{m.clip[1]} << 8 | uint32_t{m.clip[2]} << 16 | uint32_t{m.clip[3]} << 24;
            }
            if (faces.count != 0 && !faces.same_state(clipped)) {  // a volume's parts under other clips: drawn apart
                draws.push_back(faces);
                faces.count = 0, drawn_apart = true;
            }
            faces.flags = clipped.flags, faces.clip = clipped.clip, faces.round_view = clipped.round_view;
            for (uint32_t t = m.first; t < m.first + m.count; ++t) {
                if (faces.count == 0) faces.first = uint32_t(indices.size());
                const float* f = scene.modifier_triangles.data() + size_t{t} * 9;
                for (int k = 0; k < 3; ++k) {
                    HostVertex h{};
                    h.x = f[3 * k], h.y = f[3 * k + 1], h.z = clean_z(f[3 * k + 2]);
                    x0 = std::min(x0, h.x), y0 = std::min(y0, h.y), x1 = std::max(x1, h.x), y1 = std::max(y1, h.y);
                    emit(h);
                }
                faces.count += 3;
            }
            if (m.isp & 0x60000000u) end_volume(((m.isp >> 29) & 3u) == 2u);
        }
        end_volume(false);  // a list that ends without the instruction
        if (!any) return;
        if (!cheap) {
            for (const ta::List list : {ta::kOpaque, ta::kPunchThrough})
                for (const ta::Strip& s : scene.strips(list))
                    if (modified(s)) add_strip(src, s, scene.vertices.data() + s.first, false, 1);
            return;
        }
        Draw shade;
        shade.pipeline = pipeline_key(true, 0, 2, false);  // zero, the colour drawn: the destination times it
        shade.set = set_for(white, 0);
        shade.depth = 7;
        shade.stencil = Stencil::shade;
        rectangle(shade, 0, 0, float(src.width), float(src.height), float(src.shadow_scale & 0xFFu) / 256.0f);
    }

    // The translucent list in auto-sort mode (ISP_FEED_CFG's bit 0 clear):
    // the hardware sorts it by depth for each pixel, so a polygon farther
    // away is blended first. Here its triangles are drawn from the farthest
    // to the nearest, by their mean z (1/w: smaller is farther), the order
    // sent kept between equals.
    // Its working lists, kept from frame to frame (their capacity).
    struct SortSpan {
        uint32_t depth, draw, first, count;
    };
    std::vector<SortSpan> sort_spans, radix_scratch;
    std::vector<Draw> sort_draws;

    void radix_sort_spans() {
        // Count all digits in one traversal. Skip scatter for any digit
        // common to all spans.
        uint32_t counts[4][256]{};
        for (const SortSpan& span : sort_spans) {
            ++counts[0][span.depth & 255u];
            ++counts[1][span.depth >> 8 & 255u];
            ++counts[2][span.depth >> 16 & 255u];
            ++counts[3][span.depth >> 24];
        }
        radix_scratch.resize(sort_spans.size());
        for (uint32_t digit = 0; digit < 4; ++digit) {
            const uint32_t shift = digit * 8;
            auto& positions = counts[digit];
            if (positions[sort_spans.front().depth >> shift & 255u] == sort_spans.size()) continue;
            uint32_t next = 0;
            for (uint32_t& position : positions) {
                const uint32_t count = position;
                position = next;
                next += count;
            }
            for (const SortSpan& span : sort_spans) radix_scratch[positions[span.depth >> shift & 255u]++] = span;
            sort_spans.swap(radix_scratch);
        }
    }

    void sort_translucent(size_t first_draw, size_t first_index) {
        sort_spans.clear();
        uint32_t previous = 0;
        bool ordered = true;
        for (size_t d = first_draw; d < draws.size(); ++d) {
            const uint32_t first = draws[d].first;
            for (uint32_t k = first; k < first + draws[d].count; k += 3) {
                // The positive depths' sum sorts the same as its IEEE-754
                // bits, including overflow to infinity. If GPU sorting
                // fell back late, calculate here from the emitted vertices.
                const uint32_t depth_key = translucent_depths.empty()
                    ? std::bit_cast<uint32_t>(vertices[indices[k]].z + vertices[indices[k + 1]].z + vertices[indices[k + 2]].z)
                    : translucent_depths[(k - first_index) / 3];
                if (k != first && depth_key == previous) {
                    sort_spans.back().count += 3;
                    continue;
                }
                ordered &= previous <= depth_key;
                previous = depth_key;
                sort_spans.push_back({depth_key, uint32_t(d), k, 3});
            }
        }
        if (ordered) return;

        // Preserve submission order between equal depths. The original
        // index breaks ties on small lists; the radix sort is stable.
        if (sort_spans.size() < 512) {
            std::sort(sort_spans.begin(), sort_spans.end(), [](const SortSpan& a, const SortSpan& b) {
                return a.depth < b.depth || (a.depth == b.depth && a.first < b.first);
            });
        } else {
            radix_sort_spans();
        }

        // The original opaque prefix is still drawn from the same buffer.
        // Append the sorted translucent ranges once and point draws there.
        const size_t sorted_at = indices.size();
        uint32_t* sorted = indices.append(sorted_at - first_index);
        const uint32_t* original = indices.data();  // append may have grown it
        sort_draws.clear();
        size_t offset = 0;
        for (const SortSpan& span : sort_spans) {
            const Draw& source = draws[span.draw];
            if (span.count == 3) std::copy_n(original + span.first, 3, sorted + offset);
            else std::copy_n(original + span.first, span.count, sorted + offset);
            if (!sort_draws.empty() && sort_draws.back().same_state(source)) {
                sort_draws.back().count += span.count;
            } else {
                Draw d = source;
                d.first = uint32_t(sorted_at + offset), d.count = span.count;
                sort_draws.push_back(d);
            }
            offset += span.count;
        }
        draws.resize(first_draw);
        draws.insert(draws.end(), sort_draws.begin(), sort_draws.end());
    }

    void set_stencil(Stencil s) {
        const VkStencilFaceFlags both = VK_STENCIL_FACE_FRONT_AND_BACK;
        vkCmdSetStencilTestEnable(cmd, s != Stencil::off);
        if (s == Stencil::off) return;
        switch (s) {
        case Stencil::mark_none:
        case Stencil::mark_shadow:  // what the visible surface is: bit 1 set or clear, bits 0 and 2 cleared
            vkCmdSetStencilOp(cmd, both, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS);
            vkCmdSetStencilWriteMask(cmd, both, 7), vkCmdSetStencilCompareMask(cmd, both, 0);
            vkCmdSetStencilReference(cmd, both, s == Stencil::mark_shadow ? 2u : 0u);
            break;
        case Stencil::volume:  // each face in front flips bit 0
            vkCmdSetStencilOp(cmd, both, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_INVERT, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS);
            vkCmdSetStencilWriteMask(cmd, both, 1), vkCmdSetStencilCompareMask(cmd, both, 0), vkCmdSetStencilReference(cmd, both, 0);
            break;
        case Stencil::resolve:  // where bit 0 is set: set bit 2, clear bit 0
            vkCmdSetStencilOp(cmd, both, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_NOT_EQUAL);
            vkCmdSetStencilWriteMask(cmd, both, 5), vkCmdSetStencilCompareMask(cmd, both, 1), vkCmdSetStencilReference(cmd, both, 4);
            break;
        case Stencil::exclude:  // where bit 0 is clear: set bit 2
            vkCmdSetStencilOp(cmd, both, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_EQUAL);
            vkCmdSetStencilWriteMask(cmd, both, 4), vkCmdSetStencilCompareMask(cmd, both, 1), vkCmdSetStencilReference(cmd, both, 4);
            break;
        case Stencil::clear_parity:  // where bit 0 is set: clear it
            vkCmdSetStencilOp(cmd, both, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_NOT_EQUAL);
            vkCmdSetStencilWriteMask(cmd, both, 1), vkCmdSetStencilCompareMask(cmd, both, 1), vkCmdSetStencilReference(cmd, both, 0);
            break;
        default:  // shade: where bits 1 and 2 are set
            vkCmdSetStencilOp(cmd, both, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_EQUAL);
            vkCmdSetStencilWriteMask(cmd, both, 0), vkCmdSetStencilCompareMask(cmd, both, 6), vkCmdSetStencilReference(cmd, both, 6);
            break;
        }
    }

    void memory_barrier(VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        mb.srcStageMask = src_stage, mb.srcAccessMask = src_access, mb.dstStageMask = dst_stage, mb.dstAccessMask = dst_access;
        VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        di.memoryBarrierCount = 1;
        di.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(cmd, &di);
    }

    // The clip's samples averaged into the picture, and nothing outside it: Metal's render passes
    // have no area, so through MoltenVK a pass's own resolve writes the whole picture.
    void resolve_clip(const Image& colour, const VkRect2D& clip) {
        qilin::host::transition(cmd, multisampled.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        qilin::host::transition(cmd, colour.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageResolve region{};
        region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.srcOffset = region.dstOffset = {clip.offset.x, clip.offset.y, 0};
        region.extent = {clip.extent.width, clip.extent.height, 1};
        vkCmdResolveImage(cmd, multisampled.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          colour.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        qilin::host::transition(cmd, colour.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        qilin::host::transition(cmd, multisampled.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    }

    // The per-pixel lists sorted and blended into the picture (sort.comp),
    // over the render's clip (the target's pixels, x1 and y1 excluded); the
    // picture is left in GENERAL layout, and the node count copied out for
    // the next frame's size_lists.
    void resolve_lists(const Image& colour, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
        qilin::host::transition(cmd, colour.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        if (samples > 1)
            qilin::host::transition(cmd, multisampled.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        memory_barrier(VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                       VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
        // (Written while recording: draw waited for the last frame, the only other user of the set.)
        if (sort_set_written != remade || sort_set_view != colour.view) {
            const VkDescriptorImageInfo ii{VK_NULL_HANDLE, colour.view, VK_IMAGE_LAYOUT_GENERAL};
            const VkDescriptorImageInfo ms{sort_sampler, multisampled.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            const VkDescriptorBufferInfo bi[2] = {{heads.buffer, 0, VK_WHOLE_SIZE}, {nodes.buffer, 0, VK_WHOLE_SIZE}};
            VkWriteDescriptorSet w[3]{{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
            w[0].dstSet = sort_set, w[0].dstBinding = 0, w[0].descriptorCount = 1, w[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            w[0].pImageInfo = &ii;
            w[1].dstSet = sort_set, w[1].dstBinding = 1, w[1].descriptorCount = 2, w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w[1].pBufferInfo = bi;
            w[2].dstSet = sort_set, w[2].dstBinding = 3, w[2].descriptorCount = 1, w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[2].pImageInfo = &ms;
            vkUpdateDescriptorSets(gpu.device, samples > 1 ? 3u : 2u, w, 0, nullptr);
            sort_set_written = remade, sort_set_view = colour.view;
        }
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, samples > 1 ? sort_msaa_pipeline : sort_pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, sort_layout, 0, 1, &sort_set, 0, nullptr);
        const int32_t rect[4] = {int32_t(x0), int32_t(y0), int32_t(x1), int32_t(y1)};
        vkCmdPushConstants(cmd, sort_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof rect, rect);
        vkCmdDispatch(cmd, (x1 - x0 + 7) / 8, (y1 - y0 + 7) / 8, 1);
        const VkBufferCopy count{0, 0, 4};
        vkCmdCopyBuffer(cmd, nodes.buffer, node_count.buffer, 1, &count);
        memory_barrier(VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    }

    void grow(Buffer& b, VkDeviceSize need, VkBufferUsageFlags usage) {
        if (b.size >= need) return;
        ++remade;
        b.destroy(gpu);
        b = Buffer::host_visible(gpu, std::max<VkDeviceSize>(need * 3 / 2, 1u << 20), usage);
    }

    // The scene is built (its vertices, draws and textures decoded) on the
    // CPU while the previous render's work may still run on the GPU: until
    // the wait below, nothing that work uses is written or freed (new images,
    // samplers and descriptor sets only; target() waits itself before it
    // replaces an attachment).
    Picture draw(const Source& given) {
        const TimingClock::time_point started = timing ? TimingClock::now() : TimingClock::time_point{};
        Source src = given;
        // (Not a scene whose HUD the game places, or one it calls a menu: those are its own to shape.)
        if (src.widen > 1.0f && !src.ui_scene && src.hud_viewports.count == 0 && (flat_picture(*src.scene) || side_panel(src)))
            src.widen = 1.0f;
        ++frame;
        collect_pack_images();
        stats.draws = stats.triangles = stats.culled = stats.uploads = stats.dropped = 0;
        const float wide_width = float(src.width) * src.widen;  // the picture's width in the game's pixels
        Target& t = target(src.frame_buffer, wide_width, src.height);
        if (t.widen != src.widen) t.revision = 0;  // drawn whole again, not only its clip
        t.widen = src.widen;
        current = &t;
        const Image& colour = t.colour;
        const uint32_t render_height = std::min(aspect::extent(double(src.height) * scale, colour.height), colour.height);
        const float pixel_x = float(colour.width) / wide_width, pixel_y = float(render_height) / float(src.height);
        vertices.begin(frame_slot);
        indices.begin(frame_slot);
        z_max = 0.0f;
        collect_depths = false;
        translucent_depths.clear();
        draws.clear(), uploads.clear();
        // The previous render used the other slot. This slot's last
        // submission was waited for before that render went to the queue.
        staging[frame_slot].begin(gpu, frame);
        if (frame == 1) {
            const uint32_t opaque_white = 0xFFFFFFFFu;
            queue_upload(white.image, &opaque_white, true);
        }
        const ta::Scene& scene = *src.scene;
        // The modifier volumes (SHADOW_SCALE's bit 8 says how): with cheap
        // shadows they darken the polygons that take shadows inside them; in
        // the two-volume mode, those polygons are drawn with their second
        // volume inside them. The opaque list's go through the stencil, the
        // translucent list's through the fragment shader's test.
        cheap = (src.shadow_scale & 0x100u) != 0;
        opaque_volumes = !scene.modifiers(ta::kOpaqueModifier).empty();
        translucent_volumes = !scene.modifiers(ta::kTranslucentModifier).empty() && collect_translucent_volumes(src, scene);
        if (src.background.count) add_strip(src, src.background, src.background_vertices, true);
        const auto hud_positions = hud::place(scene, src.hud_viewports, src.width, src.height, src.widen);
        size_t translucent_draws = 0, translucent_indices = 0;
        const bool can_gpu_sort = sorting && per_pixel_sort && (sort_sample_counts & samples);
        for (const ta::List list : {ta::kOpaque, ta::kPunchThrough, ta::kTranslucent}) {
            if (list == ta::kTranslucent) {
                if (opaque_volumes) add_volumes(src, scene);
                translucent_draws = draws.size(), translucent_indices = indices.size();
                collect_depths = !src.presort && !can_gpu_sort;
            }
            const std::vector<ta::Strip>& strips = scene.strips(list);
            for (size_t i = 0; i < strips.size(); ++i) {
                const ta::Strip& s = strips[i];
                const auto position = hud_positions.empty() ? hud::Placement{} : hud_positions[hud::strip_number(scene, list, i)];
                add_strip(src, s, scene.vertices.data() + s.first, false, 0, position);
                if (list == ta::kTranslucent && !cheap && modified(s)) add_strip(src, s, scene.vertices.data() + s.first, false, 1, position);
            }
        }
        const bool auto_sort = !src.presort && draws.size() > translucent_draws;
        // Sorted, the translucent list is blended from the farthest to the
        // nearest at each pixel, so no translucent polygon's depth write hides
        // another: drawn in the order sent with their own writes, a near one
        // sent first (MSR's tail-light glare, an additive quad in front of the
        // car) kept every farther one sent later out of its rectangle (issue 6).
        if (auto_sort)
            for (size_t i = translucent_draws; i < draws.size(); ++i) draws[i].depth_write = false;
        const bool gpu_sort = auto_sort && can_gpu_sort && draws.size() - translucent_draws <= kSortOrderMask + 1u;
        // If the device or settings already require triangle sorting, do
        // that CPU work while the previous render is still on the GPU.
        if (auto_sort && !gpu_sort) sort_translucent(translucent_draws, translucent_indices);

        // From here on, the buffers, the per-pixel lists and the texture
        // cache's sets are written or freed: the previous render must be done.
        const TimingClock::time_point waiting = TimingClock::now();
        wait();
        const TimingClock::time_point waited = TimingClock::now();
        stats.wait_ms += ms_between(waiting, waited);
        if (pack_dump_enabled) take_dumps();
        submitted_target.destroy(gpu);
        free_retired();
        if (frame % kEvictEvery == 0) {
            evict_textures();  // keeps what this scene uses (used == frame)
            trim_set_pools();
        }
        // The translucent list in auto-sort mode: sorted for each pixel where
        // the device can (each draw onto the per-pixel lists, with its blend
        // factors and its place in the order sent), else triangle by triangle.
        // The clip, in the target's pixels, widened with the scene (its edges
        // at the pixels that hold them); also the origin and extent of the
        // per-pixel lists' heads and of the resolve.
        const float across = src.widen * pixel_x;
        const uint32_t x0 = std::min(static_cast<uint32_t>(std::floor(float(std::min(src.clip_x0, src.width - 1)) * across)), colour.width - 1),
                       y0 = std::min(static_cast<uint32_t>(std::floor(float(std::min(src.clip_y0, src.height - 1)) * pixel_y)), render_height - 1);
        const uint32_t x1 = std::min(static_cast<uint32_t>(std::ceil(float(std::min(src.clip_x1, src.width - 1) + 1) * across)), colour.width),
                       y1 = std::min(static_cast<uint32_t>(std::ceil(float(std::min(src.clip_y1, src.height - 1) + 1) * pixel_y)), render_height);
        const VkRect2D clip{{int32_t(x0), int32_t(y0)}, {x1 > x0 ? x1 - x0 : 1, y1 > y0 ? y1 - y0 : 1}};
        const uint32_t clip_pixels = clip.extent.width * clip.extent.height;
        const bool sorted = gpu_sort && size_lists(clip_pixels);
        if (gpu_sort && !sorted) sort_translucent(translucent_draws, translucent_indices);
        stats.sorted_pixels = sorted ? clip_pixels : 0;
        if (sorted) {
            for (size_t i = translucent_draws; i < draws.size(); ++i) {
                Draw& d = draws[i];
                const uint32_t sf = d.pipeline & 1u ? (d.pipeline >> 1) & 7u : 1u, df = d.pipeline & 1u ? (d.pipeline >> 4) & 7u : 0u;
                d.pipeline = kSortedKey;
                d.sort_word = sf << 29 | df << 26 | static_cast<uint32_t>(i - translucent_draws);
            }
        }
        stats.draws = uint32_t(draws.size());
        stats.cached = uint32_t(textures.size());

        Push push{};
        push.screen[0] = 2.0f / wide_width, push.screen[1] = 2.0f / float(src.height);
        push.screen[2] = z_max > 0.0f ? 1.0f / z_max : 1.0f;
        push.alpha_ref = float(src.punch_alpha_ref & 0xFFu) / 255.0f;

        // The frame's buffer: the volumes (if any) and the table fog's registers, every frame.
        if (!translucent_volumes) volume_data.assign(kTrianglesAt, 0.0f);
        // Diagnostic only: isolate the fragment shader's volume-triangle
        // tests without changing the opaque stencil shadows or sort mode.
        static const bool skip_volume_tests = std::getenv("QILIN_SKIP_VOLUME_TESTS") != nullptr;
        if (skip_volume_tests) volume_data[0] = 0.0f;
        volume_data[3] = push.screen[2];  // the depth scale, for the volumes' z
        volume_data[4] = pixel_y;
        volume_data[6] = pixel_x;
        volume_data[5] = src.widen;  // the volumes are the world's: widened with it
        volume_data[kFogColourAt] = float(src.fog_colour >> 16 & 0xFFu) / 255.0f;
        volume_data[kFogColourAt + 1] = float(src.fog_colour >> 8 & 0xFFu) / 255.0f;
        volume_data[kFogColourAt + 2] = float(src.fog_colour & 0xFFu) / 255.0f;
        const auto colour_at = [&](size_t at, uint32_t argb, bool with_alpha) {
            for (int k = 0; k < 3; ++k) volume_data[at + size_t(k)] = float(argb >> (16 - 8 * k) & 0xFFu) / 255.0f;
            volume_data[at + 3] = with_alpha ? float(argb >> 24) / 255.0f : 1.0f;
        };
        colour_at(kFogVertexColourAt, src.fog_vertex_colour, false);
        colour_at(kClampMaxAt, src.clamp_max, true);
        colour_at(kClampMinAt, src.clamp_min, true);
        volume_data[kFogDensityAt] = fog_density(src.fog_density);
        std::memcpy(volume_data.data() + kFogTableAt, src.fog_table, sizeof src.fog_table);
        grow(volume_buffer, volume_data.size() * sizeof(float), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        std::memcpy(volume_buffer.mapped, volume_data.data(), volume_data.size() * sizeof(float));
        if (volume_set_written != remade) {
            const VkDescriptorBufferInfo bi[3] = {{volume_buffer.buffer, 0, VK_WHOLE_SIZE}, {heads.buffer, 0, VK_WHOLE_SIZE}, {nodes.buffer, 0, VK_WHOLE_SIZE}};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet = volume_set;
            w.descriptorCount = 3;
            w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.pBufferInfo = bi;
            vkUpdateDescriptorSets(gpu.device, 1, &w, 0, nullptr);
            volume_set_written = remade;
        }

        check(vkResetFences(gpu.device, 1, &fence), "vkResetFences");
        check(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
        if (timestamps) {
            vkCmdResetQueryPool(cmd, timestamps, 0, 2);
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, timestamps, 0);
        }
        record_uploads();
        VkImageLayout colour_layout = t.revision ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        if (t.revision && retired_target.image) {
            // Backfill the taller image before the clipped draw. New rows outside
            // the clip start black and old rows outside it retain their pixels.
            colour_layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            qilin::host::transition(cmd, colour.image, VK_IMAGE_LAYOUT_UNDEFINED, colour_layout);
            const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
            const VkImageSubresourceRange colour_range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(cmd, colour.image, colour_layout, &black, 1, &colour_range);
            memory_barrier(VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                           VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            VkImageCopy copy{};
            copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.extent = {retired_target.width, retired_target.height, 1};
            vkCmdCopyImage(cmd, retired_target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           colour.image, colour_layout, 1, &copy);
        }
        qilin::host::transition(cmd, colour.image, colour_layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        const bool msaa = samples > 1;
        if (msaa) qilin::host::transition(cmd, multisampled.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        qilin::host::transition(cmd, depth.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
        if (sorted) {  // empty lists: every head none, no nodes
            vkCmdFillBuffer(cmd, heads.buffer, 0, VkDeviceSize{clip_pixels} * 4, kNoNode);
            const uint32_t header[8] = {0, node_capacity, clip.extent.width, samples, x0, y0, clip_pixels, 0};
            vkCmdUpdateBuffer(cmd, nodes.buffer, 0, sizeof header, header);
            memory_barrier(VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                           VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        }
        VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        // The render's area starts black (then the background plane): never
        // loaded, since every pixel in it is drawn again.
        ca.imageView = msaa ? multisampled.view : colour.view;
        ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        const bool part = t.revision && (clip.offset.x != 0 || clip.offset.y != 0 ||
                                         clip.extent.width != colour.width || clip.extent.height != colour.height);
        const bool resolve_after = msaa && gpu.portability && part;  // (resolve_clip)
        ca.storeOp = msaa && !sorted && !resolve_after ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
        ca.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        if (msaa && !resolve_after) {  // each pixel's samples averaged into the picture at the end
            ca.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            ca.resolveImageView = colour.view;
            ca.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }
        VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        da.imageView = depth.view;
        da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        da.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        da.clearValue.depthStencil = {0.0f, 0};  // the farthest: z = 1/w
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        // The render area is the clip: only it is cleared, drawn, stored (and
        // resolved), and the picture outside it is kept as it was: another
        // render's part of the frame (Toy Racer's races are two), including
        // what the per-pixel sort blended into it after its own resolve. A
        // picture's first render makes the whole of it, black outside the clip.
        ri.renderArea = t.revision ? clip : VkRect2D{{0, 0}, {colour.width, colour.height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &ca;
        ri.pDepthAttachment = &da;
        ri.pStencilAttachment = &da;
        vkCmdBeginRendering(cmd, &ri);
        // The game's pixels map onto the image one to `scale` (the image may be larger than this render's frame).
        const VkViewport viewport{0.0f, 0.0f, float(colour.width), float(render_height), 0.0f, 1.0f};
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &clip);
        if (!draws.empty()) {
            const VkDeviceSize zero = 0;
            const VkBuffer buffer = vertices.buffer();
            vkCmdBindVertexBuffers(cmd, 0, 1, &buffer, &zero);
            vkCmdBindIndexBuffer(cmd, indices.buffer(), 0, VK_INDEX_TYPE_UINT32);
        }
        uint32_t bound = ~0u;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &volume_set, 0, nullptr);
        // What the last draw set, so a draw sets only what differs: every
        // pipeline here has the same dynamic states (pipeline()), so a value
        // stays set across pipeline binds; the push constants and set 0 stay
        // bound across them too (one layout).
        bool first = true;
        bool last_depth_write = false;
        uint32_t last_depth = 0;
        Stencil last_stencil = Stencil::off;
        VkDescriptorSet last_set = VK_NULL_HANDLE;
        decltype(push) pushed{};
        int last_hud_player = -1;
        for (const Draw& d : draws) {
            if (d.hud.player != last_hud_player) {
                VkRect2D scissor = clip;
                if (d.hud.player >= 0) {
                    const auto& player = src.hud_viewports.player[unsigned(d.hud.player)];
                    const uint32_t left = std::max(x0, uint32_t(std::max(0.0f, std::floor(player.x * across))));
                    const uint32_t top = std::max(y0, uint32_t(std::max(0.0f, std::floor(player.y * pixel_y))));
                    const uint32_t right = std::min(x1, uint32_t(std::ceil((player.x + player.width) * across)));
                    const uint32_t bottom = std::min(y1, uint32_t(std::ceil((player.y + player.height) * pixel_y)));
                    scissor = {{int32_t(left), int32_t(top)}, {right > left ? right - left : 0, bottom > top ? bottom - top : 0}};
                }
                vkCmdSetScissor(cmd, 0, 1, &scissor);
                last_hud_player = d.hud.player;
            }
            if (d.pipeline != bound) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline(d.pipeline)), bound = d.pipeline;
            if (first || d.depth_write != last_depth_write) vkCmdSetDepthWriteEnable(cmd, d.depth_write), last_depth_write = d.depth_write;
            if (first || d.depth != last_depth)  // the hardware's modes are Vulkan's, in order
                vkCmdSetDepthCompareOp(cmd, static_cast<VkCompareOp>(d.depth)), last_depth = d.depth;
            if (first || d.stencil != last_stencil) set_stencil(d.stencil), last_stencil = d.stencil;
            if (first || d.set != last_set)
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &d.set, 0, nullptr), last_set = d.set;
            push.flags = d.flags;
            push.sort_word = d.sort_word;
            // The scene widened about its middle; an overlay moved to the middle, its shape kept.
            push.screen[3] = d.overlay ? 1.0f : src.widen;
            push.shift = d.overlay && !d.hud.frame ? (src.widen - aspect::ui_scale(src.widen)) * float(src.width) * 0.5f : 0.0f;
            push.shift += d.hud.x;
            // The user tile clip, in scene pixels (tiles of 32), its maximum tile included.
            push.clip[0] = float(d.clip & 0xFFu) * 32.0f, push.clip[1] = float(d.clip >> 8 & 0xFFu) * 32.0f;
            push.clip[2] = float((d.clip >> 16 & 0xFFu) + 1) * 32.0f, push.clip[3] = float((d.clip >> 24) + 1) * 32.0f;
            const float ui = d.overlay && !d.hud.frame ? aspect::ui_scale(src.widen) : 1.0f;
            push.clip[0] *= d.hud.frame && !d.hud.frame_vertical ? src.widen : ui; push.clip[2] *= d.hud.frame && !d.hud.frame_vertical ? src.widen : ui;
            const float shift_y = d.overlay ? (1.0f - ui) * float(src.height) * 0.5f : 0.0f;
            push.clip[1] = push.clip[1] * ui + shift_y + d.hud.y;
            push.clip[3] = push.clip[3] * ui + shift_y + d.hud.y;
            if (d.hud.frame_sliced) {
                const auto& r = src.hud_viewports.safe[0];
                const float tile = src.hud_viewports.frame_tile, fit = aspect::ui_scale(src.widen);
                // Recover native tile coordinates before applying the same piecewise map.
                push.clip[0] = hud::frame_coordinate(float(d.clip & 0xFFu) * 32, r.x, r.x + r.width, tile, src.widen, fit);
                push.clip[2] = hud::frame_coordinate(float((d.clip >> 16 & 0xFFu) + 1) * 32, r.x, r.x + r.width, tile, src.widen, fit);
                push.clip[1] = hud::frame_coordinate(float(d.clip >> 8 & 0xFFu) * 32, r.y, r.y + r.height, tile, 1, fit);
                push.clip[3] = hud::frame_coordinate(float((d.clip >> 24) + 1) * 32, r.y, r.y + r.height, tile, 1, fit);
            }
            if (d.round_view) {  // (the hole spread with the world left black bars beside 18 Wheeler's mirror)
                const hud::Rect hole = hud::place_in_world({push.clip[0], push.clip[1], push.clip[2] - push.clip[0], push.clip[3] - push.clip[1]},
                                                           src.width, src.height, src.widen);
                push.clip[0] = hole.x, push.clip[1] = hole.y, push.clip[2] = hole.x + hole.width, push.clip[3] = hole.y + hole.height;
            }
            if (first || std::memcmp(&pushed, &push, sizeof push) != 0) {
                vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
                pushed = push;
            }
            first = false;
            vkCmdDrawIndexed(cmd, d.count, 1, d.first, 0, 0);
        }
        vkCmdEndRendering(cmd);
        if (resolve_after) resolve_clip(colour, clip);
        if (sorted) {
            resolve_lists(colour, x0, y0, x1, y1);
            qilin::host::transition(cmd, colour.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        } else {
            qilin::host::transition(cmd, colour.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        }
        if (timestamps) vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, timestamps, 1);
        check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        cbi.commandBuffer = cmd;
        VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        si.commandBufferInfoCount = 1;
        si.pCommandBufferInfos = &cbi;
        qilin::host::queue_submit(gpu, si, fence, [this] { evict_textures(1); });  // (the textures this work doesn't name)
        timestamps_pending = timestamps != VK_NULL_HANDLE;
        if (timing) note_timing(started, waiting, waited, TimingClock::now());
        frame_slot ^= 1u;
        submitted_target = std::exchange(retired_target, Image{});
        t.revision = frame;
        return {colour.image, colour.view, colour.width, colour.height, src.widen, t.revision, t.scale};
    }

    // Multisampling: `count` samples a pixel (1 none; 2, 4, 8), at most what
    // the device has. The depth buffer and the multisampled image are made
    // again for it; the pictures already drawn and the other count's pipelines
    // stay ("ease off" goes back and forth in the middle of a race).
    void set_msaa(unsigned count) {
        if (count != asked_samples) asked_samples = count, samples_most = UINT32_MAX;
        const uint32_t n = gpu.samples_up_to(std::min(count, samples_most));  // a count the device takes (not every one below its most)
        if (n == samples) return;
        wait();  // only this renderer's work uses them
        depth.destroy(gpu), multisampled.destroy(gpu);
        samples = n;
    }

    void set_anisotropy(unsigned level) {
        const float a = std::clamp(float(level), 1.0f, std::max(gpu.max_anisotropy, 1.0f));
        if (a == anisotropy) return;
        // The samplers, and the texture descriptor sets that name them, are made again as they're used.
        wait();
        for (auto& [k, s] : samplers) vkDestroySampler(gpu.device, s, nullptr);
        samplers.clear();
        for (auto& [k, t] : textures) t.sets.clear();
        // (The retired textures' too: their sets go with the pools' reset, and
        // free_retired would otherwise free them a second time.)
        for (Texture& t : retired) t.sets.clear();
        white.sets.clear();
        for (auto& descriptor_pool : set_pools) descriptor_pool.live = 0;
        trim_set_pools();
        if (!set_pools.empty()) check(vkResetDescriptorPool(gpu.device, set_pools.front().handle, 0), "vkResetDescriptorPool");
        anisotropy = a;
    }

    Picture picture(uint32_t key) const {
        const auto it = targets.find(key);
        if (it == targets.end() || !it->second.revision) return {};
        const Image& c = it->second.colour;
        return {c.image, c.view, c.width, c.height, it->second.widen, it->second.revision, it->second.scale};
    }

    std::vector<uint8_t> read_back() {
        if (!current) return {};
        const Image& colour = current->colour;
        return read_back({colour.image, colour.view, colour.width, colour.height, current->widen});
    }

    std::vector<uint8_t> read_back(uint32_t frame_buffer) { return read_back(picture(frame_buffer)); }

    std::vector<uint8_t> read_back(const Picture& picture) {
        const uint32_t limit = gpu.properties.limits.maxImageDimension2D;
        if (!picture.image || !picture.width || !picture.height || picture.width > limit || picture.height > limit)
            return {};
        if (uint64_t{picture.width} * picture.height > std::vector<uint8_t>{}.max_size() / 4) return {};
        wait();
        const VkDeviceSize bytes = VkDeviceSize{picture.width} * picture.height * 4;
        if (readback_buffer.size < bytes) {
            readback_buffer.destroy(gpu);
            readback_buffer = Buffer::try_readback(gpu, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
            if (!readback_buffer.mapped) return {};  // (no memory for a copy just now: the picture is left out, the game goes on)
        }
        check(vkResetFences(gpu.device, 1, &fence), "vkResetFences");
        check(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {picture.width, picture.height, 1};
        vkCmdCopyImageToBuffer(cmd, picture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_buffer.buffer, 1, &region);
        memory_barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
        check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        cbi.commandBuffer = cmd;
        VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        si.commandBufferInfoCount = 1;
        si.pCommandBufferInfos = &cbi;
        qilin::host::queue_submit(gpu, si, fence);
        wait();
        readback_buffer.invalidate(gpu, 0, bytes);
        const auto* p = static_cast<const uint8_t*>(readback_buffer.mapped);
        return {p, p + bytes};
    }

    void destroy() {
        loader.reset();  // its thread stopped (after what it's reading)
        if (saver.joinable()) {
            {
                const std::lock_guard g(save_mutex);
                save_quit = true;
            }
            save_wake.notify_all();
            saver.join();
        }
        save_pipelines();
        // The display's work too, which may have come after our last. A lost device answers at once, and
        // a fence whose picture it never took would never be signalled.
        vkDeviceWaitIdle(gpu.device);
        for (auto& [k, t] : textures) t.image.destroy(gpu);
        for (Texture& t : retired) t.image.destroy(gpu);
        white.image.destroy(gpu);
        for (auto& [k, p] : pipelines) vkDestroyPipeline(gpu.device, p, nullptr);
        for (auto& [k, s] : samplers) vkDestroySampler(gpu.device, s, nullptr);
        for (const auto& descriptor_pool : set_pools) vkDestroyDescriptorPool(gpu.device, descriptor_pool.handle, nullptr);
        vkDestroyShaderModule(gpu.device, vert, nullptr);
        vkDestroyShaderModule(gpu.device, frag, nullptr);
        vkDestroyShaderModule(gpu.device, frag_punch, nullptr);
        if (frag_sorted) vkDestroyShaderModule(gpu.device, frag_sorted, nullptr);
        if (frag_sorted_msaa) vkDestroyShaderModule(gpu.device, frag_sorted_msaa, nullptr);
        if (sort_module) vkDestroyShaderModule(gpu.device, sort_module, nullptr);
        if (sort_msaa_module) vkDestroyShaderModule(gpu.device, sort_msaa_module, nullptr);
        if (sort_pipeline) vkDestroyPipeline(gpu.device, sort_pipeline, nullptr);
        if (sort_msaa_pipeline) vkDestroyPipeline(gpu.device, sort_msaa_pipeline, nullptr);
        if (sort_layout) vkDestroyPipelineLayout(gpu.device, sort_layout, nullptr);
        if (sort_pool) vkDestroyDescriptorPool(gpu.device, sort_pool, nullptr);
        if (sort_sampler) vkDestroySampler(gpu.device, sort_sampler, nullptr);
        if (sort_set_layout) vkDestroyDescriptorSetLayout(gpu.device, sort_set_layout, nullptr);
        heads.destroy(gpu), nodes.destroy(gpu), node_count.destroy(gpu);
        vkDestroyPipelineLayout(gpu.device, layout, nullptr);
        vkDestroyDescriptorSetLayout(gpu.device, set_layout, nullptr);
        vertices.destroy(), indices.destroy(), volume_buffer.destroy(gpu);
        for (UploadStaging& slot : staging)
            for (auto& chunk : slot.chunks) chunk.buffer.destroy(gpu);
        readback_buffer.destroy(gpu);
        vkDestroyDescriptorPool(gpu.device, volume_pool, nullptr);
        vkDestroyDescriptorSetLayout(gpu.device, volume_layout, nullptr);
        for (auto& [k, t] : targets) t.colour.destroy(gpu);
        retired_target.destroy(gpu);
        submitted_target.destroy(gpu);
        depth.destroy(gpu), multisampled.destroy(gpu);
        vkDestroyFence(gpu.device, fence, nullptr);
        if (timestamps) vkDestroyQueryPool(gpu.device, timestamps, nullptr);
        vkDestroyCommandPool(gpu.device, pool, nullptr);
        vkDestroyPipelineCache(gpu.device, pipeline_cache, nullptr);
    }
};

Renderer::Renderer(Gpu& gpu, uint32_t scale) : impl_(std::make_unique<Impl>(gpu, std::max(scale, 1u))) { impl_->create(); }
Renderer::~Renderer() { impl_->destroy(); }
Picture Renderer::draw(const Source& source) {
    auto picture = impl_->draw(source);
    // Opt-in real-scene check, outside normal play: redraw an identical scene
    // with and without triangle rejection and compare every output byte.
    static const uint64_t verify_from = [] {
        const char* value = std::getenv("QILIN_VERIFY_VOLUME_BOUNDS");
        return value ? std::strtoull(value, nullptr, 10) : 0ull;
    }();
    static unsigned verified = 0;
    static uint64_t next_verify = verify_from;
    if (verify_from && verified < 8 && impl_->frame >= next_verify &&
        !source.scene->modifiers(ta::kTranslucentModifier).empty()) {
        if (impl_->loader) impl_->loader->wait_idle();
        picture = impl_->draw(source);  // replacement images are now ready
        const auto bounded = impl_->read_back(picture);
        impl_->volume_bounds = false;
        picture = impl_->draw(source);
        const auto reference = impl_->read_back(picture);
        impl_->volume_bounds = true;
        if (bounded != reference) qilin::host::die("volume bounds changed output at render %llu", static_cast<unsigned long long>(impl_->frame));
        rt::log("volume bounds: identical output at render %llu (%zu bytes)", static_cast<unsigned long long>(impl_->frame), bounded.size());
        ++verified;
        next_verify = impl_->frame + 60;
    }
    return picture;
}
void Renderer::set_anisotropy(unsigned level) { impl_->set_anisotropy(level); }
uint32_t Renderer::release_unused() { return impl_->release_unused(); }
void Renderer::set_msaa(unsigned samples) { impl_->set_msaa(samples); }
void Renderer::set_scale(uint32_t scale) { impl_->set_scale(std::max(scale, 1u)); }
std::string Renderer::take_refusal() { return std::exchange(impl_->refusal, {}); }
void Renderer::set_texture_packs(const std::filesystem::path& load, const std::filesystem::path& dump) { impl_->set_texture_packs(load, dump); }
void Renderer::reload_texture_packs() { impl_->set_texture_packs(impl_->pack_load, impl_->pack_dump, true); }
void Renderer::wait_texture_packs() {
    if (impl_->loader) impl_->loader->wait_idle();
    (void)qilin::host::file_writer().wait();
    impl_->take_dumps();
}
unsigned Renderer::msaa() const { return impl_->samples; }
size_t Renderer::keep_pipelines(const std::filesystem::path& file) { return impl_->keep_pipelines(file); }
void Renderer::save_pipelines() { impl_->save_pipelines(); }
void Renderer::save_pipelines_soon() { impl_->save_pipelines_soon(); }
VkPipelineCache Renderer::pipeline_cache() const { return impl_->pipeline_cache; }
uint32_t Renderer::sort_room() const { return impl_->node_capacity; }
void Renderer::expect_sort_room(uint32_t room) { impl_->expected_nodes = room; }
void Renderer::set_per_pixel_sort(bool on) { impl_->per_pixel_sort = on; }
std::vector<uint8_t> Renderer::read_back() { return impl_->read_back(); }
std::vector<uint8_t> Renderer::read_back(const Picture& picture) { return impl_->read_back(picture); }
std::vector<uint8_t> Renderer::read_back(uint32_t frame_buffer) { return impl_->read_back(frame_buffer); }
Picture Renderer::picture(uint32_t frame_buffer) const { return impl_->picture(frame_buffer); }
const Renderer::Stats& Renderer::stats() const { return impl_->stats; }

}  // namespace dreamcast::renderer
