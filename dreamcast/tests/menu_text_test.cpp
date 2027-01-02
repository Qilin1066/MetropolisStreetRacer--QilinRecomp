// The settings menu's words in five languages (menu_text.hpp): every phrase the code shows has a line in
// menu_phrases.inc, its places match, the menu's font has its letters, and what a phone's width leaves
// room for. A failure names the phrase. Run with the source folder (dreamcast/src), then the source of a
// page only this game has. (dreamcast_menu_layout_test draws the pages.)
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>

#include "menu_text.hpp"
#include "menu_widgets.hpp"
#if __has_include("../../tools/player-kit/launcher/launcher_text.hpp")
#include "../../tools/player-kit/launcher/launcher_text.hpp"
#define HAS_LAUNCHER_TEXT 1
#endif

namespace {
using dreamcast::text::kLanguages;
using dreamcast::text::kPhrases;
using dreamcast::text::Language;
constexpr dreamcast::text::Phrase kOfGames[] = {
#include "menu_phrases_games.inc"
};
int g_failures = 0;
void fail(const std::string& what) {
    std::printf("FAIL %s\n", what.c_str());
    ++g_failures;
}
void check(bool ok, const char* what) {
    if (!ok) fail(what);
}

// A source's texts: each literal, those put together from pieces whole, with the line it begins on, the
// code before it, and whether only a desktop build has it.
struct Literal {
    std::string text, before;
    std::size_t line = 0;
    bool desktop = false;
};
std::vector<Literal> literals(const std::string& code) {
    std::vector<Literal> out;
    std::vector<std::pair<bool, bool>> conditions;  // of each #if around: its branch is the desktop's; its #else is
    std::string since;  // the code since the last literal, comments left out
    std::size_t line = 1;
    bool line_start = true;
    for (std::size_t i = 0; i < code.size();) {
        const char c = code[i];
        if (c == '\n') {
            ++line, line_start = true, ++i;
            since += ' ';
        } else if (line_start && c == '#') {
            const std::size_t end = std::min(code.find('\n', i), code.size());
            const std::string directive = code.substr(i, end - i);
            if (directive.starts_with("#if")) {
                const bool desktop = directive.find("!defined(QILIN_MENU_HANDHELD)") != std::string::npos || directive.find("_WIN32") != std::string::npos;
                conditions.emplace_back(desktop, directive.find(" defined(QILIN_MENU_HANDHELD)") != std::string::npos);
            } else if (directive.starts_with("#else") && !conditions.empty()) {
                conditions.back().first = conditions.back().second;
            } else if (directive.starts_with("#endif") && !conditions.empty()) {
                conditions.pop_back();
            }
            i = end;
        } else if (code.compare(i, 2, "//") == 0) {
            i = std::min(code.find('\n', i), code.size());
        } else if (c == '\'' ) {
            i += code[i + 1] == '\\' ? 4 : 3;
            since += "' '", line_start = false;
        } else if (c == '"') {
            std::string text;
            for (++i; i < code.size() && code[i] != '"'; ++i) {
                if (code[i] != '\\') {
                    text += code[i];
                    continue;
                }
                ++i;
                text += code[i] == 'n' ? '\n' : code[i];
            }
            ++i, line_start = false;
            if (!out.empty() && since.find_first_not_of(' ') == std::string::npos) {
                out.back().text += text;
            } else {
                Literal found{std::move(text), since, line, false};
                for (const auto& [desktop, otherwise] : conditions) found.desktop = found.desktop || desktop;
                out.push_back(std::move(found));
            }
            since.clear();
        } else {
            if (c != ' ' && c != '\t') line_start = false;
            since += c, ++i;
        }
    }
    return out;
}
std::string source(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), {});
    std::erase(text, '\r');
    if (text.empty()) fail("can't read " + path.string());
    return text;
}

