// The window and presentation (display.hpp).
//
// Each present draws into the window's image (or, headless, the target)
// with dynamic rendering: black, then the picture through its look in the
// rectangle the scaling gives, then the overlay. One present is in flight at
// a time (the fence is waited for before the next is recorded), so the one
// descriptor set is rewritten for each.
#include "qilin/host/display.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <thread>
#include <utility>

#include "fsr/fsr_constants.hpp"
#include "qilin/host/vulkan.hpp"
#include "shaders.inc"

namespace qilin::host {

namespace {
constexpr VkFormat kFrameFormat = VK_FORMAT_R8G8B8A8_UNORM;
using PresentClock = std::chrono::steady_clock;

double window_refresh(SDL_Window* window) {
    if (!window) return 0.0;
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
    if (!mode) return 0.0;
    return mode->refresh_rate_numerator && mode->refresh_rate_denominator
        ? double(mode->refresh_rate_numerator) / double(mode->refresh_rate_denominator) : double(mode->refresh_rate);
}

std::chrono::nanoseconds wait_budget(double refresh) {
    // One refresh plus some scheduling slack. Limit the wait even when
    // the display is asleep, using a stale mode, or missing a refresh rate.
    if (!(refresh > 0.0) || !std::isfinite(refresh)) refresh = 60.0;
    return std::chrono::nanoseconds(static_cast<int64_t>(std::clamp(1.25e9 / refresh, 8.0e6, 40.0e6)));
}

uint64_t remaining_ns(PresentClock::time_point deadline) {
    const auto now = PresentClock::now();
    return now < deadline ? static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count()) : 0;
}

// SMAA and FSR 1 for the picture (Picture::smaa, Picture::fsr), from Grabbed by the
// Ghoulies--QilinRecomp's present pass (same owner), by way of Metropolis Street Racer's and
// 18 Wheeler's: the SPIR-V compiled once from the upstream sources (tools/smaa_spirv.sh,
// tools/fsr_spirv.sh), SMAA's two lookup tables from its headers (fetched at configure time:
// CMakeLists.txt, THIRD_PARTY.md).
namespace fsr_spirv {
#include "fsr/fsr_spirv.inc"
}  // namespace fsr_spirv
namespace smaa_spirv {
#include "smaa/smaa_spirv.inc"
}  // namespace smaa_spirv
namespace smaa_tables {
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#endif
#include "AreaTex.h"
#include "SearchTex.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
}  // namespace smaa_tables


#if !defined(QILIN_IOS)
VkSurfaceKHR make_sdl_surface(VkInstance instance, void* window) {
    VkSurfaceKHR s = VK_NULL_HANDLE;
    if (!SDL_Vulkan_CreateSurface(static_cast<SDL_Window*>(window), instance, nullptr, &s))
        die("cannot create a Vulkan surface for the window: %s", SDL_GetError());
    return s;
}
#else
// iPadOS and iOS: the window is a Metal one, and its surface is made from its
// layer here, so SDL never looks for a Vulkan library of its own (MoltenVK
// is linked in, and SDL's search would find volk's names first).
SDL_MetalView g_metal_view = nullptr;
VkSurfaceKHR make_metal_surface(VkInstance instance, void* window) {
    g_metal_view = SDL_Metal_CreateView(static_cast<SDL_Window*>(window));
    if (!g_metal_view) die("cannot make a Metal view for the window: %s", SDL_GetError());
    VkMetalSurfaceCreateInfoEXT ci{VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT};
    ci.pLayer = static_cast<const CAMetalLayer*>(SDL_Metal_GetLayer(g_metal_view));
    if (!ci.pLayer) die("the window's Metal view has no layer: %s", SDL_GetError());
    VkSurfaceKHR s = VK_NULL_HANDLE;
    check(vkCreateMetalSurfaceEXT(instance, &ci, nullptr, &s), "vkCreateMetalSurfaceEXT");
    return s;
}
#endif

void need_format(const Gpu& gpu, VkFormat f, VkFormatFeatureFlags want, const char* what) {
    VkFormatProperties p;
    vkGetPhysicalDeviceFormatProperties(gpu.physical, f, &p);
    if ((p.optimalTilingFeatures & want) != want) die("%s: the GPU can't use format %d for that", what, static_cast<int>(f));
}

struct Push {
    float lines[2];
    float scanlines, mask;
};

VkShaderModule module(const Gpu& gpu, const uint32_t* words, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = words;
    VkShaderModule m;
    check(vkCreateShaderModule(gpu.device, &ci, nullptr, &m), "vkCreateShaderModule");
    return m;
}

// What the console says about controllers, so a player can see what SDL found.
void say(const char* format, ...) {
    va_list a;
    va_start(a, format);
    std::fputs(QILIN_APP ": ", stderr);
    std::vfprintf(stderr, format, a);
    std::fputc('\n', stderr);
    va_end(a);
    std::fflush(stderr);
}

// Every joystick SDL sees, and whether it knows its layout (a gamepad).
void list_controllers() {
    int n = 0;
    SDL_JoystickID* ids = SDL_GetJoysticks(&n);
    if (n == 0) say("controllers: none found (keyboard and mouse only). One plugged in later is picked up.");
    for (int i = 0; i < n; ++i) {
        const char* name = SDL_GetJoystickNameForID(ids[i]);
        say("controllers: \"%s\" (vendor %04x, product %04x)%s", name ? name : "?", SDL_GetJoystickVendorForID(ids[i]),
            SDL_GetJoystickProductForID(ids[i]),
            SDL_IsGamepad(ids[i]) ? "" : ": SDL doesn't know its button layout, so it can't be used as a pad");
    }
    SDL_free(ids);
}

SDL_DisplayID display_named(const std::string& name) {
    if (name.empty()) return SDL_GetPrimaryDisplay();
    int n = 0;
    SDL_DisplayID found = 0;
    if (SDL_DisplayID* ids = SDL_GetDisplays(&n)) {
        for (int i = 0; i < n && !found; ++i)
            if (const char* d = SDL_GetDisplayName(ids[i]); d && name == d) found = ids[i];
        SDL_free(ids);
    }
    if (!found) {
        SDL_Log("the settings' display \"%s\" isn't connected: using the main one", name.c_str());
        return SDL_GetPrimaryDisplay();
    }
    return found;
}
}  // namespace

struct Display::Impl {
    Options options;
    Picture picture;
    SDL_Window* window = nullptr;
    Gpu gpu;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swap_format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    std::vector<VkImage> swap_images;
    std::vector<VkImageView> swap_views;
    std::vector<VkSemaphore> rendered;  // one per swapchain image
    struct Submission {
        VkSemaphore acquired = VK_NULL_HANDLE;
        VkFence done = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
    };
    static constexpr unsigned kSubmissionCount = 2;
    Submission submissions[kSubmissionCount];
    unsigned next_submission = 0;
    VkCommandPool pool = VK_NULL_HANDLE;

    Submission& latest_submission() { return submissions[next_submission ^ 1u]; }
    Buffer staging;
    Image frame;      // the uploaded frame
    Image target;     // headless: what's presented
    bool need_rebuild = false;
    bool vsync_built = true;  // the present mode the swapchain has
    bool low_latency_built = true;  // and its image count's rule
    // Rebuilds for a suboptimal swapchain since the window last changed size:
    // a few, then it is used as it is (a surface that stays suboptimal would
    // otherwise cost a rebuild, with a wait for the GPU, every frame).
    unsigned suboptimal_rebuilds = 0;
    unsigned surfaces_lost = 0;  // in a row, without a present between
    std::chrono::steady_clock::time_point hidden_next{};  // minimised: the next present's time
    bool fullscreen_changed = false;  // (take_fullscreen_changed)
    // iPadOS: the app isn't in front (in the background, or another app's
    // or the system's view over it). Nothing is drawn or submitted then.
    bool background = false;
    // When low latency and vsync are on, optionally wait for the previous
    // picture to reach the screen before giving the compositor another.
    uint64_t present_id = 0, waitable_id = 0;
    std::chrono::nanoseconds present_budget = wait_budget(0.0);
    PresentStats present_stats;
    uint32_t buttons = 0;
    // Every controller SDL lists is opened: the first it lists can be a
    // virtual pad or a wheel's base, with the player's real one after it.
    // Each takes a place (port A, then B, C, D) when it first has a button
    // pressed: the first whose controller is unplugged, else the next. No
    // one connected ever moves up; an unplugged controller (known by its
    // serial, or its kind and name) takes its place back when it's plugged
    // in again, unless another has taken it meanwhile.
    static constexpr unsigned kPlaces = 4;
    struct Pad {
        SDL_Gamepad* pad = nullptr;
        SDL_JoystickID id = 0;
        std::string key;
        Display::PadState state;  // as of the last poll
        uint32_t buttons = 0;     // with the stick's ways and the triggers as buttons
        uint16_t rumble_level = 0;
        uint64_t rumble_refreshed = 0;
        bool pressed = false;  // a button seen since it was opened (said once)
    };
    std::vector<Pad> pads;
    std::vector<std::string> joined;  // the places' controllers, by key, in the order they joined
    bool log_input = false;    // QILIN_INPUT_LOG: every change of the buttons
    uint32_t logged = 0;

