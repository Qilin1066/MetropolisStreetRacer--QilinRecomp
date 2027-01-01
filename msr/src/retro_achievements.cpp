#include "retro_achievements.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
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
#include <wincrypt.h>

#include "clock.hpp"
#include "frame_rate.hpp"
#include "menu.hpp"
#include "menu_widgets.hpp"
#include "qilin/host/file_store.hpp"
#include "qilin/host/paths.hpp"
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

// The sign-in kept between starts, where the player asks for it: the account's name and the service's
// token (never the password), readable by this Windows account alone (the system's data protection).
struct Vault {
    HMODULE module = LoadLibraryExW(L"crypt32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    decltype(&::CryptProtectData) protect = load<decltype(&::CryptProtectData)>("CryptProtectData");
    decltype(&::CryptUnprotectData) unprotect = load<decltype(&::CryptUnprotectData)>("CryptUnprotectData");

    // `in` sealed, or opened; empty where that can't be.
    std::string turn(bool seal, std::string& in) const {
        if (!protect || !unprotect || in.empty()) return {};
        DATA_BLOB from{static_cast<DWORD>(in.size()), reinterpret_cast<BYTE*>(in.data())}, to{};
        const BOOL done = seal ? protect(&from, L"RetroAchievements", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &to)
                               : unprotect(&from, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &to);
        if (!done) return {};
        std::string out(reinterpret_cast<const char*>(to.pbData), to.cbData);
        SecureZeroMemory(to.pbData, to.cbData);
        LocalFree(to.pbData);
        return out;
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
const Vault& vault() {
    static const Vault one;
    return one;
}
std::filesystem::path sign_in_file() { return qilin::host::user_folder() / "retroachievements.bin"; }

struct Handle {
    HINTERNET handle;
    decltype(&::WinHttpCloseHandle) close;
    ~Handle() { if (handle) close(handle); }
};

struct Reply {
    std::string body;
    int status = RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR;
};

#if defined(QILIN_ACHIEVEMENTS_TEST)
Reply request(std::string_view url, std::string& form, bool post);  // the test's own server
#else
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
#endif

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
    bool remember = false;  // keep the sign-in for the next start
    bool kept = false;      // one is kept (the file)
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
        if (event->achievement) {
            const auto& won = *event->achievement;
            dreamcast::video::notify(std::string("Achievement unlocked: ") + won.title + " (" + std::to_string(won.points) + ")");
        }
        break;
    // A challenge the set follows (an unlock that a mistake takes away), and a count that went on.
    case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_SHOW:
        if (event->achievement) dreamcast::video::notify(std::string("Challenge under way: ") + event->achievement->title);
        break;
    case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW:
        if (event->achievement)
            dreamcast::video::notify(std::string("Progress: ") + event->achievement->title + " (" + event->achievement->measured_progress + ")");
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

void loaded(int result, const char*, rc_client_t* sdk, void*) {
    g_client.connecting = false;
    g_client.message = result == RC_OK ? "Casual achievements are active." :
        "Could not load achievements for this disc. Check the supported disc and your connection.";
    if (result != RC_OK) {
        dreamcast::video::notify(g_client.message);
        return;
    }
    // Said in the game too, where a kept sign-in connects by itself: how far the player is.
    rc_client_user_game_summary_t sum{};
    rc_client_get_user_game_summary(sdk, &sum);
    char text[96];
    std::snprintf(text, sizeof text, "RetroAchievements: %u of %u achievements unlocked", sum.num_unlocked_achievements, sum.num_core_achievements);
    dreamcast::video::notify(text);
}

void load_set() {
    g_client.connecting = true;
    g_client.message = "Connecting to RetroAchievements...";
    rc_client_begin_load_game(g_client.sdk, g_client.hash.c_str(), loaded, nullptr);
}

void forget_sign_in() {
    std::error_code ignored;
    std::filesystem::remove(sign_in_file(), ignored);
    g_client.kept = false;
}

void keep_sign_in(const rc_client_user_t& user) {
    std::string plain = std::string(user.username) + "\n" + user.token;
    const std::string sealed = vault().turn(true, plain);
    SecureZeroMemory(plain.data(), plain.size());
    g_client.kept = !sealed.empty() && qilin::host::atomic_write(sign_in_file(), sealed);
    if (!g_client.kept) dreamcast::video::notify("The sign-in couldn't be kept for the next start.");
}

// (`kept` is not null for a sign-in an earlier start kept.)
void signed_in(int result, const char*, rc_client_t* sdk, void* kept) {
    if (result == RC_OK) {
        const auto* user = rc_client_get_user_info(sdk);
        if (!kept && g_client.remember && user) keep_sign_in(*user);
        load_set();
        return;
    }
    g_client.connecting = false;
    // What is wrong, where the service says it: not "check everything".
    const bool refused = result == RC_INVALID_CREDENTIALS || result == RC_EXPIRED_TOKEN;
    if (result == RC_NO_RESPONSE) g_client.message = "RetroAchievements can't be reached. Check your connection.";
    else if (!refused) g_client.message = "Could not sign in. Check your username, password and connection.";
    else if (!kept) g_client.message = "The username or the password is wrong.";
    else {
        g_client.message = "RetroAchievements no longer takes the kept sign-in: sign in again.";
        forget_sign_in();
    }
    if (kept) dreamcast::video::notify(g_client.message);
}

bool make_client();
void sign_in_again() {
    std::string sealed;
    if (!qilin::host::read_file(sign_in_file(), sealed, nullptr, 64 * 1024)) return;
    g_client.kept = g_client.remember = true;
    std::string plain = vault().turn(false, sealed);
    const size_t end = plain.find('\n');
    if (end == std::string::npos || end == 0 || end + 1 == plain.size()) return forget_sign_in();  // (another computer's or account's)
    if (make_client()) {
        g_client.connecting = true;
        g_client.message = "Connecting to RetroAchievements...";
        static int kept = 1;
        rc_client_begin_login_with_token(g_client.sdk, plain.substr(0, end).c_str(), plain.c_str() + end + 1, signed_in, &kept);
    }
    SecureZeroMemory(plain.data(), plain.size());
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

void identify() {
    if (!g_client.identify_disc) return;
    g_client.hash = g_client.identify_disc();
    g_client.identify_disc = {};
}

void blank() {
    // A sign-in the player had kept: once the game runs.
    static bool looked = false;
    if (!looked) {
        looked = true;
        std::error_code none;
        if (std::filesystem::exists(sign_in_file(), none)) {
            identify();
            if (!g_client.hash.empty()) sign_in_again();
        }
    }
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

bool make_client() {
    if (g_client.sdk) return true;
    g_client.sdk = rc_client_create(read_ram, send);
    if (!g_client.sdk) return false;
    rc_client_set_hardcore_enabled(g_client.sdk, 0);
    rc_client_set_event_handler(g_client.sdk, on_event);
    return true;
}

void page() {
    pump();
    // The game is paused while the menu is open, so no frame runs: the periodic work (retries of
    // pending unlocks, the session's pings) goes on here, as rc_client asks of a paused game.
    if (g_client.sdk) rc_client_idle(g_client.sdk);
    ImGui::TextUnformatted("RetroAchievements (Casual mode)");
    identify();
    if (g_client.hash.empty()) {
        ImGui::TextWrapped("This disc's RetroAchievements hash could not be calculated.");
        return;
    }
    if (const auto* account = g_client.sdk ? rc_client_get_user_info(g_client.sdk) : nullptr) {
        ImGui::Text("Signed in as %s", account->display_name);
        if (ImGui::Button("Sign out")) {
            rc_client_logout(g_client.sdk);
            forget_sign_in();
            g_client.connecting = false;
            g_client.message.clear();
        }
        if (g_client.kept) ImGui::TextWrapped("The sign-in is kept on this computer until you sign out.");
        const bool ready = rc_client_is_game_loaded(g_client.sdk) != 0;
        // (The set didn't come: signing out and in again was the only other try.)
        if (!ready && !g_client.connecting && ImGui::Button("Try again")) load_set();
        if (ready) {
            rc_client_user_game_summary_t sum{};
            rc_client_get_user_game_summary(g_client.sdk, &sum);
            ImGui::Text("%u of %u achievements, %u of %u points", sum.num_unlocked_achievements, sum.num_core_achievements,
                        sum.points_unlocked, sum.points_core);
        }
        if (ready && ImGui::CollapsingHeader("Achievements")) {
            auto* list = rc_client_create_achievement_list(g_client.sdk, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE,
                                                          RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);
            if (list) {
                for (uint32_t i = 0; i < list->num_buckets; ++i) {
                    const auto& bucket = list->buckets[i];
                    ImGui::SeparatorText(bucket.label);
                    for (uint32_t j = 0; j < bucket.num_achievements; ++j) {
                        const auto& achievement = *bucket.achievements[j];
                        // (The set's own words, as they are; its points; how far a counted one is.)
                        ::ImGui::TextWrapped("%s (%u)", achievement.title, achievement.points);
                        ::ImGui::TextWrapped("%s", achievement.description);
                        if (!achievement.unlocked && achievement.measured_progress[0])
                            ::ImGui::ProgressBar(achievement.measured_percent / 100.0f, ImVec2(-1, 0), achievement.measured_progress);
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
        ImGui::Checkbox("Stay signed in on this computer", &g_client.remember);
        ImGui::BeginDisabled(!g_client.user[0] || !g_client.password[0]);
        if (ImGui::Button("Sign in")) {
            if (make_client()) {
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