// printf's places as the table has them: "Player %u" is "Player {0}", "100%%" is "100%".
std::string with_places(std::string_view format) {
    std::string out;
    int place = 0;
    for (std::size_t i = 0; i < format.size(); ++i) {
        if (format[i] != '%') {
            out += format[i];
        } else if (i + 1 < format.size() && format[i + 1] == '%') {
            out += '%', ++i;
        } else {
            const std::size_t end = format.find_first_of("cdfgsuxX", i);
            if (end == std::string_view::npos) return std::string(format);
            out += "{" + std::to_string(place++) + "}", i = end;
        }
    }
    return out;
}
std::multiset<std::string> places(std::string_view text) {
    std::multiset<std::string> out;
    for (std::size_t at = dreamcast::text::next_place(text, 0); at != std::string_view::npos; at = dreamcast::text::next_place(text, at + 3))
        out.insert(std::string(text.substr(at, 3)));
    return out;
}
// Whether every line and sentence of a message has a phrase.
bool covered(std::string_view text) {
    while (text.starts_with(' ') || text.starts_with('\n')) text.remove_prefix(1);
    if (text.empty() || dreamcast::text::translate_one(Language::German, text, 0)) return true;
    for (const std::string_view end : {std::string_view("\n"), std::string_view(". ")})
        if (const std::size_t at = text.find(end); at != std::string_view::npos)
            return covered(text.substr(0, at + (end == "\n" ? 0 : 1))) && covered(text.substr(at + end.size()));
    return false;
}
// Whether a text has a word to translate, its places and a widget's name (##) left out.
bool has_words(std::string_view text) {
    int run = 0;
    text = text.substr(0, text.find("##"));
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        run = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ? run + 1 : 0;
        if (run == 2) return true;
    }
    return false;
}

void test_table() {
    std::set<std::string_view> seen;
    ImFont* font = ImGui::GetFont();
    for (const dreamcast::text::Phrase& phrase : kPhrases) {
        if (!seen.insert(phrase.english).second) fail(std::string("twice in menu_phrases.inc: ") + phrase.english);
        for (std::size_t i = 0; i < phrase.other.size(); ++i) {
            const std::string where = std::string(kLanguages[i + 1].name) + ": " + phrase.english;
            const std::string_view words = phrase.other[i] ? phrase.other[i] : "";
            if (words.empty()) {
                fail("no translation, " + where);
                continue;
            }
            const auto kinds = [](std::string_view text) { return places(with_places(text)); };
            // (A slider's format keeps its %d, everything else has numbered places.)
            const bool format = std::string_view(phrase.english).find("%d") != std::string_view::npos;
            if (format ? kinds(words) != kinds(phrase.english) : places(words) != places(phrase.english)) fail("its places don't match, " + where);
            for (const char* at = words.data(); at < words.data() + words.size();) {
                unsigned letter = static_cast<unsigned char>(*at++);
                if (letter >= 0xC0) {
                    int more = letter >= 0xF0 ? 3 : letter >= 0xE0 ? 2 : 1;
                    letter &= 0x3Fu >> more;
                    for (; more && at < words.data() + words.size(); --more) letter = letter << 6 | (static_cast<unsigned char>(*at++) & 0x3Fu);
                }
                if (!font->IsGlyphInFont(static_cast<ImWchar>(letter))) fail("the menu's font has no U+" + std::to_string(letter) + " (decimal), " + where);
            }
        }
    }
    for (const auto& language : kLanguages)
        for (const char* at = language.name; *at; ++at)
            if (static_cast<unsigned char>(*at) > 0xC3) fail(std::string("a language's name beyond Latin-1: ") + language.name);
}

// The launcher's own words for the same thing (its table is another; "{N}" and "{T}" are its own places).
void test_as_the_launcher() {
#if defined(HAS_LAUNCHER_TEXT)
    std::size_t same = 0;
    for (const dreamcast::text::Phrase& phrase : kPhrases)
        for (const qilin::launcher::LauncherPhrase& theirs : qilin::launcher::kLauncherPhrases) {
            if (std::string_view(phrase.english) != theirs.english) continue;
            ++same;
            for (std::size_t i = 0; i < phrase.other.size(); ++i)
                if (std::string_view(phrase.other[i]) != theirs.other[i])
                    fail(std::string("the launcher says \"") + theirs.other[i] + "\", " + kLanguages[i + 1].name + ": " + phrase.english);
        }
    check(same >= 3, "the launcher's phrases are compared");
#endif
}