    void open_pad(SDL_JoystickID id) {
        for (const Pad& p : pads)
            if (p.id == id) return;
        SDL_Gamepad* pad = SDL_OpenGamepad(id);
        if (!pad) {
            say("controllers: can't open \"%s\": %s", SDL_GetGamepadNameForID(id) ? SDL_GetGamepadNameForID(id) : "?", SDL_GetError());
            return;
        }
        char guid[33]{};
        SDL_GUIDToString(SDL_GetGamepadGUIDForID(id), guid, sizeof guid);
        const char* identity = SDL_GetGamepadSerial(pad);
        std::string key = std::string(guid) + ":s:";
        if (!identity || !*identity) identity = SDL_GetGamepadName(pad), key = std::string(guid) + ":n:";
        constexpr char hex[] = "0123456789abcdef";
        if (identity)
            for (const unsigned char* at = reinterpret_cast<const unsigned char*>(identity); *at; ++at) key += hex[*at >> 4], key += hex[*at & 15];
        // Two of the same kind without serials: told apart by their order.
        const std::string family = key;
        for (unsigned index = 0;; ++index) {
            key = family + ":" + std::to_string(index);
            if (std::none_of(pads.begin(), pads.end(), [&](const Pad& o) { return o.key == key; })) break;
        }
        Pad entry;
        entry.pad = pad, entry.id = id, entry.key = key;
        pads.push_back(std::move(entry));
        const char* name = SDL_GetGamepadName(pad);
        const int place = place_of(key);
        if (place >= 0) say("controllers: \"%s\" is back, on port %c", name ? name : "a controller", 'A' + place);
        else say("controllers: \"%s\" connected (press a button and it takes the next port)", name ? name : "a controller");
    }
    void close_pad(SDL_JoystickID id) {
        for (size_t i = 0; i < pads.size(); ++i)
            if (pads[i].id == id) {
                const char* name = SDL_GetGamepadName(pads[i].pad);
                say("controllers: \"%s\" disconnected", name ? name : "the controller");
                SDL_RumbleGamepad(pads[i].pad, 0, 0, 0);
                SDL_CloseGamepad(pads[i].pad);
                pads.erase(pads.begin() + static_cast<std::ptrdiff_t>(i));
                return;
            }
    }
    void open_all_pads() {
        int n = 0;
        if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
            for (int i = 0; i < n; ++i) open_pad(ids[i]);
            SDL_free(ids);
        }
    }
    int place_of(const std::string& key) const {
        const auto it = std::find(joined.begin(), joined.end(), key);
        return it == joined.end() ? -1 : static_cast<int>(it - joined.begin());
    }
    Pad* at_place(unsigned place) {
        if (place >= joined.size()) return nullptr;
        for (Pad& p : pads)
            if (p.key == joined[place]) return &p;
        return nullptr;
    }
    const Pad* at_place(unsigned place) const { return const_cast<Impl*>(this)->at_place(place); }
    float stick_x = 0, stick_y = 0;
    bool moved = false;
    float mouse_x = 0, mouse_y = 0;  // window pixels
    float pic_x = 0, pic_y = 0, pic_w = 1, pic_h = 1;  // the picture's place, last present
    std::function<bool(const void*)> hook;
    std::function<void(VkCommandBuffer)> overlay;

    // The picture's drawing.
    VkShaderModule vert = VK_NULL_HANDLE, plain = VK_NULL_HANDLE, crt = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool dpool = VK_NULL_HANDLE;
    VkSampler linear = VK_NULL_HANDLE, nearest = VK_NULL_HANDLE;
    VkFormat pipeline_format = VK_FORMAT_UNDEFINED;
    VkPipeline pipelines[2] = {};  // by Look

    // SMAA 1x (three passes at the picture's own size: edges, blending weights, the blend) and
    // FSR 1 (EASU to the size it's shown at, then RCAS), made at first use; their images made
    // again when the sizes change. This present's: whether each runs (show), for record.
    VkDescriptorPool fx_pool = VK_NULL_HANDLE;
    VkDescriptorSetLayout smaa_set_layout = VK_NULL_HANDLE, fsr_set_layout = VK_NULL_HANDLE;
    VkPipelineLayout smaa_layout = VK_NULL_HANDLE, fsr_layout = VK_NULL_HANDLE;
    VkPipeline smaa_pipelines[3] = {}, fsr_pipelines[2] = {};
    VkDescriptorSet smaa_sets[3] = {}, fsr_sets[2] = {};
    Image smaa_images[3], fsr_images[2];
    Image smaa_area, smaa_search;  // SMAA's lookup tables
    struct FxSource {
        VkImageView view = VK_NULL_HANDLE;
        uint64_t revision = 0;
        uint32_t width = 0, height = 0;
        bool owned = false;
        bool operator==(const FxSource&) const = default;
    };
    struct Effects {
        VkImageView view;
        uint32_t width, height;
        bool use_fsr, smaa = false, easu = false, rcas = false, sample_source = false;
    };
    FxSource fx_source;
    bool smaa_ready = false, fsr_ready = false, fsr_with_smaa = false;
    float fx_sharpness = 0.0f;

    // Only the CPU-uploaded image is owned here. Callers supply a fresh
    // handle when presenting a renderer-owned image, including repetitions.
    uint64_t upload_revision = 0;
    uint32_t upload_lines = 0;
    float upload_aspect = 16.0f / 9.0f;
    FrameTimes times;
    std::string mode_note;  // what fullscreen chose, and why (even_mode)
    std::chrono::steady_clock::time_point last_new{};  // when the last new picture was presented
    bool counting = false;                            // last_new is set
    void count_new() {  // a new picture was presented
        const auto now = std::chrono::steady_clock::now();
        if (counting) times.add(std::chrono::duration<double, std::milli>(now - last_new).count());
        last_new = now, counting = true;
    }

    bool show(VkImage src, VkImageView view, uint32_t sw, uint32_t sh, float aspect, uint32_t lines, const uint8_t* rgba = nullptr,
              uint64_t source_revision = 0);

    void make_drawing() {
        vert = module(gpu, kPresentVert, sizeof kPresentVert);
        plain = module(gpu, kPlainFrag, sizeof kPlainFrag);
        crt = module(gpu, kCrtFrag, sizeof kCrtFrag);
        VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo sli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sli.bindingCount = 1;
        sli.pBindings = &b;
        check(vkCreateDescriptorSetLayout(gpu.device, &sli, nullptr, &set_layout), "vkCreateDescriptorSetLayout");
        VkPushConstantRange pr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &set_layout;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pr;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &layout), "vkCreatePipelineLayout");
        VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSubmissionCount};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = kSubmissionCount;
        dpi.poolSizeCount = 1;
        dpi.pPoolSizes = &size;
        check(vkCreateDescriptorPool(gpu.device, &dpi, nullptr, &dpool), "vkCreateDescriptorPool");
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = dpool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &set_layout;
        for (Submission& slot : submissions)
            check(vkAllocateDescriptorSets(gpu.device, &ai, &slot.set), "vkAllocateDescriptorSets");
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &linear), "vkCreateSampler");
        sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &nearest), "vkCreateSampler");
    }

    void destroy_pipelines() {
        for (VkPipeline& p : pipelines) {
            if (p) vkDestroyPipeline(gpu.device, p, nullptr);
            p = VK_NULL_HANDLE;
        }
    }

    // The two looks' pipelines, for the format drawn into.
    void make_pipelines(VkFormat format) {
        if (format == pipeline_format) return;
        destroy_pipelines();
        pipeline_format = format;
        VkPipelineShaderStageCreateInfo stages[2]{{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                  {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vert;
        stages[0].pName = "main";
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].pName = "main";
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState att{};
        att.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &att;
        const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 2;
        ds.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        ri.colorAttachmentCount = 1;
        ri.pColorAttachmentFormats = &format;
        VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
        pci.stageCount = 2;
        pci.pStages = stages;
        pci.pVertexInputState = &vi;
        pci.pInputAssemblyState = &ia;
        pci.pViewportState = &vp;
        pci.pRasterizationState = &rs;
        pci.pMultisampleState = &ms;
        pci.pColorBlendState = &cb;
        pci.pDynamicState = &ds;
        pci.layout = layout;
        const VkShaderModule frags[2] = {plain, crt};
        for (int i = 0; i < 2; ++i) {
            stages[1].module = frags[i];
            check(vkCreateGraphicsPipelines(gpu.device, VK_NULL_HANDLE, 1, &pci, nullptr, &pipelines[i]), "vkCreateGraphicsPipelines");
        }
    }

    void destroy_views() {
        for (VkImageView v : swap_views) vkDestroyImageView(gpu.device, v, nullptr);
        swap_views.clear();
    }

    void destroy_swapchain() {
        destroy_views();
        if (swapchain) vkDestroySwapchainKHR(gpu.device, swapchain, nullptr);
        swapchain = VK_NULL_HANDLE;
        swap_images.clear();
        for (VkSemaphore s : rendered) vkDestroySemaphore(gpu.device, s, nullptr);
        rendered.clear();
        waitable_id = 0;
    }

    // The window's surface is gone (the display driver restarted, the window
    // moved to a display another adapter drives): a new one, and a swapchain
    // on it at the next present. (From Mario Kart: Double Dash!!'s host.)
    void recreate_surface() {
#if defined(QILIN_IOS)
        die("the window's Vulkan surface is lost");
#else
        if (++surfaces_lost > 5) die("the window's Vulkan surface is lost again and again: the display driver may have stopped");
        check(vkDeviceWaitIdle(gpu.device), "vkDeviceWaitIdle before surface recreation");
        destroy_swapchain();
        vkDestroySurfaceKHR(gpu.instance, surface, nullptr);
        surface = make_sdl_surface(gpu.instance, window);
        VkBool32 can = VK_FALSE;
        check(vkGetPhysicalDeviceSurfaceSupportKHR(gpu.physical, gpu.family, surface, &can),
              "vkGetPhysicalDeviceSurfaceSupportKHR");
        if (!can) die("%s can't show the window any more (it is on a display another graphics adapter drives?)", gpu.name.c_str());
        need_rebuild = true;
        waitable_id = 0;
        std::fprintf(stderr, QILIN_APP ": the window's surface was lost: made again\n");
#endif
    }

    // Minimised, nothing is shown and a present returns at once: wait as a
    // 59.94 Hz display would, so the menu's loop doesn't spin (it is
    // otherwise paced by the display).
    void wait_hidden() {
        constexpr auto kPeriod = std::chrono::nanoseconds(16'683'350);
        const auto now = std::chrono::steady_clock::now();
        if (hidden_next < now - kPeriod * 4) hidden_next = now;  // the start, or after a stall
        hidden_next += kPeriod;
        std::this_thread::sleep_until(hidden_next);
    }

    bool surface_ready(VkResult result, const char* operation) {
        if (result == VK_ERROR_SURFACE_LOST_KHR) {
            recreate_surface();
            return false;
        }
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_INCOMPLETE) {
            need_rebuild = true;
            return false;
        }
        check(result, operation);
        return true;
    }

    // The window's pixel format. It doesn't depend on the window's size, so it is chosen even
    // while the window is minimised: the settings menu makes its pipeline for it at start-up,
    // which a minimised start used to leave VK_FORMAT_UNDEFINED. A surface that offers no
    // format at all can't be drawn to: stop rather than wait for one for ever.
    bool choose_format(VkSurfaceFormatKHR& chosen) {
        uint32_t n = 0;
        if (!surface_ready(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu.physical, surface, &n, nullptr),
                           "vkGetPhysicalDeviceSurfaceFormatsKHR")) return false;
        if (!n) die("the window's surface offers no pixel format");
        std::vector<VkSurfaceFormatKHR> formats(n);
        if (!surface_ready(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu.physical, surface, &n, formats.data()),
                           "vkGetPhysicalDeviceSurfaceFormatsKHR")) return false;
        if (!n) die("the window's surface offers no pixel format");
        formats.resize(n);
        chosen = formats.front();
        for (const auto& f : formats)
            if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
                f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
                chosen = f;
        // The overlay (the menu) was made for the first format: drawing it into another is
        // undefined, so a surface that changes format under it (the window moved to another
        // GPU's display) stops with the reason.
        if (overlay && swap_format != VK_FORMAT_UNDEFINED && chosen.format != swap_format)
            die("the window's pixel format changed (%d to %d) after the settings menu was made for it",
                static_cast<int>(swap_format), static_cast<int>(chosen.format));
        swap_format = chosen.format;
        need_format(gpu, swap_format, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT, "the window's pixel format");
        return true;
    }

    bool build_swapchain() {
        need_rebuild = true;
        VkSurfaceFormatKHR chosen{};
        if (!choose_format(chosen)) return false;
        int w = 0, h = 0;
        if (!SDL_GetWindowSizeInPixels(window, &w, &h) || w <= 0 || h <= 0) return false;
        VkSurfaceCapabilitiesKHR caps;
        if (!surface_ready(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu.physical, surface, &caps),
                           "vkGetPhysicalDeviceSurfaceCapabilitiesKHR")) return false;
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) die("the window's surface can't be drawn into");
        extent = caps.currentExtent;
        if (extent.width == UINT32_MAX) {
            extent = {std::clamp(static_cast<uint32_t>(w), caps.minImageExtent.width, caps.maxImageExtent.width),
                      std::clamp(static_cast<uint32_t>(h), caps.minImageExtent.height, caps.maxImageExtent.height)};
        }
        if (!extent.width || !extent.height) return false;
        uint32_t n = 0;
        // vsync: FIFO (every driver has it). Off: mailbox, else immediate, else FIFO after all.
        uint32_t mn = 0;
        if (!surface_ready(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu.physical, surface, &mn, nullptr),
                           "vkGetPhysicalDeviceSurfacePresentModesKHR")) return false;
        if (!mn) die("the window's surface offers no present mode");
        std::vector<VkPresentModeKHR> modes(mn);
        if (!surface_ready(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu.physical, surface, &mn, modes.data()),
                           "vkGetPhysicalDeviceSurfacePresentModesKHR")) return false;
        if (!mn) die("the window's surface offers no present mode");
        modes.resize(mn);
        const auto has = [&](VkPresentModeKHR m) { return std::find(modes.begin(), modes.end(), m) != modes.end(); };
        VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
        if (!picture.vsync) mode = has(VK_PRESENT_MODE_MAILBOX_KHR)     ? VK_PRESENT_MODE_MAILBOX_KHR
                                   : has(VK_PRESENT_MODE_IMMEDIATE_KHR) ? VK_PRESENT_MODE_IMMEDIATE_KHR
                                                                        : VK_PRESENT_MODE_FIFO_KHR;
        vsync_built = picture.vsync;
        low_latency_built = picture.low_latency;
        VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        sci.surface = surface;
        // Low latency with vsync: the fewest images FIFO allows (two at least), so at most one
        // finished picture waits for the display; otherwise one more than the least.
        // (From Metropolis Street Racer's host.)
        const uint32_t least = std::max(caps.minImageCount, 2u);
        const uint32_t want = picture.vsync && picture.low_latency ? least : least + 1;
        sci.minImageCount = caps.maxImageCount ? std::min(want, caps.maxImageCount) : want;
        sci.imageFormat = chosen.format;
        sci.imageColorSpace = chosen.colorSpace;
        sci.imageExtent = extent;
        sci.imageArrayLayers = 1;
        sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        sci.preTransform = caps.currentTransform;
        const uint32_t alpha = caps.supportedCompositeAlpha;
        if (!alpha) die("the window's surface supports no composite alpha mode");
        sci.compositeAlpha = static_cast<VkCompositeAlphaFlagBitsKHR>(alpha & (0u - alpha));
        sci.presentMode = mode;
        sci.clipped = VK_TRUE;
        sci.oldSwapchain = swapchain;
        check(vkDeviceWaitIdle(gpu.device), "vkDeviceWaitIdle before swapchain recreation");
        VkSwapchainKHR next = VK_NULL_HANDLE;
        const VkResult created = vkCreateSwapchainKHR(gpu.device, &sci, nullptr, &next);
        // Supplying oldSwapchain retires it even if creation fails.
        destroy_swapchain();
        if (!surface_ready(created, "vkCreateSwapchainKHR")) return false;
        swapchain = next;
        if (!surface_ready(vkGetSwapchainImagesKHR(gpu.device, swapchain, &n, nullptr),
                           "vkGetSwapchainImagesKHR") || !n) return false;
        swap_images.resize(n);
        if (!surface_ready(vkGetSwapchainImagesKHR(gpu.device, swapchain, &n, swap_images.data()),
                           "vkGetSwapchainImagesKHR") || !n) return false;
        swap_images.resize(n);
        for (VkImage im : swap_images) {
            VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = im;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = swap_format;
            vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageView v;
            check(vkCreateImageView(gpu.device, &vci, nullptr, &v), "vkCreateImageView");
            swap_views.push_back(v);
        }
        rendered.resize(n);
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (auto& s : rendered) check(vkCreateSemaphore(gpu.device, &si, nullptr, &s), "vkCreateSemaphore");
        make_pipelines(swap_format);
        present_budget = wait_budget(window_refresh(window));
        need_rebuild = false;
        return true;
    }

    // A one-off copy of `bytes` into a whole image (SMAA's tables), left SHADER_READ_ONLY.
    void upload_once(const Image& im, const void* bytes, VkDeviceSize size) {
        Buffer b = Buffer::host_visible(gpu, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        std::memcpy(b.mapped, bytes, size_t(size));
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        VkCommandBuffer one = VK_NULL_HANDLE;
        check(vkAllocateCommandBuffers(gpu.device, &cai, &one), "vkAllocateCommandBuffers");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(one, &bi), "vkBeginCommandBuffer");
        transition(one, im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {im.width, im.height, 1};
        vkCmdCopyBufferToImage(one, b.buffer, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        transition(one, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        check(vkEndCommandBuffer(one), "vkEndCommandBuffer");
        VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        cbi.commandBuffer = one;
        VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        si.commandBufferInfoCount = 1;
        si.pCommandBufferInfos = &cbi;
        check(vkQueueSubmit2(gpu.queue, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit2");
        check(vkQueueWaitIdle(gpu.queue), "vkQueueWaitIdle");
        vkFreeCommandBuffers(gpu.device, pool, 1, &one);
        b.destroy(gpu);
    }

    VkShaderModule module_of(std::span<const uint32_t> code) { return module(gpu, code.data(), code.size_bytes()); }

    // The sets both effects use, from one pool: SMAA's three passes (three images each) and FSR's two.
    void make_fx_pool() {
        if (fx_pool) return;
        const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 9 + 2}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 5;
        dpi.poolSizeCount = 2;
        dpi.pPoolSizes = sizes;
        check(vkCreateDescriptorPool(gpu.device, &dpi, nullptr, &fx_pool), "vkCreateDescriptorPool");
    }
    VkDescriptorSet allocate_set(VkDescriptorSetLayout l) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = fx_pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &l;
        VkDescriptorSet made = VK_NULL_HANDLE;
        check(vkAllocateDescriptorSets(gpu.device, &ai, &made), "vkAllocateDescriptorSets");
        return made;
    }

    // SMAA's pipelines, sets and tables (once), and its images at the picture's size.
    void smaa_objects(uint32_t width, uint32_t height) {
        if (!smaa_layout) {
            make_fx_pool();
            VkDescriptorSetLayoutBinding b[3]{};
            for (uint32_t i = 0; i < 3; ++i) b[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
            VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            sl.bindingCount = 3;
            sl.pBindings = b;
            check(vkCreateDescriptorSetLayout(gpu.device, &sl, nullptr, &smaa_set_layout), "vkCreateDescriptorSetLayout");
            const VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
            VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pl.setLayoutCount = 1;
            pl.pSetLayouts = &smaa_set_layout;
            pl.pushConstantRangeCount = 1;
            pl.pPushConstantRanges = &push;
            check(vkCreatePipelineLayout(gpu.device, &pl, nullptr, &smaa_layout), "vkCreatePipelineLayout");
            const std::span<const uint32_t> code[3][2] = {{smaa_spirv::kSmaa1_vert, smaa_spirv::kSmaa1_frag},
                                                          {smaa_spirv::kSmaa2_vert, smaa_spirv::kSmaa2_frag},
                                                          {smaa_spirv::kSmaa3_vert, smaa_spirv::kSmaa3_frag}};
            for (uint32_t pass = 0; pass < 3; ++pass) {
                VkShaderModule modules[2] = {module_of(code[pass][0]), module_of(code[pass][1])};
                VkPipelineShaderStageCreateInfo stages[2]{{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                          {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
                for (int i = 0; i < 2; ++i) {
                    stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
                    stages[i].module = modules[i];
                    stages[i].pName = "main";
                }
                VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
                VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
                ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
                VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
                vp.viewportCount = vp.scissorCount = 1;
                VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
                rs.polygonMode = VK_POLYGON_MODE_FILL;
                rs.cullMode = VK_CULL_MODE_NONE;
                rs.lineWidth = 1.0f;
                VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
                ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
                VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
                VkPipelineColorBlendAttachmentState att{};
                att.colorWriteMask = 0xF;
                VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
                cb.attachmentCount = 1;
                cb.pAttachments = &att;
                const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
                VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
                dyn.dynamicStateCount = 2;
                dyn.pDynamicStates = dynamic;
                const VkFormat format = kFrameFormat;
                VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
                ri.colorAttachmentCount = 1;
                ri.pColorAttachmentFormats = &format;
                VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
                info.stageCount = 2;
                info.pStages = stages;
                info.pVertexInputState = &vi;
                info.pInputAssemblyState = &ia;
                info.pViewportState = &vp;
                info.pRasterizationState = &rs;
                info.pMultisampleState = &ms;
                info.pDepthStencilState = &ds;
                info.pColorBlendState = &cb;
                info.pDynamicState = &dyn;
                info.layout = smaa_layout;
                check(vkCreateGraphicsPipelines(gpu.device, VK_NULL_HANDLE, 1, &info, nullptr, &smaa_pipelines[pass]), "vkCreateGraphicsPipelines");
                for (VkShaderModule m : modules) vkDestroyShaderModule(gpu.device, m, nullptr);
                smaa_sets[pass] = allocate_set(smaa_set_layout);
            }
            // The area table (two channels a texel) and the search table (one), as RGBA8.
            std::vector<uint8_t> area(size_t{AREATEX_WIDTH} * AREATEX_HEIGHT * 4), search(size_t{SEARCHTEX_WIDTH} * SEARCHTEX_HEIGHT * 4);
            for (size_t i = 0; i < size_t{AREATEX_WIDTH} * AREATEX_HEIGHT; ++i)
                area[i * 4] = smaa_tables::areaTexBytes[i * 2], area[i * 4 + 1] = smaa_tables::areaTexBytes[i * 2 + 1];
            for (size_t i = 0; i < size_t{SEARCHTEX_WIDTH} * SEARCHTEX_HEIGHT; ++i) search[i * 4] = smaa_tables::searchTexBytes[i];
            constexpr VkImageUsageFlags kTable = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            smaa_area = Image::create(gpu, AREATEX_WIDTH, AREATEX_HEIGHT, kFrameFormat, kTable);
            smaa_search = Image::create(gpu, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, kFrameFormat, kTable);
            upload_once(smaa_area, area.data(), area.size());
            upload_once(smaa_search, search.data(), search.size());
        }
        if (smaa_images[0].width == width && smaa_images[0].height == height) return;
        for (Image& im : smaa_images) {
            im.destroy(gpu);
            im = Image::create(gpu, width, height, kFrameFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        }
    }

    // FSR's pipelines and sets (once), and its images at the size the picture is shown at.
    void fsr_objects(uint32_t width, uint32_t height) {
        if (!fsr_layout) {
            make_fx_pool();
            VkDescriptorSetLayoutBinding b[2]{};
            b[0] = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
            b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
            VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            sl.bindingCount = 2;
            sl.pBindings = b;
            check(vkCreateDescriptorSetLayout(gpu.device, &sl, nullptr, &fsr_set_layout), "vkCreateDescriptorSetLayout");
            const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, 80};
            VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pl.setLayoutCount = 1;
            pl.pSetLayouts = &fsr_set_layout;
            pl.pushConstantRangeCount = 1;
            pl.pPushConstantRanges = &push;
            check(vkCreatePipelineLayout(gpu.device, &pl, nullptr, &fsr_layout), "vkCreatePipelineLayout");
            const std::span<const uint32_t> code[2] = {fsr_spirv::kFsr_easu, fsr_spirv::kFsr_rcas};
            for (int i = 0; i < 2; ++i) {
                const VkShaderModule m = module_of(code[i]);
                VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
                ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
                ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                ci.stage.module = m;
                ci.stage.pName = "main";
                ci.layout = fsr_layout;
                check(vkCreateComputePipelines(gpu.device, VK_NULL_HANDLE, 1, &ci, nullptr, &fsr_pipelines[i]), "vkCreateComputePipelines");
                vkDestroyShaderModule(gpu.device, m, nullptr);
                fsr_sets[i] = allocate_set(fsr_set_layout);
            }
        }
        if (fsr_images[0].width == width && fsr_images[0].height == height) return;
        for (Image& im : fsr_images) {
            im.destroy(gpu);
            im = Image::create(gpu, width, height, kFrameFormat, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        }
    }

    void write_sets(VkDescriptorSet to, const VkDescriptorImageInfo* images, const VkDescriptorType* types, uint32_t n) {
        VkWriteDescriptorSet w[3]{};
        for (uint32_t i = 0; i < n; ++i) {
            w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w[i].dstSet = to;
            w[i].dstBinding = i;
            w[i].descriptorCount = 1;
            w[i].descriptorType = types[i];
            w[i].pImageInfo = &images[i];
        }
        vkUpdateDescriptorSets(gpu.device, n, w, 0, nullptr);
    }

    // The latest submission's fence protects all effect images. Keep completed passes
    // for this source revision, including across swapchain rebuilds.
    Effects prepare_fx(const FxSource& source, VkExtent2D shown) {
        if (source.revision == 0 || source != fx_source) {
            fx_source = source;
            smaa_ready = fsr_ready = false;
        }
        VkImageView view = source.view;
        const bool use_fsr = picture.fsr && picture.scaling != Scaling::integer && shown.width && shown.height &&
                             (shown.width > source.width || shown.height > source.height);
        Effects fx{view, source.width, source.height, use_fsr};
        const VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        constexpr VkDescriptorType kSampled = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        fx.smaa = picture.smaa && !smaa_ready;
        if (fx.smaa) {
            smaa_objects(source.width, source.height);
            // What each pass reads: the colour; the edges, the area and search tables; the colour and the weights.
            const VkDescriptorImageInfo in[3][3] = {
                {{linear, view, read}, {linear, smaa_area.view, read}, {nearest, smaa_search.view, read}},
                {{linear, smaa_images[0].view, read}, {linear, smaa_area.view, read}, {nearest, smaa_search.view, read}},
                {{linear, view, read}, {linear, smaa_images[1].view, read}, {nearest, smaa_search.view, read}}};
            const VkDescriptorType types[3] = {kSampled, kSampled, kSampled};
            for (uint32_t pass = 0; pass < 3; ++pass) write_sets(smaa_sets[pass], in[pass], types, 3);
            smaa_ready = true;
        }
        if (picture.smaa) view = smaa_images[2].view;
        if (use_fsr) {
            fx.easu = !fsr_ready || fsr_with_smaa != picture.smaa ||
                      fsr_images[0].width != shown.width || fsr_images[0].height != shown.height;
            fx.rcas = fx.easu || fx_sharpness != picture.sharpness;
            if (fx.easu) {
                fsr_objects(shown.width, shown.height);
                const VkDescriptorType types[2] = {kSampled, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
                const VkDescriptorImageInfo easu[2] = {{linear, view, read}, {VK_NULL_HANDLE, fsr_images[0].view, VK_IMAGE_LAYOUT_GENERAL}};
                const VkDescriptorImageInfo rcas[2] = {{linear, fsr_images[0].view, read}, {VK_NULL_HANDLE, fsr_images[1].view, VK_IMAGE_LAYOUT_GENERAL}};
                write_sets(fsr_sets[0], easu, types, 2);
                write_sets(fsr_sets[1], rcas, types, 2);
                fsr_ready = true;
                fsr_with_smaa = picture.smaa;
            }
            fx_sharpness = picture.sharpness;
            view = fsr_images[1].view;
        }
        fx.view = view;
        fx.sample_source = fx.smaa || (!picture.smaa && (!use_fsr || fx.easu));
        return fx;
    }

    // The effects' commands, with the picture (sw x sh) ready to sample.
    void record_fx(VkCommandBuffer cmd, const Effects& fx) {
        const uint32_t sw = fx.width, sh = fx.height;
        if (fx.smaa) {
            const float metrics[4] = {1.0f / float(sw), 1.0f / float(sh), float(sw), float(sh)};
            for (uint32_t pass = 0; pass < 3; ++pass) {
                const Image& out = smaa_images[pass];
                transition(cmd, out.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
                VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                ca.imageView = out.view;
                ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                ca.loadOp = pass == 2 ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_CLEAR;  // edge detection discards the rest
                ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
                ri.renderArea = {{0, 0}, {out.width, out.height}};
                ri.layerCount = 1;
                ri.colorAttachmentCount = 1;
                ri.pColorAttachments = &ca;
                vkCmdBeginRendering(cmd, &ri);
                const VkViewport vp{0, 0, float(out.width), float(out.height), 0, 1};
                const VkRect2D all{{0, 0}, {out.width, out.height}};
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, smaa_pipelines[pass]);
                vkCmdSetViewport(cmd, 0, 1, &vp);
                vkCmdSetScissor(cmd, 0, 1, &all);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, smaa_layout, 0, 1, &smaa_sets[pass], 0, nullptr);
                vkCmdPushConstants(cmd, smaa_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof metrics, metrics);
                vkCmdDraw(cmd, 3, 1, 0, 0);
                vkCmdEndRendering(cmd);
                transition(cmd, out.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
        }
        if (fx.rcas) {
            for (uint32_t pass = fx.easu ? 0u : 1u; pass < 2; ++pass) {
                const Image& out = fsr_images[pass];
                transition(cmd, out.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
                uint32_t push[20] = {};
                if (pass == 0) fsr::easu_constants(sw, sh, out.width, out.height, push);
                else fsr::rcas_constants(picture.sharpness, push);
                push[16] = out.width, push[17] = out.height;
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fsr_pipelines[pass]);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fsr_layout, 0, 1, &fsr_sets[pass], 0, nullptr);
                vkCmdPushConstants(cmd, fsr_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
                vkCmdDispatch(cmd, (out.width + 15) / 16, (out.height + 15) / 16, 1);  // a 16x16 tile a group
                transition(cmd, out.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
        }
    }

    void destroy_fx() {
        for (Image& im : smaa_images) im.destroy(gpu);
        for (Image& im : fsr_images) im.destroy(gpu);
        smaa_area.destroy(gpu), smaa_search.destroy(gpu);
        for (VkPipeline p : smaa_pipelines) if (p) vkDestroyPipeline(gpu.device, p, nullptr);
        for (VkPipeline p : fsr_pipelines) if (p) vkDestroyPipeline(gpu.device, p, nullptr);
        if (smaa_layout) vkDestroyPipelineLayout(gpu.device, smaa_layout, nullptr);
        if (fsr_layout) vkDestroyPipelineLayout(gpu.device, fsr_layout, nullptr);
        if (smaa_set_layout) vkDestroyDescriptorSetLayout(gpu.device, smaa_set_layout, nullptr);
        if (fsr_set_layout) vkDestroyDescriptorSetLayout(gpu.device, fsr_set_layout, nullptr);
        if (fx_pool) vkDestroyDescriptorPool(gpu.device, fx_pool, nullptr);
    }


    // The picture's place in a target this size: see Scaling.
    VkRect2D place(VkExtent2D size, float aspect, uint32_t lines) const {
        const float W = float(size.width), H = float(size.height);
        if (picture.scaling == Scaling::stretch) return {{0, 0}, size};
        if (picture.scaling == Scaling::integer && lines) {
            const uint32_t bh = lines, bw = uint32_t(std::lround(lines * aspect));
            const uint32_t k = bw ? std::min(size.width / bw, size.height / bh) : 0;  // (a picture too narrow to have a width: fit it)
            if (k >= 1) return {{int32_t((size.width - bw * k) / 2), int32_t((size.height - bh * k) / 2)}, {bw * k, bh * k}};
        }
        float w = W, h = W / aspect;  // fit, and whole multiples where even 1x doesn't fit
        if (h > H) h = H, w = H * aspect;
        const int32_t x = int32_t((W - w) / 2), y = int32_t((H - h) / 2);
        return {{x, y}, {uint32_t(std::lround(w)), uint32_t(std::lround(h))}};
    }

    // Record: the source ready to sample (uploading the frame if it's ours),
    // then the drawing into dst, left in final_layout.
    void record(const Submission& slot, VkImage dst, VkImageView dst_view, VkExtent2D dst_size, VkImageLayout final_layout,
                float aspect, uint32_t lines, VkImage src, bool upload, const Effects& fx) {
        const VkCommandBuffer cmd = slot.cmd;
        if (upload) {
            transition(cmd, frame.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {frame.width, frame.height, 1};
            vkCmdCopyBufferToImage(cmd, staging.buffer, frame.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            transition(cmd, frame.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        } else if (src && fx.sample_source) {
            transition(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
        record_fx(cmd, fx);
        transition(cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = dst_view;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, dst_size};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        const VkRect2D r = place(dst_size, aspect, lines);
        pic_x = float(r.offset.x), pic_y = float(r.offset.y), pic_w = float(r.extent.width), pic_h = float(r.extent.height);
        const VkViewport vp{pic_x, pic_y, pic_w, pic_h, 0, 1};
        const VkRect2D whole{{0, 0}, dst_size};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &whole);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[picture.look == Look::crt ? 1 : 0]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &slot.set, 0, nullptr);
        const Push p{{lines ? float(std::lround(lines * aspect)) : pic_w, lines ? float(lines) : pic_h}, picture.scanlines, picture.mask};
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        if (overlay) {
            const VkViewport full{0, 0, float(dst_size.width), float(dst_size.height), 0, 1};
            vkCmdSetViewport(cmd, 0, 1, &full);
            overlay(cmd);
        }
        vkCmdEndRendering(cmd);
        transition(cmd, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, final_layout);
        if (src && fx.sample_source)  // back as the caller gave it
            transition(cmd, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    }
};

Display::Display(const Options& options) : impl_(std::make_unique<Impl>()) {
    Impl& d = *impl_;
    d.options = options;
    d.picture = options.picture;
    if (options.headless) {
        d.gpu = Gpu::create({}, false);
        d.target = Image::create(d.gpu, options.width, options.height, kFrameFormat,
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    } else {
        // Keep discovering hotplug events in the background. poll() still
        // suppresses controls and rumble while another window has focus.
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        SDL_SetHint(SDL_HINT_APP_NAME, QILIN_APP_TITLE);  // what the system's sound mixer and the like call it
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) die("SDL can't start: %s", SDL_GetError());
        d.log_input = std::getenv("QILIN_INPUT_LOG") != nullptr;
        list_controllers();
        d.open_all_pads();  // those already connected (not only the ones SDL announces later)
        const SDL_DisplayID on = display_named(options.monitor);
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, options.title);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, options.width);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, options.height);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(on));
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(on));
#if defined(QILIN_IOS)
        // The whole screen, always (the status bar hidden with it), its
        // surface from a Metal layer (make_metal_surface).
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_METAL_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, true);
#else
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, options.fullscreen);
#endif
        d.window = SDL_CreateWindowWithProperties(props);
        SDL_DestroyProperties(props);
        if (!d.window) die("can't open a window: %s", SDL_GetError());
#if defined(QILIN_IOS)
        static const char* const ext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_METAL_SURFACE_EXTENSION_NAME};
        d.gpu = Gpu::create(ext, true, make_metal_surface, d.window, &d.surface);
#else
        Uint32 n = 0;
        const char* const* ext = SDL_Vulkan_GetInstanceExtensions(&n);
        if (!ext) die("SDL has no Vulkan surface support here: %s", SDL_GetError());
        d.gpu = Gpu::create(std::span(ext, n), true, make_sdl_surface, d.window, &d.surface);
#endif
    }
    need_format(d.gpu, kFrameFormat, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT,
                "frames");
    d.make_drawing();
    if (d.window) d.build_swapchain();
    else d.make_pipelines(kFrameFormat);
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = d.gpu.family;
    check(vkCreateCommandPool(d.gpu.device, &pci, nullptr, &d.pool), "vkCreateCommandPool");
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = d.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    for (Impl::Submission& slot : d.submissions) {
        check(vkAllocateCommandBuffers(d.gpu.device, &cai, &slot.cmd), "vkAllocateCommandBuffers");
        if (d.window) check(vkCreateSemaphore(d.gpu.device, &si, nullptr, &slot.acquired), "vkCreateSemaphore");
        check(vkCreateFence(d.gpu.device, &fi, nullptr, &slot.done), "vkCreateFence");
    }
    if (d.window && options.fullscreen) set_fullscreen(true);  // created borderless: now the mode that shows frames evenly
}

Display::~Display() {
    Impl& d = *impl_;
    if (d.gpu.device) {
        vkDeviceWaitIdle(d.gpu.device);
        d.staging.destroy(d.gpu);
        d.frame.destroy(d.gpu);
        d.target.destroy(d.gpu);
        d.destroy_pipelines();
        d.destroy_fx();
        vkDestroySampler(d.gpu.device, d.linear, nullptr);
        vkDestroySampler(d.gpu.device, d.nearest, nullptr);
        vkDestroyDescriptorPool(d.gpu.device, d.dpool, nullptr);
        vkDestroyPipelineLayout(d.gpu.device, d.layout, nullptr);
        vkDestroyDescriptorSetLayout(d.gpu.device, d.set_layout, nullptr);
        for (VkShaderModule m : {d.vert, d.plain, d.crt}) vkDestroyShaderModule(d.gpu.device, m, nullptr);
        for (VkSemaphore s : d.rendered) vkDestroySemaphore(d.gpu.device, s, nullptr);
        for (const Impl::Submission& slot : d.submissions) {
            if (slot.acquired) vkDestroySemaphore(d.gpu.device, slot.acquired, nullptr);
            vkDestroyFence(d.gpu.device, slot.done, nullptr);
        }
        vkDestroyCommandPool(d.gpu.device, d.pool, nullptr);
        d.destroy_views();
        if (d.swapchain) vkDestroySwapchainKHR(d.gpu.device, d.swapchain, nullptr);
    }
    if (d.surface) vkDestroySurfaceKHR(d.gpu.instance, d.surface, nullptr);
#if defined(QILIN_IOS)
    if (g_metal_view) SDL_Metal_DestroyView(g_metal_view);
    g_metal_view = nullptr;
#endif
    d.gpu.destroy();
    for (Impl::Pad& p : d.pads) {
        SDL_RumbleGamepad(p.pad, 0, 0, 0);
        SDL_CloseGamepad(p.pad);
    }
    d.pads.clear();
    if (d.window) {
        SDL_DestroyWindow(d.window);
        SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    }
}

bool Display::poll() {
    Impl& d = *impl_;
    if (!d.window) return true;
    SDL_Event e;
    d.moved = false;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) return false;
        // A new size, or a display with another mode or scale (moved, or changed under it): a new swapchain.
        if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED || e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED ||
            e.type == SDL_EVENT_WINDOW_RESTORED || e.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED)
            d.need_rebuild = true, d.suboptimal_rebuilds = 0;
        if (e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || e.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) d.fullscreen_changed = true;
#if defined(QILIN_IOS)
        // iPadOS allows no GPU work in the background: from "will enter the
        // background" (the app no longer in front: Control Centre, a call,
        // the home screen) nothing is drawn, and what was submitted is let
        // finish. The game parks (video.cpp) until the app is in front
        // again, when the window's images are made again (they may have
        // changed size, or be out of date).
        if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND) {
            if (!d.background) {
                d.background = true;
                check(vkDeviceWaitIdle(d.gpu.device), "vkDeviceWaitIdle (the app going to the background)");
                say("the app is in the background: the game is paused");
            }
        } else if (e.type == SDL_EVENT_DID_ENTER_FOREGROUND && d.background) {
            d.background = false;
            d.need_rebuild = true;
            say("the app is in front again: the game goes on");
        }
#endif
        if (e.type == SDL_EVENT_JOYSTICK_ADDED && !SDL_IsGamepad(e.jdevice.which)) list_controllers();  // say why it isn't used
        if (e.type == SDL_EVENT_GAMEPAD_ADDED) d.open_pad(e.gdevice.which);
        if (e.type == SDL_EVENT_GAMEPAD_REMOVED) d.close_pad(e.gdevice.which);
        // Full screen, whatever else is going on.
        if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat &&
            (e.key.key == SDLK_F11 || (e.key.key == SDLK_RETURN && (e.key.mod & SDL_KMOD_ALT)))) {
            set_fullscreen(!fullscreen());
            continue;
        }
        if (d.hook && d.hook(&e)) continue;
        if (e.type == SDL_EVENT_MOUSE_MOTION) {
            const float density = SDL_GetWindowPixelDensity(d.window);
            d.mouse_x = e.motion.x * density;
            d.mouse_y = e.motion.y * density;
            d.moved = true;
        }
    }
    // Another window has the keyboard: the game sees nothing held, and no pad rumbles.
    if (!focused()) {
        d.buttons = 0, d.stick_x = d.stick_y = 0, d.moved = false;
        for (Impl::Pad& pad : d.pads) {
            pad.state = {};
            pad.state.connected = true;
            pad.buttons = 0;
        }
        for (unsigned k = 0; k < Impl::kPlaces; ++k) rumble(k, 0.0f);
        return true;
    }
    uint32_t b = 0;
    d.stick_x = d.stick_y = 0;
    for (Impl::Pad& pad : d.pads) {
        SDL_Gamepad* p = pad.pad;
        struct Map {
            SDL_GamepadButton sdl;
            uint32_t bit;
        };
        static constexpr Map kMap[] = {
            {SDL_GAMEPAD_BUTTON_DPAD_UP, kPadUp},         {SDL_GAMEPAD_BUTTON_DPAD_DOWN, kPadDown},
            {SDL_GAMEPAD_BUTTON_DPAD_LEFT, kPadLeft},     {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, kPadRight},
            {SDL_GAMEPAD_BUTTON_SOUTH, kPadA},            {SDL_GAMEPAD_BUTTON_EAST, kPadB},
            {SDL_GAMEPAD_BUTTON_WEST, kPadX},             {SDL_GAMEPAD_BUTTON_NORTH, kPadY},
            {SDL_GAMEPAD_BUTTON_START, kPadStart},        {SDL_GAMEPAD_BUTTON_BACK, kPadBack},
            {SDL_GAMEPAD_BUTTON_GUIDE, kPadGuide},        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, kPadLB},
            {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, kPadRB},  {SDL_GAMEPAD_BUTTON_LEFT_STICK, kPadL3},
            {SDL_GAMEPAD_BUTTON_RIGHT_STICK, kPadR3},
        };
        uint32_t held = 0;
        for (const Map& m : kMap)
            if (SDL_GetGamepadButton(p, m.sdl)) held |= m.bit;
        const auto unit = [p](SDL_GamepadAxis ax) { return std::clamp(SDL_GetGamepadAxis(p, ax) / 32767.0f, -1.0f, 1.0f); };
        Display::PadState& r = pad.state;
        r.connected = true;
        r.lx = unit(SDL_GAMEPAD_AXIS_LEFTX), r.ly = unit(SDL_GAMEPAD_AXIS_LEFTY);
        r.rx = unit(SDL_GAMEPAD_AXIS_RIGHTX), r.ry = unit(SDL_GAMEPAD_AXIS_RIGHTY);
        r.lt = std::max(0.0f, unit(SDL_GAMEPAD_AXIS_LEFT_TRIGGER)), r.rt = std::max(0.0f, unit(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
        r.buttons = held;
        // The triggers and the left stick's four ways, as buttons too (half way).
        if (SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16384) held |= kPadLT;
        if (SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16384) held |= kPadRT;
        const int x = SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_LEFTY);
        if (x < -16384) held |= kPadLeft;
        if (x > 16384) held |= kPadRight;
        if (y < -16384) held |= kPadUp;
        if (y > 16384) held |= kPadDown;
        pad.buttons = held;
        b |= held;
        if (pad.pressed || held) {
            const bool first_press = !pad.pressed;
            pad.pressed = true;
            const char* name = SDL_GetGamepadName(p);
            if (d.place_of(pad.key) < 0) {
                // The first place whose controller is unplugged, else the next.
                unsigned place = 0;
                while (place < d.joined.size() && d.at_place(place)) ++place;
                if (place < d.joined.size()) d.joined[place] = pad.key;
                else if (place < Impl::kPlaces) d.joined.push_back(pad.key);
                if (place < Impl::kPlaces) say("controllers: \"%s\" works (buttons 0x%x): port %c", name ? name : "the controller", held, char('A' + place));
                else if (first_press) say("controllers: \"%s\" works, but the four ports are taken", name ? name : "the controller");
            }
        }
        // The right stick (a dead zone of a quarter, then linear to 1): whichever pad's is pushed furthest.
        const auto axis = [](int v) {
            const float f = std::clamp(v / 32767.0f, -1.0f, 1.0f);
            return std::fabs(f) < 0.25f ? 0.0f : (f - std::copysign(0.25f, f)) / 0.75f;
        };
        const float sx = axis(SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_RIGHTX)), sy = -axis(SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_RIGHTY));
        if (sx * sx + sy * sy > d.stick_x * d.stick_x + d.stick_y * d.stick_y) d.stick_x = sx, d.stick_y = sy;
    }
    // (Only over this window: a click in another window that covers it isn't the game's.)
    if (SDL_GetMouseFocus() == d.window && (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK)) b |= kPadClick;
    if (d.log_input && b != d.logged) say("input: buttons 0x%05x", b);
    d.logged = b;
    d.buttons = b;
    return true;
}

