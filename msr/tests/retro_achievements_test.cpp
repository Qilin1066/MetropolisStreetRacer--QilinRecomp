// The achievements' page and its words against a server of the test's own, with the real client library and the real
// data protection: nothing goes out, and the sign-in lies in a folder of the test's.
#define QILIN_ACHIEVEMENTS_TEST
#include "../src/retro_achievements.cpp"

#include <mutex>
#include <thread>

namespace {
std::vector<std::string> g_said;     // the notices in the game
std::vector<std::string> g_asked;    // the requests, by name
enum class Server { gone, refuses, expired, no_set, well } g_server = Server::gone;
std::filesystem::path g_folder;
std::mutex g_mutex;
}  // namespace

// What of the port the page uses.
namespace dreamcast {
void Menu::set_extra_tab(const char*, void (*)()) {}
uint64_t guest_ns() { return 0; }
namespace video {
void on_gameplay_blank(void (*)()) {}
void notify(const std::string& message) { g_said.push_back(message); }
}  // namespace video
}  // namespace dreamcast
namespace msr {
void on_console_blank(void (*)()) {}
bool drawn_faster() { return false; }
double console_refresh() { return 60; }
}  // namespace msr
namespace qilin::host {
std::filesystem::path user_folder() { return g_folder; }
}  // namespace qilin::host

