// Saves put onto a memory card from a .vms and .vmi, and from a .dci (card_import.hpp).
#include "card_import.hpp"

#include <cstdio>

using namespace dreamcast::card;

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL %s\n", what);
    ++g_failures;
}

std::vector<uint8_t> new_card() {
    std::vector<uint8_t> card(kCard);
    uint8_t* const root = &card[255 * kBlock];
    const uint16_t layout[] = {255, 0, 255, 254, 1, 253, 13, 0, 200, 31};
    for (size_t i = 0; i < std::size(layout); ++i) set_word(root + 0x40 + 2 * i, layout[i]);
    for (size_t b = 0; b < 256; ++b) set_word(&card[254 * kBlock + 2 * b], 0xFFFC);
    return card;
}
// What the card holds under this name, by its directory and table; empty: nothing.
std::vector<uint8_t> read(const std::vector<uint8_t>& card, std::string_view name) {
    std::vector<uint8_t> out;
    for (size_t i = 0; i < 13 * 16; ++i) {
        const uint8_t* const e = &card[(253 - i / 16) * kBlock + i % 16 * 32];
        if (e[0] == 0 || std::string_view(reinterpret_cast<const char*>(e) + 4, name.size()) != name) continue;
        for (unsigned b = word(e + 2); b != 0xFFFA && out.size() <= kCard; b = word(&card[254 * kBlock + 2 * b]))
            out.insert(out.end(), &card[b * kBlock], &card[b * kBlock] + kBlock);
        check(out.size() == word(e + 24) * kBlock, "as many blocks as its entry says");
    }
    return out;
}
std::vector<uint8_t> pattern(size_t blocks, uint8_t seed) {
    std::vector<uint8_t> out(blocks * kBlock);
    for (size_t i = 0; i < out.size(); ++i) out[i] = static_cast<uint8_t>(i * 7 + seed + i / 256);
    return out;
}
std::vector<uint8_t> vmi(std::string_view name, uint16_t kind) {
    std::vector<uint8_t> out(108);
    std::copy(name.begin(), name.end(), out.begin() + 0x58);
    set_word(&out[0x44], 2000), out[0x46] = 11, out[0x47] = 30, set_word(&out[0x64], kind);
    return out;
}
}  // namespace

int main() {
    std::vector<uint8_t> card = new_card();
    const auto first = pattern(18, 3), second = pattern(40, 99);
    const auto save = from_vms(first, vmi("MSR_SAVE_001", 0));
    check(save && save->name() == "MSR_SAVE_001" && save->entry[0] == 0x33 && save->entry[16] == 0x20 && save->entry[18] == 0x11, "a .vms and its .vmi are read");
    check(put(card, *save).empty() && read(card, "MSR_SAVE_001") == first, "a .vms goes onto the card");

    std::vector<uint8_t> dci(32 + second.size());
    dci[0] = 0x33;
    std::memcpy(&dci[4], "MSR_SAVE_001", 12);
    for (size_t i = 0; i < second.size(); ++i) dci[32 + (i ^ 3)] = second[i];
    const auto other = from_dci(dci);
    check(other && put(card, *other).empty() && read(card, "MSR_SAVE_001") == second, "a .dci takes the place of the save of its name");
    unsigned free = 0;
    for (unsigned b = 0; b < 200; ++b) free += word(&card[254 * kBlock + 2 * b]) == 0xFFFC;
    check(free == 160, "and the other's blocks are free again");

    {
        const auto more = from_vms(first, vmi("ANOTHER/ONE", 0));
        auto two = card;
        check(more && put(two, *more).empty(), "a second save");
        const auto out = dreamcast::card::saves(two);
        check(out.size() == 2, "both saves are found on the card");
        bool same = true;
        for (const auto& s : out) {
            const auto again = from_dci(dreamcast::card::to_dci(s));
            same = same && again && again->name() == s.name() && again->data == read(two, s.name());
        }
        check(same, "a save copied out reads back as it was");
        check(more && dreamcast::card::file_name(*more, 1) == "2-ANOTHER_ONE.dci", "its file has a name any system takes");
        const unsigned at = word(&two[253 * kBlock + 2]);
        set_word(&two[254 * kBlock + 2 * at], 0xFFFC);
        check(dreamcast::card::saves(two).size() == 1, "one with a broken chain is left out");
    }
    const auto before = card;
    const auto big = from_vms(pattern(161, 1), vmi("BIG", 0));
    check(big && !put(card, *big).empty() && card == before, "one too large is refused, the card as it was");
    const auto game = from_vms(first, vmi("GAME", 1));
    check(game && !put(card, *game).empty() && card == before, "a Visual Memory game is refused");
    check(!from_dci(pattern(1, 0)) && !from_vms(first, pattern(1, 0).size() ? std::vector<uint8_t>(40) : std::vector<uint8_t>{}), "damaged files are refused");
    std::vector<uint8_t> blank(kCard);
    check(!put(blank, *save).empty(), "a card that isn't formatted is left alone");
    if (!g_failures) std::puts("ok");
    return g_failures ? 1 : 0;
}