uint32_t Display::buttons() const { return impl_->buttons; }
int Display::key_code(const char* name) const {
    const SDL_Scancode sc = SDL_GetScancodeFromName(name);
    return sc == SDL_SCANCODE_UNKNOWN ? -1 : static_cast<int>(sc);
}
bool Display::key_down(int code) const {
    if (impl_->window == nullptr || code < 0 || !focused()) return false;
    int n = 0;
    const bool* k = SDL_GetKeyboardState(&n);
    return code < n && k[code];
}
float Display::screen_aspect() const {
    if (!impl_->window) return float(impl_->options.width) / float(impl_->options.height);
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(impl_->window, &w, &h);
    return w > 0 && h > 0 ? float(w) / float(h) : 0.0f;
}
bool Display::resize_headless(uint32_t width, uint32_t height) {
    Impl& d = *impl_;
    if (d.window || !width || !height) return false;
    if (d.options.width == width && d.options.height == height) return true;
    check(vkDeviceWaitIdle(d.gpu.device), "vkDeviceWaitIdle");
    d.target.destroy(d.gpu);
    d.target = Image::create(d.gpu, width, height, kFrameFormat,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    d.options.width = width, d.options.height = height;
    return true;
}
double Display::refresh_rate() const { return window_refresh(impl_->window); }

#if defined(QILIN_IOS)
// The app's only window has the input whenever the app is in front.
bool Display::focused() const { return impl_->window && !impl_->background; }
#else
bool Display::focused() const { return impl_->window && (SDL_GetWindowFlags(impl_->window) & SDL_WINDOW_INPUT_FOCUS); }
#endif
bool Display::in_background() const { return impl_->background; }
Display::PadState Display::pad_state() const { return pad_state(0); }
Display::PadState Display::pad_state(unsigned player) const {
    const Impl::Pad* p = player < Impl::kPlaces ? impl_->at_place(player) : nullptr;
    return p ? p->state : PadState{};
}
std::string Display::player_controller(unsigned player) const {
    const Impl& d = *impl_;
    if (player >= d.joined.size()) return {};
    const Impl::Pad* p = d.at_place(player);
    if (!p) return "(unplugged: its place is kept)";
    const char* name = SDL_GetGamepadName(p->pad);
    return name ? name : "a controller";
}
unsigned Display::controllers_connected() const { return static_cast<unsigned>(impl_->pads.size()); }
void Display::reset_player_order() {
    Impl& d = *impl_;
    for (unsigned k = 0; k < Impl::kPlaces; ++k) rumble(k, 0.0f);
    d.joined.clear();
    for (Impl::Pad& p : d.pads) p.pressed = false;
}
void Display::right_stick(float& x, float& y) const {
    x = impl_->stick_x;
    y = impl_->stick_y;
}
bool Display::mouse_moved(float& x, float& y) const {
    const Impl& d = *impl_;
    if (!d.moved) return false;
    x = (d.mouse_x - d.pic_x) / d.pic_w * 2.0f - 1.0f;
    y = 1.0f - (d.mouse_y - d.pic_y) / d.pic_h * 2.0f;
    return true;
}

void Display::rumble(bool on) { rumble(0, on ? 1.0f : 0.0f); }
void Display::rumble(unsigned player, float strength) {
    Impl& d = *impl_;
    Impl::Pad* p = player < Impl::kPlaces ? d.at_place(player) : nullptr;
    if (!p) return;
    if (!focused() || !std::isfinite(strength)) strength = 0.0f;  // not while another window has the keyboard
    const uint16_t level = static_cast<uint16_t>(std::clamp(strength, 0.0f, 1.0f) * 65535.0f + 0.5f);
    const uint64_t now = SDL_GetTicksNS();
    if (level == p->rumble_level && (!level || now - p->rumble_refreshed < 100'000'000)) return;
    if (SDL_RumbleGamepad(p->pad, level, level, level ? 300 : 0)) {
        p->rumble_level = level;
        p->rumble_refreshed = now;
    }
}

bool Display::Impl::show(VkImage src, VkImageView view, uint32_t sw, uint32_t sh, float aspect, uint32_t lines, const uint8_t* rgba,
                         uint64_t source_revision) {
    Impl& d = *this;
    Submission& slot = d.submissions[d.next_submission];
    VkImage dst;
    VkImageView dst_view;
    VkExtent2D dst_size;
    uint32_t index = 0;
    if (d.window) {
        if (d.background || (SDL_GetWindowFlags(d.window) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED))) {
            d.counting = false;  // the gap across a hidden window isn't a frame interval
            if (!d.background) d.wait_hidden();
            return false;
        }
        if (d.need_rebuild || d.vsync_built != d.picture.vsync || d.low_latency_built != d.picture.low_latency || !d.swapchain) {
            if (!d.build_swapchain()) {
                d.wait_hidden();
                return false;
            }
        }
        const auto started = PresentClock::now();
        const auto deadline = started + d.present_budget;
        const auto record_wait = [&] {
            d.present_stats.wait_ms += std::chrono::duration<double, std::milli>(PresentClock::now() - started).count();
        };
        // Direct GPU frames can reuse the older slot. CPU uploads and
        // effects use shared storage, so wait for the latest submission.
        // Without present-wait, keep one submission in low-latency FIFO.
        const bool overlap = src && !d.picture.smaa && !d.picture.fsr &&
                             (!d.vsync_built || !d.low_latency_built || d.gpu.present_wait);
        const VkFence ready = overlap ? slot.done : d.latest_submission().done;
        const VkResult fence = vkWaitForFences(d.gpu.device, 1, &ready, VK_TRUE, remaining_ns(deadline));
        if (fence == VK_TIMEOUT) {
            record_wait();
            ++d.present_stats.gpu_timeouts;
            return false;
        }
        check(fence, "vkWaitForFences");
        if (d.gpu.present_wait && d.vsync_built && d.low_latency_built && d.waitable_id) {
            const VkResult w = vkWaitForPresentKHR(d.gpu.device, d.swapchain, d.waitable_id, remaining_ns(deadline));
            if (w == VK_TIMEOUT) {
                record_wait();
                ++d.present_stats.present_timeouts;
                return false;
            }
            if (w != VK_SUBOPTIMAL_KHR && !d.surface_ready(w, "vkWaitForPresentKHR")) {
                record_wait();
                return false;
            }
        }
        const VkResult r = vkAcquireNextImageKHR(d.gpu.device, d.swapchain, remaining_ns(deadline),
                                               slot.acquired, VK_NULL_HANDLE, &index);
        record_wait();
        if (r == VK_TIMEOUT || r == VK_NOT_READY) {
            ++d.present_stats.acquire_timeouts;
            return false;
        }
        if (r != VK_SUBOPTIMAL_KHR && !d.surface_ready(r, "vkAcquireNextImageKHR")) return false;
        dst = d.swap_images[index];
        dst_view = d.swap_views[index];
        dst_size = d.extent;
    } else {
        check(vkWaitForFences(d.gpu.device, 1, &d.latest_submission().done, VK_TRUE, UINT64_MAX), "vkWaitForFences");
        dst = d.target.image;
        dst_view = d.target.view;
        dst_size = {d.target.width, d.target.height};
    }
    if (rgba) {
        const VkDeviceSize bytes = VkDeviceSize{sw} * sh * 4;
        if (d.staging.size < bytes) {
            d.staging.destroy(d.gpu);
            d.staging = Buffer::host_visible(d.gpu, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        }
        if (d.frame.width != sw || d.frame.height != sh) {
            d.frame.destroy(d.gpu);
            d.frame = Image::create(d.gpu, sw, sh, kFrameFormat, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        }
        std::memcpy(d.staging.mapped, rgba, bytes);
        ++d.upload_revision;
        d.upload_aspect = aspect;
        d.upload_lines = lines;
    }
    // The source (through SMAA and FSR where they're on), through the sampler the settings ask
    // for; FSR's is the size it's shown at, sampled smoothly (the fence was waited for: no set
    // is in use).
    const FxSource source{src ? view : d.frame.view, src ? source_revision : d.upload_revision, sw, sh, !src};
    const Effects fx = d.prepare_fx(source, d.place(dst_size, aspect, lines).extent);
    VkDescriptorImageInfo ii{d.picture.smooth || d.picture.look == Look::crt || fx.use_fsr ? d.linear : d.nearest, fx.view,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    wr.dstSet = slot.set;
    wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    wr.pImageInfo = &ii;
    vkUpdateDescriptorSets(d.gpu.device, 1, &wr, 0, nullptr);

    check(vkResetFences(d.gpu.device, 1, &slot.done), "vkResetFences");
    check(vkResetCommandBuffer(slot.cmd, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(slot.cmd, &bi), "vkBeginCommandBuffer");
    d.record(slot, dst, dst_view, dst_size, d.window ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, aspect,
             lines, src, rgba != nullptr, fx);
    check(vkEndCommandBuffer(slot.cmd), "vkEndCommandBuffer");

    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = slot.cmd;
    VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    wait.semaphore = slot.acquired;
    wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    if (d.window) {
        signal.semaphore = d.rendered[index];
        signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        si.waitSemaphoreInfoCount = 1;
        si.pWaitSemaphoreInfos = &wait;
        si.signalSemaphoreInfoCount = 1;
        si.pSignalSemaphoreInfos = &signal;
    }
    check(vkQueueSubmit2(d.gpu.queue, 1, &si, slot.done), "vkQueueSubmit2");
    d.next_submission ^= 1u;
    d.present_stats.uploads += rgba != nullptr;
    d.present_stats.smaa_passes += fx.smaa ? 3u : 0u;
    d.present_stats.fsr_passes += uint32_t(fx.easu) + uint32_t(fx.rcas);
    if (d.window) {
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &d.rendered[index];
        pi.swapchainCount = 1;
        pi.pSwapchains = &d.swapchain;
        pi.pImageIndices = &index;
        const uint64_t id = ++d.present_id;
        VkPresentIdKHR pid{VK_STRUCTURE_TYPE_PRESENT_ID_KHR};
        pid.swapchainCount = 1;
        pid.pPresentIds = &id;
        if (d.gpu.present_wait) pi.pNext = &pid;
        const VkResult r = vkQueuePresentKHR(d.gpu.queue, &pi);
        if (r == VK_SUBOPTIMAL_KHR) d.need_rebuild = d.suboptimal_rebuilds++ < 3;
        else if (!d.surface_ready(r, "vkQueuePresentKHR")) return false;
        d.waitable_id = id;
        d.surfaces_lost = 0;
        ++d.present_stats.presents;
    }
    return true;
}

void Display::present(uint32_t width, uint32_t height, const uint8_t* rgba, float aspect, uint32_t lines) {
    Impl& d = *impl_;
    if (!rgba || !width || !height || width > d.gpu.properties.limits.maxImageDimension2D
        || height > d.gpu.properties.limits.maxImageDimension2D) return;
    if (d.show(VK_NULL_HANDLE, VK_NULL_HANDLE, width, height, aspect, lines, rgba)) d.count_new();
}

bool Display::present_image(VkImage image, VkImageView view, uint32_t width, uint32_t height, float aspect, uint32_t lines,
                            bool new_picture, uint64_t source_revision) {
    Impl& d = *impl_;
    if (!new_picture) d.counting = false;  // a paused menu isn't a frame time
    if (!d.show(image, view, width, height, aspect, lines, nullptr, source_revision)) return false;
    if (new_picture) d.count_new();
    return true;
}

Display::PresentStats Display::take_present_stats() {
    const PresentStats s = impl_->present_stats;
    impl_->present_stats = {};
    return s;
}
const FrameTimes& Display::frame_times() const { return impl_->times; }

void Display::present_again() {
    Impl& d = *impl_;
    d.counting = false;  // the pause isn't a frame time
    if (d.frame.image) {
        d.show(VK_NULL_HANDLE, VK_NULL_HANDLE, d.frame.width, d.frame.height, d.upload_aspect, d.upload_lines);
    } else {
        static const uint8_t black[4] = {0, 0, 0, 255};
        d.show(VK_NULL_HANDLE, VK_NULL_HANDLE, 1, 1, 16.0f / 9.0f, 0, black);
    }
}

Gpu& Display::gpu() { return impl_->gpu; }

std::vector<uint8_t> Display::read_back() {
    Impl& d = *impl_;
    if (d.window) die("read_back is for headless displays");
    const Impl::Submission& slot = d.latest_submission();
    check(vkWaitForFences(d.gpu.device, 1, &slot.done, VK_TRUE, UINT64_MAX), "vkWaitForFences");
    Buffer out = Buffer::host_visible(d.gpu, VkDeviceSize{d.target.width} * d.target.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    check(vkResetFences(d.gpu.device, 1, &slot.done), "vkResetFences");
    check(vkResetCommandBuffer(slot.cmd, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    check(vkBeginCommandBuffer(slot.cmd, &bi), "vkBeginCommandBuffer");
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {d.target.width, d.target.height, 1};
    vkCmdCopyImageToBuffer(slot.cmd, d.target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out.buffer, 1, &region);
    check(vkEndCommandBuffer(slot.cmd), "vkEndCommandBuffer");
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = slot.cmd;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    check(vkQueueSubmit2(d.gpu.queue, 1, &si, slot.done), "vkQueueSubmit2");
    check(vkWaitForFences(d.gpu.device, 1, &slot.done, VK_TRUE, UINT64_MAX), "vkWaitForFences");
    const auto* p = static_cast<const uint8_t*>(out.mapped);
    std::vector<uint8_t> pixels(p, p + out.size);
    out.destroy(d.gpu);
    return pixels;
}

const std::string& Display::device_name() const { return impl_->gpu.name; }

void Display::set_picture(const Picture& p) { impl_->picture = p; }
const Picture& Display::picture() const { return impl_->picture; }

#if defined(QILIN_IOS)
bool Display::fullscreen() const { return impl_->window != nullptr; }  // the whole screen, always
#else
bool Display::fullscreen() const { return impl_->window && (SDL_GetWindowFlags(impl_->window) & SDL_WINDOW_FULLSCREEN) != 0; }
#endif
// The fullscreen mode for even frames: the desktop's (borderless) when its
// refresh is a whole multiple of 60 Hz (or of 59.94) within 0.5%, or with
// variable refresh; else the highest mode at the same size that is, if any.
static const SDL_DisplayMode* even_mode(SDL_DisplayID id, const Picture& p, std::string& why) {
    const SDL_DisplayMode* desk = SDL_GetDesktopDisplayMode(id);
    if (!desk || p.variable_refresh || !p.match_refresh || !p.vsync) return nullptr;
    const auto even = [](const SDL_DisplayMode& m) {
        const double hz = m.refresh_rate_numerator && m.refresh_rate_denominator
                              ? double(m.refresh_rate_numerator) / double(m.refresh_rate_denominator) : double(m.refresh_rate);
        for (int k = 1; k <= 8; ++k)
            if (std::fabs(hz / k - 60.0) <= 0.3 || std::fabs(hz / k - 59.94) <= 0.3) return true;
        return false;
    };
    if (even(*desk)) return nullptr;
    int n = 0;
    SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(id, &n);
    const SDL_DisplayMode* best = nullptr;
    for (int i = 0; modes && i < n; ++i)
        if (modes[i]->w == desk->w && modes[i]->h == desk->h && even(*modes[i]) &&
            (!best || modes[i]->refresh_rate > best->refresh_rate))
            best = modes[i];
    char line[320];
    if (best)
        std::snprintf(line, sizeof line, "fullscreen at %dx%d %.2f Hz: the desktop's %.2f Hz isn't a multiple of 60 Hz (frames would be uneven)",
                      best->w, best->h, double(best->refresh_rate), double(desk->refresh_rate));
    else
        std::snprintf(line, sizeof line, "the desktop's %.2f Hz isn't a multiple of 60 Hz and the display has no mode at %dx%d that is: "
                      "frames are uneven (variable refresh, if the display has it, shows them evenly)",
                      double(desk->refresh_rate), desk->w, desk->h);
    why = line;
    static SDL_DisplayMode chosen;  // SDL keeps a pointer to the mode it's given only for the call
    if (best) chosen = *best;
    SDL_free(modes);
    return best ? &chosen : nullptr;
}

void Display::set_fullscreen(bool on) {
    if (!impl_->window) return;
#if defined(QILIN_IOS)
    return;  // the whole screen, always: no modes to choose
#endif
    fullscreen_on(on, SDL_GetDisplayForWindow(impl_->window));
}
// A mode is its display's: SDL takes the window to the display of the mode it's given.
// (From Billy Hatcher's host.)
void Display::fullscreen_on(bool on, uint32_t display) {
    std::string why;
    const SDL_DisplayMode* mode = on ? even_mode(display, impl_->picture, why) : nullptr;
    impl_->mode_note = why;
    // nullptr: borderless, at the desktop's mode. A refusal (no such mode
    // any more, a compositor's) leaves the window as it was: said, in the
    // log and under the menu's setting, rather than nothing happening.
    if (!SDL_SetWindowFullscreenMode(impl_->window, mode) || !SDL_SetWindowFullscreen(impl_->window, on)) {
        impl_->mode_note = std::string(on ? "Fullscreen" : "Leaving fullscreen") + " was refused: " + SDL_GetError();
        say("display: %s", impl_->mode_note.c_str());
    }
}
bool Display::take_fullscreen_changed() { return std::exchange(impl_->fullscreen_changed, false); }
const std::string& Display::mode_note() const { return impl_->mode_note; }

std::vector<std::string> Display::monitors() const {
    std::vector<std::string> out;
    if (!impl_->window) return out;
    int n = 0;
    if (SDL_DisplayID* ids = SDL_GetDisplays(&n)) {
        for (int i = 0; i < n; ++i)
            if (const char* name = SDL_GetDisplayName(ids[i])) out.push_back(name);
        SDL_free(ids);
    }
    return out;
}
void Display::move_to(const std::string& monitor) {
    SDL_Window* w = impl_->window;
    if (!w) return;
    const SDL_DisplayID id = display_named(monitor);
    const bool full = fullscreen();
    if (full) SDL_SetWindowFullscreen(w, false);
    const int at = int(SDL_WINDOWPOS_CENTERED_DISPLAY(id));
    std::string refused;
    if (!SDL_SetWindowPosition(w, at, at)) {
        refused = "The window couldn't be moved to " + (monitor.empty() ? std::string("the main display") : monitor) + ": " + SDL_GetError();
        say("display: %s", refused.c_str());
    }
    // (Not the mode chosen before: that is the old display's, and would take the window back there.)
    if (full) fullscreen_on(true, id);
    if (!refused.empty()) impl_->mode_note = refused;  // (shown under the menu's Display, as fullscreen's notes are)
}

void* Display::sdl_window() const { return impl_->window; }
VkFormat Display::swap_format() const { return impl_->window ? impl_->swap_format : VK_FORMAT_UNDEFINED; }
uint32_t Display::swap_image_count() const { return static_cast<uint32_t>(impl_->swap_images.size()); }
void Display::set_event_hook(std::function<bool(const void*)> hook) { impl_->hook = std::move(hook); }
void Display::set_overlay(std::function<void(VkCommandBuffer)> overlay) { impl_->overlay = std::move(overlay); }

}  // namespace qilin::host