void test_code(const std::filesystem::path& folder, const std::vector<std::filesystem::path>& pages) {
    // What of menu.cpp's texts nobody reads on screen: files' names and endings, ImGui's names of tables, a
    // report's text file (it stays English).
    const std::set<std::string_view> unseen = {
        "?", "Toy Commander 2026-12-22 18-04-05.png", "unknown time", "%Y-%m-%d %H-%M-%S", "screenshots", ".png", " QilinRecomp ", "computer: ", " threads, ",
        " MB of memory\n", "graphics device: ", "driver: ", "Vulkan layers of other programs: ", "none", "internal resolution: ",
        "settings changed from the defaults: ", "frame times: %.1f fps (%.2f ms), 1%% low %.1f, 0.1%% low %.1f, worst %.1f ms over %u frames\n",
        "file://", "captures", ".tar", "frames captured: ", " (capture ended when the game closed)\n", " (capture ended while settings paused the game)\n",
        " (the game stopped drawing before capture completed)\n", "frames shown so far: ", "log.txt", "/log.txt", ".log", "/frame_", "game log unavailable\n",
        "/info.txt", "pages", "bindings", "%.1f fps  %.2f ms", "START", "x\n", ".ini", "export-saves", "memory_card_a1.bin", "/", "%%%02X", "Vsync",
        // (put together with a name: the whole is in the table)
        "The settings couldn't be saved to ", ": the changes last only until the game closes", " moved here from ", "Screenshot: ", "Saves copied to ", "The saves couldn't be copied to ",
        "The screenshot couldn't be written: ", "The folder couldn't be opened: ", ". It is ", "Captured for a report: ", "The capture couldn't be written to ",
        " - settings (the game is paused)", "Quit ", "? Progress since the game last saved is lost.", ", and the keyboard", "It couldn't be copied: ",
        " QilinRecomp %s: a static recompilation, the game's own code compiled for this computer.",
        " QilinRecomp %s: a static recompilation, the game's own code compiled for this device."};
    std::size_t shown = 0;
    std::string all;  // every text of the sources whose messages are in the table
    for (const char* name : {"menu.cpp", "pad_words.hpp", "video.cpp", "settings.cpp", "renderer.cpp", "save_history.cpp", "held_back.hpp", "battery_notice.hpp", "program.cpp"})
        for (const Literal& each : literals(source(folder / name))) all += with_places(each.text) + "\n";
    for (const Literal& each : literals(source(folder / "menu.cpp"))) {
        if (each.before.ends_with("log(") || each.before.ends_with("#include ") || unseen.contains(each.text)) continue;
        if (!has_words(with_places(each.text))) continue;
        ++shown;
        const std::string_view text = std::string_view(each.text).substr(0, each.text.find("##"));
        if (!covered(text) && !covered(with_places(text)))
            fail("no phrase in menu_phrases.inc for menu.cpp line " + std::to_string(each.line) + ": " + with_places(text));
    }
    check(shown > 130, "menu.cpp's texts are found");
    std::size_t notices = 0;
    for (const Literal& each : literals(source(folder / "video.cpp"))) {
        if (!each.before.ends_with("notify(") && !each.before.ends_with("pause_note(") && !each.before.ends_with("open_for(")) continue;
        ++notices;
        if (!covered(each.text)) fail("no phrase in menu_phrases.inc for video.cpp line " + std::to_string(each.line) + ": " + each.text);
    }
    check(notices >= 5, "video.cpp's notices are found");
    for (const char* const why : {"Paused: another app is in front. Touch the picture to go on.", "Paused: another window is in front."})
        check(covered(why), "why the game stands still is said in every language");
    // A game's own page.
    std::string own;
    for (const std::filesystem::path& page : pages) {
        std::size_t texts = 0;
        for (const Literal& each : literals(source(page))) {
            own += with_places(each.text) + "\n";
            const std::string_view before = each.before;
            const bool said = std::ranges::any_of(std::vector<const char*>{"notify(", "notify(std::string(", "message = ", "message = std::string(", "RC_OK ? ", ": "},
                                                  [&](const char* end) { return before.ends_with(end); }) ||
                              (before.ends_with("(") && before.find("ImGui::") != std::string_view::npos);
            if (!said || !has_words(with_places(each.text))) continue;
            ++texts;
            if (!covered(with_places(each.text)) && !covered(with_places(each.text) + ".") && !covered(with_places(each.text) + "x"))
                fail("no phrase in menu_phrases_games.inc for " + page.filename().string() + " line " + std::to_string(each.line) + ": " + with_places(each.text));
        }
        check(texts > 5, "the page's texts are found");
    }
    if (!pages.empty())
        for (const dreamcast::text::Phrase& phrase : kOfGames) {
            const std::string_view english = phrase.english;
            const std::string_view words = english.substr(0, english.find('{'));
            // (The states of an achievement are the library's words; a sentence may be put together with its dot.)
            if (words.ends_with("ocked") || words == "Unsupported") continue;
            if (own.find(words.substr(0, words.size() - 2)) == std::string::npos) fail(std::string("in menu_phrases_games.inc but not in the page: ") + phrase.english);
        }
    // What the controls are called.
    for (const char* label : {"D-pad up", "D-pad down", "D-pad left", "D-pad right", "Stick up", "Stick down", "Stick left", "Stick right", "L trigger", "R trigger",
                              "Pad Up", "Pad Down", "Pad Left", "Pad Right", "Pad paddle P1", "Pad touchpad", "Mouse"}) {
        if (all.find(label) == std::string::npos) fail(std::string("no longer a control's name: ") + label);
        if (!covered(label)) fail(std::string("no phrase in menu_phrases.inc for the control ") + label);
    }
    // A phrase the code no longer says: the longest piece between its places. (The aspect ratio's notes are
    // the games' own, given by their CMakeLists.txt.)
    for (const dreamcast::text::Phrase& phrase : kPhrases) {
        const std::string_view english = phrase.english;
        if (std::ranges::any_of(kOfGames, [&](const auto& game) { return english == game.english; })) continue;
        std::string_view longest;
        for (std::size_t from = 0; from <= english.size();) {
            const std::size_t at = dreamcast::text::next_place(english, from);
            const std::string_view piece = english.substr(from, at == std::string_view::npos ? at : at - from);
            if (piece.size() > longest.size()) longest = piece;
            if (at == std::string_view::npos) break;
            from = at + 3;
        }
        // (A message made from pieces has them apart in the source: 14 letters in a row are enough.)
        bool said = all.find(longest) != std::string::npos;
        for (std::size_t from = 0; !said && from + 14 <= longest.size(); ++from) said = all.find(longest.substr(from, 14)) != std::string::npos;
        if (!said && english.find("HUD") == std::string_view::npos)
            fail(std::string("in menu_phrases.inc but no longer in the code: ") + phrase.english);
    }
}