namespace msr::ra {
namespace {
Reply request(std::string_view url, std::string& form, bool) {
    const std::lock_guard held(g_mutex);
    const std::string all = std::string(url) + "?" + form;
    const auto asks = [&](std::string_view what) { return all.find("r=" + std::string(what)) != std::string::npos; };
    const std::string name = asks("login2") ? (all.find("&t=") != std::string::npos ? "token" : "password") : asks("achievementsets") ? "set" : asks("startsession") ? "session" : "other";
    g_asked.push_back(name);
    if (g_server == Server::gone) return {};
    if (name == "password" || name == "token") {
        if (g_server == Server::refuses) return {R"({"Success":false,"Error":"Invalid","Status":401,"Code":"invalid_credentials"})", 401};
        if (g_server == Server::expired) return {R"({"Success":false,"Error":"Expired","Status":401,"Code":"expired_token"})", 403};
        return {R"({"Success":true,"User":"Racer","Token":"ApiToken","Score":1,"SoftcoreScore":2,"Messages":0,"Permissions":1,"AccountType":"Registered"})", 200};
    }
    if (name == "set") {
        if (g_server == Server::no_set) return {};
        return {R"({"Success":true,"GameId":1234,"Title":"Game","ConsoleId":40,"ImageIconUrl":"","RichPresenceGameId":1234,"RichPresencePatch":"","Sets":[{)"
                R"("AchievementSetId":1,"GameId":1234,"Title":null,"Type":"core","ImageIconUrl":"","Achievements":[)"
                R"({"ID":1,"Title":"First","Description":"One","Flags":3,"Points":5,"MemAddr":"0xH0001=3","Author":"A","BadgeName":"1","Created":1,"Modified":1},)"
                R"({"ID":2,"Title":"Counted","Description":"Two","Flags":3,"Points":10,"MemAddr":"M:0xH0006>=6","Author":"A","BadgeName":"2","Created":1,"Modified":1},)"
                R"({"ID":3,"Title":"Clean lap","Description":"Three","Flags":3,"Points":25,"MemAddr":"T:0xH0007=7_0xH0008=1","Author":"A","BadgeName":"3","Created":1,"Modified":1}],)"
                R"("Leaderboards":[]}]})", 200};
    }
    if (name == "session") return {R"({"Success":true,"Unlocks":[],"HardcoreUnlocks":[]})", 200};
    return {R"({"Success":true})", 200};
}

int g_failures = 0;
void check(bool good, const char* what) {
    if (!good) std::printf("FAIL %s (the page says \"%s\")\n", what, g_client.message.c_str()), ++g_failures;
}
bool said(std::string_view what) {
    for (const std::string& line : g_said)
        if (line.find(what) != std::string::npos) return true;
    return false;
}

// The page drawn, nowhere: its texts, as they go to the clipboard's log.
std::string drawn(const char* press = nullptr) {
    std::string words;
    for (int frame = 0; frame < 3; ++frame) {
        ImGuiIO& io = ::ImGui::GetIO();
        io.DisplaySize = ImVec2(1280, 2000), io.DeltaTime = 1.0f / 60;
        ::ImGui::NewFrame();
        ::ImGui::SetNextWindowSize(ImVec2(900, 1900));
        ::ImGui::Begin("Page");
        if (press && frame == 0) ::ImGui::ActivateItemByID(::ImGui::GetCurrentWindow()->GetID(dreamcast::widgets::named(press).c_str()));
        if (frame == 2) ::ImGui::LogToClipboard();
        page();
        if (frame == 2) ::ImGui::LogFinish();
        ::ImGui::End();
        ::ImGui::Render();
        for (ImTextureData* t : *::ImGui::GetDrawData()->Textures)
            if (t->Status != ImTextureStatus_OK) t->SetTexID(ImTextureID(1)), t->SetStatus(ImTextureStatus_OK);
    }
    if (const char* text = ::ImGui::GetClipboardText()) words = text;
    return words;
}

// Until every request is answered and nothing is under way.
void settle() {
    for (int i = 0; i < 500 && (g_client.connecting || !g_client.pending.empty()); ++i) {
        pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}
void sign_in(const char* password) {
    std::snprintf(g_client.user.data(), g_client.user.size(), "racer");
    std::snprintf(g_client.password.data(), g_client.password.size(), "%s", password);
    (void)drawn("Sign in");
    check(g_client.password[0] == 0, "the password stays in memory after it was used");
    settle();
}
// As a new start of the program: nothing known but the file.
void start_again() {
    if (g_client.sdk) rc_client_destroy(g_client.sdk);
    g_client.sdk = nullptr, g_client.message.clear(), g_client.kept = g_client.remember = g_client.connecting = false;
    g_said.clear();
}

int run() {
    std::array<uint8_t, 32> ram{};
    g_client.hash = "0123456789abcdef0123456789abcdef", g_client.ram = ram;

    g_server = Server::gone;
    sign_in("secret");
    check(g_client.message == "RetroAchievements can't be reached. Check your connection.", "no connection isn't told from a wrong password");
    g_server = Server::refuses;
    sign_in("wrong");
    check(g_client.message == "The username or the password is wrong.", "a wrong password isn't said");
    check(drawn().find("The username or the password is wrong.") != std::string::npos, "the page doesn't show what went wrong");

    // Signed in, not to be kept; the set doesn't come, and comes at the second try.
    g_server = Server::no_set;
    sign_in("right");
    check(!std::filesystem::exists(sign_in_file()), "the sign-in was kept without being asked to");
    check(drawn().find("Try again") != std::string::npos, "no second try for a set that didn't come");
    g_server = Server::well;
    const auto sets = [] { return std::count(g_asked.begin(), g_asked.end(), "set"); };
    const auto before = sets();
    (void)drawn("Try again");
    settle();
    check(sets() > before && rc_client_is_game_loaded(g_client.sdk), "Try again doesn't load the set");
    std::string words = drawn();
    check(words.find("Try again") == std::string::npos, "Try again is offered with the set there");
    check(words.find("0 of 3 achievements, 0 of 40 points") != std::string::npos, "the count and the points aren't on the page");
    check(said("RetroAchievements: 0 of 3 achievements unlocked"), "the count isn't said in the game");

    // In the game: a count that goes on, a challenge under way, an unlock.
    console_blank();
    ram[6] = 2, console_blank(), console_blank();
    check(said("Progress: Counted (2/6)"), "a count that went on isn't said");
    ram[8] = 1, console_blank(), console_blank();
    check(said("Challenge under way: Clean lap"), "a challenge isn't said");
    ram[1] = 3, console_blank(), console_blank();
    check(said("Achievement unlocked: First (5)"), "an unlock isn't said with its points");
    settle();
    words = drawn("Achievements");
    words = drawn();
    check(words.find("1 of 3 achievements, 5 of 40 points") != std::string::npos, "the page doesn't count the unlock");
    check(words.find("Counted (10)") != std::string::npos, "an achievement's points aren't in the list");
    check(words.find("2/6") != std::string::npos, "a counted achievement has no bar");

    // Kept, when asked to: for the next start, sealed.
    start_again();
    g_client.remember = true;
    sign_in("right");
    std::string sealed;
    check(g_client.kept && qilin::host::read_file(sign_in_file(), sealed, nullptr, 64 * 1024), "the sign-in isn't kept");
    check(sealed.find("ApiToken") == std::string::npos && sealed.find("Racer") == std::string::npos, "the kept sign-in can be read");
    start_again(), g_asked.clear();
    sign_in_again(), settle();
    check(g_client.kept && rc_client_is_game_loaded(g_client.sdk), "the next start doesn't sign in by itself");
    check(!g_asked.empty() && g_asked.front() == "token", "the next start asks by something else than the token");
    // No connection: kept for a better day. No longer taken: forgotten, and said in the game.
    start_again(), g_server = Server::gone;
    sign_in_again(), settle();
    check(std::filesystem::exists(sign_in_file()) && said("can't be reached"), "a start without a connection loses the sign-in");
    start_again(), g_server = Server::expired;
    sign_in_again(), settle();
    check(!std::filesystem::exists(sign_in_file()) && said("no longer takes the kept sign-in"), "a sign-in the service no longer takes is kept");
    // Somebody else's file, and signing out.
    check(qilin::host::atomic_write(sign_in_file(), std::string("nonsense")), "the test's file");
    start_again(), sign_in_again();
    check(!std::filesystem::exists(sign_in_file()) && !g_client.sdk, "a file that can't be opened stays");
    start_again(), g_server = Server::well, g_client.remember = true;
    sign_in("right");
    check(std::filesystem::exists(sign_in_file()), "the sign-in isn't kept the second time");
    (void)drawn("Sign out");
    check(!std::filesystem::exists(sign_in_file()) && !rc_client_get_user_info(g_client.sdk), "signing out leaves the sign-in kept");
    start_again();
    return g_failures;
}
}  // namespace
}  // namespace msr::ra

int main() {
    g_folder = std::filesystem::current_path() / "retro_achievements_test_folder";
    std::error_code ignored;
    std::filesystem::remove_all(g_folder, ignored);
    std::filesystem::create_directories(g_folder);
    IMGUI_CHECKVERSION();
    ::ImGui::CreateContext();
    ImGuiIO& io = ::ImGui::GetIO();
    io.IniFilename = nullptr, io.LogFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    static std::string clipboard;  // (never the computer's)
    ::ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { clipboard = text; };
    ::ImGui::GetPlatformIO().Platform_GetClipboardTextFn = [](ImGuiContext*) { return clipboard.c_str(); };
    const int failures = msr::ra::run();
    ::ImGui::DestroyContext();
    std::filesystem::remove_all(g_folder, ignored);
    std::printf("%s\n", failures ? "the achievements: failed" : "ok");
    return failures != 0;
}
