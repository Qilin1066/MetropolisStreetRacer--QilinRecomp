// Dear ImGui's functions that show words, for menu.cpp: the words translated (menu_text.hpp), and a
// label too long for its place broken in lines. As the launcher's launcher_widgets.hpp. A widget keeps
// its English label as its ImGui name, so a change of language leaves an open list open.
#pragma once

#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "menu_text.hpp"

namespace dreamcast::widgets {

using namespace ::ImGui;

// `label`'s words translated, in lines no wider than `room` (0: as they are), and its English for its name.
inline std::string named(const char* label, float room = 0.0f) {
    const std::string_view all(label);
    const std::string_view shown = all.substr(0, all.find("##"));
    if (shown.empty()) return std::string(all);
    std::string words = text::say(shown);
    std::size_t line = 0;
    for (std::size_t at = words.find(' '); room > 0.0f && at != std::string::npos; at = words.find(' ', at + 1)) {
        const std::size_t next = words.find(' ', at + 1), end = next == std::string::npos ? words.size() : next;
        // (Each space the text up to the next one doesn't fit after becomes a line's end.)
        if (at > line && ::ImGui::CalcTextSize(words.c_str() + line, words.c_str() + end).x > room) words[at] = '\n', line = at + 1;
    }
    if (words.ends_with('#')) words += ' ';  // (a key called #: ImGui would take its # for the first of the ### and show nothing)
    return words + "###" + label;
}
inline float room_for_label(float before) { return ::ImGui::GetContentRegionAvail().x - before; }
inline float tick_room() { return room_for_label(::ImGui::GetFrameHeight() + ::ImGui::GetStyle().ItemInnerSpacing.x); }
inline float button_room() { return room_for_label(2 * ::ImGui::GetStyle().FramePadding.x); }
// (A list's, a slider's or a field's label, to its right.)
inline float beside_room() { return room_for_label(::ImGui::CalcItemWidth() + ::ImGui::GetStyle().ItemInnerSpacing.x); }

inline ImVec2 CalcTextSize(const char* words) { return ::ImGui::CalcTextSize(text::say(words).c_str()); }

inline std::string formatted(const char* format, va_list args) {
    va_list again;
    va_copy(again, args);
    const int size = std::vsnprintf(nullptr, 0, format, again);
    va_end(again);
    if (size <= 0) return {};
    std::string out(static_cast<std::size_t>(size) + 1, '\0');
    std::vsnprintf(out.data(), out.size(), format, args);
    out.resize(static_cast<std::size_t>(size));
    return text::say(out);
}
inline void TextUnformatted(const char* words) { ::ImGui::TextUnformatted(text::say(words).c_str()); }
inline void Text(const char* format, ...) IM_FMTARGS(1);
inline void Text(const char* format, ...) {
    va_list args;
    va_start(args, format);
    const std::string words = formatted(format, args);
    va_end(args);
    ::ImGui::TextUnformatted(words.c_str());
}
inline void TextDisabled(const char* format, ...) IM_FMTARGS(1);
inline void TextDisabled(const char* format, ...) {
    va_list args;
    va_start(args, format);
    const std::string words = formatted(format, args);
    va_end(args);
    ::ImGui::TextDisabled("%s", words.c_str());
}
inline void TextWrapped(const char* format, ...) IM_FMTARGS(1);
inline void TextWrapped(const char* format, ...) {
    va_list args;
    va_start(args, format);
    const std::string words = formatted(format, args);
    va_end(args);
    ::ImGui::TextWrapped("%s", words.c_str());
}
inline void TextColored(const ImVec4& colour, const char* format, ...) IM_FMTARGS(2);
inline void TextColored(const ImVec4& colour, const char* format, ...) {
    va_list args;
    va_start(args, format);
    const std::string words = formatted(format, args);
    va_end(args);
    ::ImGui::TextColored(colour, "%s", words.c_str());
}
inline void SeparatorText(const char* words) { ::ImGui::SeparatorText(text::say(words).c_str()); }

inline bool Button(const char* label) { return ::ImGui::Button(named(label, button_room()).c_str()); }
// (Dear ImGui cuts a small button's words at the button's foot, and with them the tails of g, j and p:
// here they are drawn over it whole, a little higher.)
inline bool SmallButton(const char* label) {
    const std::string name = named(label);
    ::ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(0, 0, 0, 0));
    const bool pressed = ::ImGui::SmallButton(name.c_str());
    ::ImGui::PopStyleColor();
    const ImVec2 at = ::ImGui::GetItemRectMin();
    ::ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + ::ImGui::GetStyle().FramePadding.x, at.y - static_cast<float>(static_cast<int>(::ImGui::GetFontSize() / 8))),
                                          ::ImGui::GetColorU32(ImGuiCol_Text), name.c_str(), name.c_str() + name.find("##"));
    return pressed;
}
inline bool Checkbox(const char* label, bool* on) { return ::ImGui::Checkbox(named(label, tick_room()).c_str(), on); }
inline bool RadioButton(const char* label, bool on) { return ::ImGui::RadioButton(named(label, tick_room()).c_str(), on); }
inline bool RadioButton(const char* label, int* value, int mine) { return ::ImGui::RadioButton(named(label, tick_room()).c_str(), value, mine); }
inline bool Selectable(const char* label, bool selected = false) { return ::ImGui::Selectable(named(label).c_str(), selected); }
inline bool SliderInt(const char* label, int* value, int least, int most, const char* format = "%d", ImGuiSliderFlags flags = 0) {
    return ::ImGui::SliderInt(named(label, beside_room()).c_str(), value, least, most, text::say(format).c_str(), flags);
}
inline bool SliderFloat(const char* label, float* value, float least, float most, const char* format = "%.3f", ImGuiSliderFlags flags = 0) {
    return ::ImGui::SliderFloat(named(label, beside_room()).c_str(), value, least, most, text::say(format).c_str(), flags);
}
inline bool InputText(const char* label, char* typed, std::size_t size) {
    return ::ImGui::InputText(named(label, beside_room()).c_str(), typed, size);
}
inline bool BeginCombo(const char* label, const char* shown) {
    return ::ImGui::BeginCombo(named(label, beside_room()).c_str(), text::say(shown).c_str());
}
inline bool Combo(const char* label, int* value, const char* const* items, int count) {
    std::vector<std::string> words;
    std::vector<const char*> list;
    for (int i = 0; i < count; ++i) words.push_back(text::say(items[i]));
    for (const std::string& each : words) list.push_back(each.c_str());
    return ::ImGui::Combo(named(label, beside_room()).c_str(), value, list.data(), count);
}
inline bool BeginTabItem(const char* label, bool* open = nullptr, ImGuiTabItemFlags flags = 0) { return ::ImGui::BeginTabItem(named(label).c_str(), open, flags); }
inline bool TreeNode(const char* label) { return ::ImGui::TreeNode(named(label).c_str()); }
inline bool TreeNode(const char* name, const char* format, ...) IM_FMTARGS(2);
inline bool TreeNode(const char* name, const char* format, ...) {
    va_list args;
    va_start(args, format);
    const std::string words = formatted(format, args);
    va_end(args);
    return ::ImGui::TreeNode(name, "%s", words.c_str());
}
inline void OpenPopup(const char* name) { ::ImGui::OpenPopup(named(name).c_str()); }
inline bool BeginPopupModal(const char* name, bool* open, ImGuiWindowFlags flags) { return ::ImGui::BeginPopupModal(named(name).c_str(), open, flags); }
inline void TableSetupColumn(const char* label, ImGuiTableColumnFlags flags = 0, float width = 0.0f) {
    ::ImGui::TableSetupColumn(text::say(label).c_str(), flags, width);
}

}  // namespace dreamcast::widgets