// Whole messages as they are shown.
void test_messages() {
    const auto german = [](std::string_view text) { return dreamcast::text::translate(Language::German, text); };
    const auto is = [](const std::string& got, const char* want) {
        if (got != want) fail("\"" + got + "\" should be \"" + want + "\"");
    };
    using dreamcast::text::language_of;
    check(language_of("de_AT") == Language::German && language_of("es-419") == Language::Spanish && !language_of("ja") && !language_of("den"), "language_of");
    check(dreamcast::text::translate(Language::English, "Close") == "Close", "English is left as it is");
    // (ImGui shows a label up to its first ##.)
    check(dreamcast::widgets::named("#").starts_with("# ##"), "a key called # has its name on its button");
    is(german("Port A: the keyboard (and the first controller to press a button)"), "Anschluss A: die Tastatur (und der erste Controller, der eine Taste dr\xC3\xBC" "ckt)");
    is(german("Port A: Xbox Controller, and the keyboard"), "Anschluss A: Xbox Controller und die Tastatur");
    is(german("Pad A moved here from L trigger."), "Pad A wurde von \"Linke Schultertaste\" hierher verschoben.");
    is(german("Memory card / 2026-12-26 10:00:00 (1 of 2)"), "Speicherkarte / 2026-12-26 10:00:00 (1 von 2)");
    is(german("Quit Toy Commander? Progress since the game last saved is lost."),
       "Toy Commander beenden? Was seit dem letzten Speichern des Spiels geschah, geht verloren.");
}

