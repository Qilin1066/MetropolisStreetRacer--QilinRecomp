#include "retro_achievements.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <future>
#include <limits>
#include <string_view>
#include <vector>

#include <imgui.h>
#include <rc_client.h>
#include <rhash/md5.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>

#include "clock.hpp"
#include "frame_rate.hpp"
#include "menu.hpp"
#include "menu_widgets.hpp"
#include "video.hpp"

namespace msr::ra {

std::string hash_disc(std::span<const uint8_t> ip, std::span<const uint8_t> boot) {
    // The Dreamcast rcheevos hash covers the IP.BIN header and the boot file it names.
    if (ip.size() < 256 || std::memcmp(ip.data(), "SEGA SEGAKATANA ", 16) != 0 ||
        boot.empty() || boot.size() > std::numeric_limits<int>::max())
        return {};
    md5_state_t state;
    md5_init(&state);
    md5_append(&state, ip.data(), 256);
    md5_append(&state, boot.data(), static_cast<int>(boot.size()));
    std::array<md5_byte_t, 16> digest{};
    md5_finish(&state, digest.data());
    const char digits[] = "0123456789abcdef";
    std::string hash;
    for (auto byte : digest) {
        hash += digits[byte >> 4];
        hash += digits[byte & 15];
    }
    return hash;
}

namespace ImGui = dreamcast::widgets;  // (each text shown is said in the menu's language)
namespace {

constexpr std::string_view kService = "https://retroachievements.org/";
constexpr wchar_t kAgent[] = L"QilinRecomp-MSR/" QILIN_VERSION L" (Windows)";

// Load the OS HTTPS implementation from System32 so the player kit needs no new link flags or DLLs.
struct Http {
    HMODULE module = LoadLibraryExW(L"winhttp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
#define MSR_HTTP(name) decltype(&::name) name = load<decltype(&::name)>(#name)
    MSR_HTTP(WinHttpOpen);
    MSR_HTTP(WinHttpSetTimeouts);
    MSR_HTTP(WinHttpConnect);
    MSR_HTTP(WinHttpOpenRequest);
    MSR_HTTP(WinHttpSetOption);
    MSR_HTTP(WinHttpSendRequest);
    MSR_HTTP(WinHttpReceiveResponse);
    MSR_HTTP(WinHttpQueryHeaders);
    MSR_HTTP(WinHttpReadData);
    MSR_HTTP(WinHttpCloseHandle);
#undef MSR_HTTP

    bool ok() const {
        return WinHttpOpen && WinHttpSetTimeouts && WinHttpConnect && WinHttpOpenRequest &&
            WinHttpSetOption && WinHttpSendRequest && WinHttpReceiveResponse && WinHttpQueryHeaders &&
            WinHttpReadData && WinHttpCloseHandle;
    }

private:
    template<class Function> Function load(const char* name) {
        const FARPROC proc = module ? GetProcAddress(module, name) : nullptr;
        static_assert(sizeof(Function) == sizeof(proc));
        Function function{};
        std::memcpy(&function, &proc, sizeof function);
        return function;
    }
};

struct Handle {
    HINTERNET handle;
    decltype(&::WinHttpCloseHandle) close;
    ~Handle() { if (handle) close(handle); }
};

struct Reply {
    std::string body;
    int status = RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR;
};

Reply request(std::string_view url, std::string& form, bool post) {
    static const Http api;
    if (!api.ok() || !url.starts_with(kService) || form.size() > 128 * 1024) return {};

    const auto route = url.substr(kService.size() - 1);
    const std::wstring path(route.begin(), route.end());
    const Handle session{api.WinHttpOpen(kAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0), api.WinHttpCloseHandle};
    if (!session.handle) return {};
    api.WinHttpSetTimeouts(session.handle, 5000, 5000, 5000, 10000);
    const Handle connection{api.WinHttpConnect(session.handle, L"retroachievements.org", INTERNET_DEFAULT_HTTPS_PORT, 0),
                            api.WinHttpCloseHandle};
    if (!connection.handle) return {};
    const Handle transfer{api.WinHttpOpenRequest(connection.handle, post ? L"POST" : L"GET", path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE), api.WinHttpCloseHandle};
    if (!transfer.handle) return {};
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!api.WinHttpSetOption(transfer.handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof redirects)) return {};
    const wchar_t* headers = post ? L"Content-Type: application/x-www-form-urlencoded\r\n" : WINHTTP_NO_ADDITIONAL_HEADERS;
    const DWORD length = static_cast<DWORD>(form.size());
    if (!api.WinHttpSendRequest(transfer.handle, headers, post ? static_cast<DWORD>(-1) : 0,
                                post ? form.data() : nullptr, length, length, 0)) return {};
    if (!api.WinHttpReceiveResponse(transfer.handle, nullptr)) return {};
    DWORD status = 0;
    DWORD size = sizeof status;
    if (!api.WinHttpQueryHeaders(transfer.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) return {};

    Reply reply;
    reply.status = static_cast<int>(status);
    std::array<char, 8192> block{};
    DWORD got = 0;
    do {
        if (!api.WinHttpReadData(transfer.handle, block.data(), static_cast<DWORD>(block.size()), &got) ||
            reply.body.size() + got > 8 * 1024 * 1024) return {};
        reply.body.append(block.data(), got);
    } while (got);
    return reply;
}

struct Pending {
    std::future<Reply> work;
    rc_client_server_callback_t callback;
    void* data;
};

struct Client {
    rc_client_t* sdk = nullptr;
    std::function<std::string()> identify_disc;
    std::string hash;
    std::span<const uint8_t> ram;
    std::vector<Pending> pending;
    std::array<char, 80> user{};
    std::array<char, 256> password{};
    std::string message;
    bool connecting = false;
};

Client g_client;

uint32_t read_ram(uint32_t address, uint8_t* buffer, uint32_t count, rc_client_t*) {
    if (address >= g_client.ram.size()) return 0;
    count = static_cast<uint32_t>(std::min<size_t>(count, g_client.ram.size() - address));
    std::memcpy(buffer, g_client.ram.data() + address, count);
    return count;
}

void send(const rc_api_request_t* api, rc_client_server_callback_t callback, void* data, rc_client_t*) {
    try {
        g_client.pending.push_back({
            std::async(std::launch::async, [url = std::string(api->url), post = api->post_data != nullptr,
                                           body = std::string(api->post_data ? api->post_data : "")]() mutable {
                Reply reply = request(url, body, post);
                SecureZeroMemory(body.data(), body.size());
                return reply;
            }),
            callback, data
        });
    } catch (...) {
        const rc_api_server_response_t error{nullptr, 0, RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR};
        callback(&error, data);
    }
}

void pump() {
    for (size_t i = 0; i < g_client.pending.size();) {
        if (g_client.pending[i].work.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            ++i;
            continue;
        }
        Pending entry = std::move(g_client.pending[i]);
        g_client.pending.erase(g_client.pending.begin() + static_cast<ptrdiff_t>(i));
        Reply reply;
        try { reply = entry.work.get(); } catch (...) {}
        const rc_api_server_response_t result{reply.body.data(), reply.body.size(), reply.status};
        entry.callback(&result, entry.data);
    }
}

void on_event(const rc_client_event_t* event, rc_client_t*) {
    switch (event->type) {
    case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
        if (event->achievement) dreamcast::video::notify(std::string("Achievement unlocked: ") + event->achievement->title);
        break;
    // What went wrong with the server is said where the player is, the game, as well as on the
    // tab: only the tab said it, so an unlock lost to a dropped connection went unnoticed.
    case RC_CLIENT_EVENT_SERVER_ERROR: {
        const char* why = event->server_error && event->server_error->error_message ? event->server_error->error_message : nullptr;
        g_client.message = std::string("RetroAchievements could not complete a server request") + (why ? std::string(": ") + why : ".");
        dreamcast::video::notify(g_client.message);
        break;
    }
    case RC_CLIENT_EVENT_DISCONNECTED:
        g_client.message = "RetroAchievements: no connection; unlocks are kept and sent when it's back.";
        dreamcast::video::notify(g_client.message);
        break;
    case RC_CLIENT_EVENT_RECONNECTED:
        g_client.message = "RetroAchievements: connected again; every unlock has been sent.";
        dreamcast::video::notify(g_client.message);
        break;
    case RC_CLIENT_EVENT_GAME_COMPLETED: dreamcast::video::notify("Every achievement of the set earned."); break;
    default: break;
    }
}

void loaded(int result, const char*, rc_client_t*, void*) {
    g_client.connecting = false;
    g_client.message = result == RC_OK ? "Casual achievements are active." :
        "Could not load achievements for this disc. Check the supported disc and your connection.";
}

void signed_in(int result, const char*, rc_client_t* sdk, void*) {
    if (result == RC_OK) {
        rc_client_begin_load_game(sdk, g_client.hash.c_str(), loaded, nullptr);
    } else {
        g_client.connecting = false;
        g_client.message = "Could not sign in. Check your username, password and connection.";
    }
}

// The sets are written for the console, which they sample once a vertical blank (Flycast's 60 a
// second): their hit counts and deltas count blanks. The port's blanks follow a race's chosen
// frame rate (144 a second, or every millisecond unlimited), which ran every timed condition 2.4
// to 16 times too fast, and read RAM with the cars shown between their physics steps (their
// velocities in the port's units). So: at the game's own rate, once for each console blank of
// guest time; drawn faster, after each of the game's steps, on its own values (frame_rate.hpp).
void console_blank() {
    if (g_client.sdk) rc_client_do_frame(g_client.sdk);
}

void blank() {
    pump();
    if (!g_client.sdk) return;
    static uint64_t next = 0;
    const uint64_t now = dreamcast::guest_ns();
    if (msr::drawn_faster()) {
        // The frames come from the game's steps (console_blank); a race paused between them still
        // needs the periodic work (retries of unlocks, the session's pings).
        rc_client_idle(g_client.sdk);
        next = now;
        return;
    }
    const auto period = static_cast<uint64_t>(1e9 / msr::console_refresh());
    if (now + period < next) next = now;  // guest time started again (a restart)
    if (now + period / 4 < next) return;  // (a blank taken a little early still counts)
    // At most one a call: a stall (the menu, a hitch) isn't caught up blank by blank.
    next = std::max(next + period, now - std::min(now, period));
    console_blank();
}

void page() {
    pump();
    // The game is paused while the menu is open, so no frame runs: the periodic work (retries of
    // pending unlocks, the session's pings) goes on here, as rc_client asks of a paused game.
    if (g_client.sdk) rc_client_idle(g_client.sdk);
    ImGui::TextUnformatted("RetroAchievements (Casual mode)");
    if (g_client.identify_disc) {
        g_client.hash = g_client.identify_disc();
        g_client.identify_disc = {};
    }
    if (g_client.hash.empty()) {
        ImGui::TextWrapped("This disc's RetroAchievements hash could not be calculated.");
        return;
    }
    if (const auto* account = g_client.sdk ? rc_client_get_user_info(g_client.sdk) : nullptr) {
        ImGui::Text("Signed in as %s", account->display_name);
        if (ImGui::Button("Sign out")) {
            rc_client_logout(g_client.sdk);
            g_client.connecting = false;
            g_client.message.clear();
        }
        if (rc_client_is_game_loaded(g_client.sdk) && ImGui::CollapsingHeader("Achievements")) {
            auto* list = rc_client_create_achievement_list(g_client.sdk, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE,
                                                          RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);
            if (list) {
                for (uint32_t i = 0; i < list->num_buckets; ++i) {
                    const auto& bucket = list->buckets[i];
                    ImGui::SeparatorText(bucket.label);
                    for (uint32_t j = 0; j < bucket.num_achievements; ++j) {
                        const auto& achievement = *bucket.achievements[j];
                        ::ImGui::TextWrapped("%s", achievement.title);  // (the set's own words, as they are)
                        ::ImGui::TextWrapped("%s", achievement.description);
                    }
                }
                rc_client_destroy_achievement_list(list);
            }
        }
    } else {
        ImGui::TextWrapped("Signing in connects to RetroAchievements to load and record your achievements for this session.");
        ImGui::BeginDisabled(g_client.connecting);
        ImGui::InputText("Username", g_client.user.data(), g_client.user.size());
        ImGui::InputText("Password", g_client.password.data(), g_client.password.size(),
                         ImGuiInputTextFlags_Password | ImGuiInputTextFlags_NoUndoRedo);
        ImGui::BeginDisabled(!g_client.user[0] || !g_client.password[0]);
        if (ImGui::Button("Sign in")) {
            if (!g_client.sdk) {
                g_client.sdk = rc_client_create(read_ram, send);
                if (g_client.sdk) {
                    rc_client_set_hardcore_enabled(g_client.sdk, 0);
                    rc_client_set_event_handler(g_client.sdk, on_event);
                }
            }
            if (g_client.sdk) {
                g_client.connecting = true;
                g_client.message = "Connecting to RetroAchievements...";
                rc_client_begin_login_with_password(g_client.sdk, g_client.user.data(), g_client.password.data(), signed_in, nullptr);
            }
            SecureZeroMemory(g_client.password.data(), g_client.password.size());
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
    }
    if (!g_client.message.empty()) ImGui::TextWrapped("%s", g_client.message.c_str());
}
}

void register_game(std::function<std::string()> identify_disc, std::span<const uint8_t> ram) {
    g_client.identify_disc = std::move(identify_disc);
    g_client.ram = ram;
    dreamcast::Menu::set_extra_tab("RetroAchievements", page);
    dreamcast::video::on_gameplay_blank(blank);
    msr::on_console_blank(console_blank);
}

}