// The widgets' labels at a phone's width and at 1280x960, as the menu draws them: broken in lines
// (menu_widgets.hpp), so what can fail is a word wider than its place, or a label of too many lines.
void test_widths(const std::filesystem::path& folder) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const std::vector<Literal> texts = literals(source(folder / "menu.cpp"));
    std::size_t measured = 0;
    for (const float width : {640.0f, 1280.0f}) {
        const float room = width - 2 * st.WindowPadding.x - st.ScrollbarSize;
        const float tick = ImGui::GetFrameHeight() + st.ItemInnerSpacing.x, button = 2 * st.FramePadding.x;
        for (std::size_t i = 0; i < kLanguages.size(); ++i) {
            dreamcast::text::g_language = static_cast<Language>(i);
            const auto fits = [&](const std::string& label, float place, std::size_t most_lines) {
                const std::string whole = dreamcast::widgets::named(label.c_str(), place);
                const std::string words = whole.substr(0, whole.find("###"));
                ++measured;
                if (std::size_t(std::count(words.begin(), words.end(), '\n')) >= most_lines || ImGui::CalcTextSize(words.c_str()).x > place)
                    fail("too wide at " + std::to_string(int(width)) + " (" + std::to_string(int(ImGui::CalcTextSize(words.c_str()).x)) + " of " +
                         std::to_string(int(place)) + ", in lines), " + kLanguages[i].name + ": " + words);
            };
            for (const Literal& each : texts) {
                if (width < 1000 && each.desktop) continue;
                const auto in = [&](const char* call) { return each.before.ends_with(std::string("ImGui::") + call + "("); };
                if (in("Checkbox") || in("RadioButton")) fits(each.text, room - tick, 2);
                else if (in("Button") || each.before.ends_with("if (button(")) fits(each.text, room - button, 2);
                else if (in("SliderInt") || in("SliderFloat") || in("BeginCombo") || in("Combo") || in("InputText"))
                    fits(each.text, room - room * 0.45f - st.ItemInnerSpacing.x, 3);
            }
            // The tabs and the two buttons at the top.
            const auto w = [](const char* words) { return dreamcast::widgets::CalcTextSize(words).x; };
            const float tabs = w("Controls") + w("Display") + w("Game") + w("Graphics") + 8 * st.FramePadding.x + 3 * st.ItemInnerSpacing.x;
            const float top = w("Close (Esc)") + w("Quit the game") + 4 * st.FramePadding.x + st.ItemSpacing.x;
            for (const auto& [what, needs] : {std::pair{"the tabs", tabs}, std::pair{"Close and Quit", top}})
                if (needs > room) fail(std::string("too wide at ") + std::to_string(int(width)) + " (" + std::to_string(int(needs)) + " of " + std::to_string(int(room)) + "), " + kLanguages[i].name + ": " + what);
        }
    }
    dreamcast::text::g_language = Language::English;
    check(measured > 200, "menu.cpp's widgets are found");
}

// The names on the player's controller stand in for an Xbox 360 pad's (pad_words.hpp).
void test_button_names() {
    namespace say = dreamcast::text;
    static constexpr say::ButtonWords kPad{"Create + Options", {"Cross", nullptr, nullptr, nullptr}};
    const Language before = say::g_language.exchange(Language::English);
    say::g_buttons = &kPad;
    check(say::say("(controller: Back + Start)") == "(controller: Create + Options)", "a controller's own Back and Start");
    check(say::say("Pad A") == "Pad Cross" && say::say("Pad B") == "Pad B" && say::say("Pad Back") == "Pad Back", "a controller's own letters");
    say::g_language = Language::German;
    check(say::say("Pad A") == "Pad Kreuz", "a controller's own letters in German");
    say::g_buttons = nullptr;
    check(say::say("Back + Start") == "Back + Start", "an Xbox 360 pad's names");
    say::g_language = before;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: dreamcast_menu_text_test <dreamcast/src> [a game's own page's source...]\n");
        return 2;
    }
    // The menu's font and style as Menu's scale_style has them, with nothing drawn.
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr, io.LogFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.DisplaySize = ImVec2(640, 360);
    ImGuiStyle style;
    style.ScaleAllSizes(1.25f);
    style.FontScaleMain = 1.25f;
    ImGui::GetStyle() = style;
    ImGui::NewFrame();
    const std::filesystem::path folder = argv[1];
    test_table();
    test_as_the_launcher();
    test_code(folder, {argv + 2, argv + argc});
    test_messages();
    test_button_names();
    test_widths(folder);
    ImGui::EndFrame();
    ImGui::DestroyContext();
    std::printf("%s: %zu phrases\n", g_failures ? "FAILED" : "ok", std::size(kPhrases));
    return g_failures ? 1 : 0;
}
