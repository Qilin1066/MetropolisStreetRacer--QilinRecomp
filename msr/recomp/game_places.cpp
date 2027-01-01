// The places found by their shape (game_places.hpp): the frame-rate setters, and an unchecked
// build's launcher and settings queries. The known build's row in known_builds.cpp is checked
// against these (msr/src/game_tests.inc).
//
// Runtime code: no std::format.
#include "game_places.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <initializer_list>

#include "signatures.hpp"

namespace msr {

namespace {

// A program's halfwords and words at guest addresses: 0 outside it.
struct Program {
    std::span<const uint8_t> bytes;
    uint32_t base;
    bool has(uint32_t a, uint32_t n) const { return a >= base && a - base <= bytes.size() && n <= bytes.size() - (a - base); }
    uint16_t u16(uint32_t a) const {
        if (!has(a, 2)) return 0;
        const uint8_t* p = bytes.data() + (a - base);
        return static_cast<uint16_t>(p[0] | p[1] << 8);
    }
    uint32_t u32(uint32_t a) const {
        if (!has(a, 4)) return 0;
        const uint8_t* p = bytes.data() + (a - base);
        return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    }
    // mov.l @(disp,PC),Rn's literal's address.
    static uint32_t literal(uint32_t pc, uint16_t w) { return ((pc & ~3u) + 4u) + (w & 0xFFu) * 4u; }
};

// What a setter does, worked out from its instructions with no state but its own: each register
// a known number (a literal, an immediate) or not; each float register a known 1 or 2, a float
// loaded from a known address, that divided by a known number, or not.
struct Setter {
    uint32_t blanks = 0, blanks_at = 0;          // the word stored: its value and address
    uint32_t refresh = 0, rate_at = 0;           // the float read, and where the quotient is stored
    bool ok = false;
};

Setter run_setter(const Program& p, uint32_t entry) {
    struct Reg {
        bool known = false;
        uint32_t v = 0;
    };
    struct FReg {
        enum Kind { Unknown, Constant, Loaded, Quotient } kind = Unknown;
        float constant = 0;
        uint32_t from = 0;  // Loaded, Quotient: the float's address
        float divisor = 0;  // Quotient
    };
    std::array<Reg, 16> r{};
    std::array<FReg, 16> fr{};
    Setter s;
    unsigned stores = 0, float_stores = 0;
    bool rts = false;  // seen: the next instruction (its delay slot) is the last
    for (uint32_t pc = entry, k = 0; k < 16; pc += 2, ++k) {
        if (!p.has(pc, 2)) return {};
        const uint16_t w = p.u16(pc);
        const unsigned n = (w >> 8) & 15u, m = (w >> 4) & 15u;
        if ((w & 0xF000u) == 0xD000u) {  // mov.l @(disp,PC),Rn
            const uint32_t at = Program::literal(pc, w);
            if (!p.has(at, 4)) return {};
            r[n] = {true, p.u32(at)};
        } else if ((w & 0xF000u) == 0xE000u) {  // mov #imm,Rn
            r[n] = {true, static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(w & 0xFFu)))};
        } else if ((w & 0xF000u) == 0x7000u) {  // add #imm,Rn
            if (r[n].known) r[n].v += static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(w & 0xFFu)));
        } else if ((w & 0xF00Fu) == 0x2002u) {  // mov.l Rm,@Rn
            if (!r[n].known || !r[m].known) return {};
            s.blanks = r[m].v, s.blanks_at = r[n].v;
            ++stores;
        } else if ((w & 0xF0FFu) == 0xF09Du) {  // fldi1 FRn
            fr[n] = {FReg::Constant, 1.0f};
        } else if ((w & 0xF00Fu) == 0xF000u) {  // fadd FRm,FRn
            if (fr[n].kind != FReg::Constant || fr[m].kind != FReg::Constant) return {};
            fr[n].constant += fr[m].constant;
        } else if ((w & 0xF00Fu) == 0xF006u) {  // fmov.s @(R0,Rm),FRn
            if (!r[0].known || !r[m].known) return {};
            fr[n] = {FReg::Loaded, 0, r[0].v + r[m].v};
        } else if ((w & 0xF00Fu) == 0xF003u) {  // fdiv FRm,FRn
            if (fr[n].kind != FReg::Loaded || fr[m].kind != FReg::Constant) return {};
            fr[n] = {FReg::Quotient, 0, fr[n].from, fr[m].constant};
        } else if ((w & 0xF00Fu) == 0xF007u) {  // fmov.s FRm,@(R0,Rn)
            if (!r[0].known || !r[n].known || fr[m].kind != FReg::Quotient) return {};
            s.refresh = fr[m].from, s.rate_at = r[0].v + r[n].v;
            // Pictures a second = the refresh over the blanks stored: the same number.
            if (fr[m].divisor != static_cast<float>(s.blanks)) return {};
            ++float_stores;
        } else if (w == 0x000Bu && !rts) {  // rts
            rts = true;
            continue;
        } else {
            return {};  // anything else: not a setter's shape
        }
        if (rts) break;  // the delay slot done
    }
    if (!rts || stores != 1 || float_stores != 1) return {};
    if (s.blanks != 1 && s.blanks != 2) return {};
    s.ok = true;
    return s;
}

}  // namespace

std::optional<FrameRatePlaces> find_frame_rate(std::span<const uint8_t> program, uint32_t base) {
    const Program p{program, base};
    FrameRatePlaces found;
    unsigned ones = 0, twos = 0;
    for (uint32_t pc = base; p.has(pc, 2); pc += 2) {
        // Cheap test first: a setter starts with a literal load, an fldi1 or a mov #imm.
        const uint16_t w = p.u16(pc);
        if ((w & 0xF000u) != 0xD000u && (w & 0xF0FFu) != 0xF09Du && (w & 0xF000u) != 0xE000u) continue;
        const Setter s = run_setter(p, pc);
        if (!s.ok) continue;
        if (ones + twos && (s.blanks_at != found.blanks_per_picture || s.rate_at != found.pictures_per_second || s.refresh != found.refresh))
            return std::nullopt;  // two setters that disagree: not the shape thought
        found.blanks_per_picture = s.blanks_at, found.pictures_per_second = s.rate_at, found.refresh = s.refresh;
        if (s.blanks == 1) found.every_blank = pc, ++ones;
        else found.every_second_blank = pc, ++twos;
    }
    if (ones != 1 || twos != 1) return std::nullopt;
    return found;
}

std::vector<uint32_t> find_frame_steps(std::span<const uint8_t> program, uint32_t base, uint32_t pictures_per_second) {
    const Program p{program, base};
    std::vector<uint32_t> steps;
    for (uint32_t pc = base; p.has(pc, 2); pc += 2) {
        const uint16_t w = p.u16(pc);
        if ((w & 0xF000u) != 0xD000u) continue;
        const uint32_t at = Program::literal(pc, w);
        if (!p.has(at, 4) || p.u32(at) != pictures_per_second) continue;
        // mov.l #pictures_per_second,Rn; then fmov.s @Rn,FRa; fdiv FRx,FRa; fdiv FRa,FRb; ftrc FRb,FPUL.
        const unsigned rn = (w >> 8) & 15u;
        enum { Load, Divide, Into, Trunc } want = Load;
        unsigned fa = 0, fb = 0;
        for (uint32_t q = pc + 2, k = 0; k < 24 && p.has(q, 2); q += 2, ++k) {
            const uint16_t v = p.u16(q);
            const unsigned n = (v >> 8) & 15u, m = (v >> 4) & 15u;
            if (want == Load && (v & 0xF00Fu) == 0xF008u && m == rn) fa = n, want = Divide;
            else if (want == Divide && (v & 0xF00Fu) == 0xF003u && n == fa && m != fa) want = Into;
            else if (want == Into && (v & 0xF00Fu) == 0xF003u && m == fa && n != fa) fb = n, want = Trunc;
            else if (want == Trunc && (v & 0xF0FFu) == 0xF03Du && n == fb) {
                steps.push_back(q);
                break;
            } else if (v == 0x000Bu) {
                break;  // rts: the function ends first
            }
        }
    }
    return steps;
}

namespace {

// How a function uses the words its literals name (mov.l @(disp,PC),Rn): the next instruction
// that reads Rn, before anything else writes it, within a few instructions.
enum class Use { None, StoreByte, LoadByte, LoadWord, StoreWord, Call };
struct LiteralUse {
    uint32_t value;
    Use use;
};

// The instructions' classes that write Rn (bits 8-11) and so end what a literal load put there.
bool writes_rn(uint16_t w) {
    switch (w >> 12) {
        case 0x3: case 0x6: case 0x7: case 0x9: case 0xD: case 0xE: return true;
        default: return false;
    }
}

std::vector<LiteralUse> literal_uses(const Program& p, uint32_t from, uint32_t to) {
    std::vector<LiteralUse> out;
    for (uint32_t pc = from; pc < to && p.has(pc, 2); pc += 2) {
        const uint16_t w = p.u16(pc);
        if ((w & 0xF000u) != 0xD000u) continue;
        const uint32_t at = Program::literal(pc, w);
        if (!p.has(at, 4)) continue;
        const unsigned rn = (w >> 8) & 15u;
        Use use = Use::None;
        for (uint32_t q = pc + 2, k = 0; k < 8 && q < to && p.has(q, 2); q += 2, ++k) {
            const uint16_t v = p.u16(q);
            const unsigned n = (v >> 8) & 15u, m = (v >> 4) & 15u;
            if ((v & 0xF00Fu) == 0x2000u && n == rn) use = Use::StoreByte;       // mov.b Rm,@Rn
            else if ((v & 0xF00Fu) == 0x2002u && n == rn) use = Use::StoreWord;  // mov.l Rm,@Rn
            else if ((v & 0xF00Fu) == 0x6000u && m == rn) use = Use::LoadByte;   // mov.b @Rm,Rn
            else if ((v & 0xF00Fu) == 0x6002u && m == rn) use = Use::LoadWord;   // mov.l @Rm,Rn
            else if ((v & 0xF0FFu) == 0x400Bu && n == rn) use = Use::Call;       // jsr @Rn
            else if (writes_rn(v) && n == rn) break;
            if (use != Use::None) break;
        }
        out.push_back({p.u32(at), use});
    }
    return out;
}

bool has_use(const std::vector<LiteralUse>& uses, uint32_t value, Use use) {
    return std::ranges::any_of(uses, [&](const LiteralUse& u) { return u.value == value && u.use == use; });
}

// The words a function reads through a literal pointer into RAM: candidates for the work area's.
std::vector<uint32_t> loaded_pointers(const std::vector<LiteralUse>& uses) {
    std::vector<uint32_t> out;
    for (const LiteralUse& u : uses)
        if (u.use == Use::LoadWord && u.value >= 0x8C000000u && u.value < 0x8D000000u) out.push_back(u.value);
    return out;
}

constexpr uint32_t kSoundCopy = 0x8C00007Eu, kLanguageCopy = 0x8C00007Du;  // the boot ROM's settings copy
constexpr uint32_t kTransferBuffer = 0x8CFE0000u, kTransferBuffer2 = 0x8CFF0000u;

bool masks_interrupts_early(const Program& p, uint32_t entry) {
    // stc sr,r0; then or #0xF0,r0; then ldc r0,sr, in the first 24 instructions.
    unsigned step = 0;
    for (uint32_t pc = entry, k = 0; k < 24 && p.has(pc, 2); pc += 2, ++k) {
        const uint16_t w = p.u16(pc);
        if (step == 0 && w == 0x0002u) step = 1;
        else if (step == 1 && w == 0xCBF0u) step = 2;
        else if (step == 2 && w == 0x400Eu) return true;
    }
    return false;
}

}  // namespace

GamePlaces find_unchecked_places(std::span<const uint8_t> program, uint32_t base, std::span<const uint32_t> functions) {
    const Program p{program, base};
    GamePlaces found;
    unsigned launchers = 0, setters = 0, sound_queries = 0, language_queries = 0;
    uint32_t set_area = 0, sound_area = 0, language_area = 0;
    // A query's work area: the one RAM pointer it reads through a literal (several: none known).
    const auto only_pointer = [](const std::vector<LiteralUse>& uses) -> uint32_t {
        std::vector<uint32_t> ptrs = loaded_pointers(uses);
        std::ranges::sort(ptrs);
        const auto [first, last] = std::ranges::unique(ptrs);
        ptrs.erase(first, last);
        return ptrs.size() == 1 ? ptrs[0] : 0;
    };
    for (size_t i = 0; i < functions.size(); ++i) {
        const uint32_t entry = functions[i];
        if (!p.has(entry, 2)) continue;
        // To the next function, at most 4 KB.
        const uint32_t to = i + 1 < functions.size() ? std::min(functions[i + 1], entry + 0x1000u) : entry + 0x1000u;
        const std::vector<LiteralUse> uses = literal_uses(p, entry, to);
        const auto names = [&](uint32_t v) { return std::ranges::any_of(uses, [&](const LiteralUse& u) { return u.value == v; }); };
        if (names(kTransferBuffer) && names(kTransferBuffer2) && masks_interrupts_early(p, entry)) {
            found.start_program = entry;
            ++launchers;
        }
        if (has_use(uses, kSoundCopy, Use::StoreByte)) {
            found.set_sound_mode = entry, set_area = only_pointer(uses);
            ++setters;
        } else if (has_use(uses, kSoundCopy, Use::LoadByte)) {
            found.get_sound_mode = entry, sound_area = only_pointer(uses);
            ++sound_queries;
        }
        if (has_use(uses, kLanguageCopy, Use::LoadByte)) {
            found.get_language = entry, language_area = only_pointer(uses);
            ++language_queries;
        }
    }
    if (launchers != 1) found.start_program = 0;
    if (setters == 1 && sound_queries == 1 && language_queries == 1 && set_area && set_area == sound_area &&
        set_area == language_area) {
        found.settings_work_area = set_area;
    } else {
        found.set_sound_mode = found.get_sound_mode = found.get_language = 0;
    }
    // The argument block: `\manifest.bin`, its NUL, then zeros to 512 bytes, word-aligned and
    // named by exactly one literal word in the program; exactly one such block.
    static constexpr char kName[] = "\\manifest.bin";
    constexpr size_t kBlock = 512;
    unsigned blocks = 0;
    for (size_t at = 0; at + kBlock <= program.size(); at += 4) {
        if (std::memcmp(program.data() + at, kName, sizeof kName) != 0) continue;
        if (!std::all_of(program.begin() + static_cast<std::ptrdiff_t>(at + sizeof kName),
                         program.begin() + static_cast<std::ptrdiff_t>(at + kBlock), [](uint8_t b) { return b == 0; }))
            continue;
        const uint32_t address = base + static_cast<uint32_t>(at);
        unsigned named = 0;
        for (size_t w = 0; w + 4 <= program.size(); w += 4)
            if (p.u32(base + static_cast<uint32_t>(w)) == address) ++named;
        if (named != 1) continue;
        found.argument_block = address;
        ++blocks;
    }
    if (blocks != 1) found.argument_block = 0;
    return found;
}

std::vector<uint32_t> unchecked_replaced(const GamePlaces& found) {
    std::vector<uint32_t> out;
    if (found.start_program && found.argument_block) out.push_back(found.start_program);
    if (found.settings_work_area) out.insert(out.end(), {found.get_language, found.get_sound_mode, found.set_sound_mode});
    std::ranges::sort(out);
    return out;
}

// ---- Every part of the port, in a build it doesn't know ----

std::optional<TaskPlaces> find_task(std::span<const uint8_t> program, uint32_t base, std::string_view name,
                                    std::span<const uint32_t> functions) {
    const Program p{program, base};
    // The name's addresses: whole words of the program, so an end of a longer name isn't one.
    std::vector<uint32_t> names;
    const auto text = std::as_bytes(std::span(name));
    const auto bytes = std::as_bytes(program);
    for (auto from = bytes.begin();;) {
        const auto at = std::search(from, bytes.end(), text.begin(), text.end());
        if (at == bytes.end()) break;
        from = at + 1;
        const auto i = static_cast<size_t>(at - bytes.begin());
        if ((i == 0 || program[i - 1] == 0) && i + name.size() < program.size() && program[i + name.size()] == 0)
            names.push_back(base + static_cast<uint32_t>(i));
    }
    std::optional<TaskPlaces> found;
    const auto function = [&](uint32_t a) { return a == 0 || std::ranges::binary_search(functions, a); };
    for (uint32_t at = base + 16; p.has(at, 8); at += 4) {
        if (std::ranges::find(names, p.u32(at)) == names.end() || p.u32(at + 4) > 0xFFFFu) continue;
        const TaskPlaces task{p.u32(at - 16), p.u32(at - 12), p.u32(at - 8), p.u32(at - 4)};
        if (!task.frame || !function(task.setup) || !function(task.draw) || !function(task.frame) || !function(task.end)) continue;
        if (found && *found != task) return std::nullopt;
        found = task;
    }
    return found;
}

namespace {
// The North American build's, in known_builds.cpp, and of the places there that aren't in its row:
// its setjmp, its wait loop (KnownBuild::idle) and the entries only a pointer names.
constexpr std::string_view kKnownProgram = "7780f031bc7124dd68e2b411daf5e6fb636589ab4ea9b36427531d95517d9888";
constexpr uint32_t kKnownSetjmp = 0x8C0EE5BCu, kKnownWait = 0x8C12B980u;
constexpr uint32_t kKnownEntries[] = {0x8C071C54u, 0x8C0715E0u, 0x8C071ED4u, 0x8C03217Eu, 0x8C05A01Cu, 0x8C0B7DB4u, 0x8C11BAEAu};
// What sets the view up (game.cpp, "Widescreen"), and the game's random numbers.
constexpr uint32_t kViewSetUp[] = {0x8C092B26u, 0x8C092F1Cu, 0x8C092CE6u, 0x8C01DA0Cu};
constexpr uint32_t kRandomNumbers = 0x8C02FC08u;

#include "signatures.inc"
}  // namespace
std::span<const Anchor> anchors() { return kAnchors; }

UncheckedParts find_unchecked_parts(std::span<const uint8_t> program, uint32_t base, std::span<const uint32_t> functions) {
    // The places as the known build has them: what is looked for.
    static const GamePlaces& known = *game_places(kKnownProgram);
    const Correspondence map(program, base, functions, anchors());
    UncheckedParts out;
    out.functions_matched = map.matched(), out.functions_known = anchors().size();
    GamePlaces& found = out.places;
    const auto at = [&](uint32_t k) { return map.at(k); };
    const auto same = [&](uint32_t k) { return map.function(k); };            // a function that does the same
    const auto exactly = [&](uint32_t k) { return map.function(k, true); };   // with the same registers and layout
    const auto all = [](std::initializer_list<uint32_t> places) { return std::ranges::find(places, 0u) == places.end(); };
    // A part's places, or none of them.
    const auto missing = [&](std::string_view what) { out.missing.push_back(what); };

    // By their shape, which needs least to be the same; else by their signatures.
    const GamePlaces shaped = find_unchecked_places(program, base, functions);
    found.start_program = shaped.start_program ? shaped.start_program : exactly(known.start_program);
    found.argument_block = shaped.argument_block ? shaped.argument_block : at(known.argument_block);
    if (!found.start_program || !found.argument_block) found.start_program = found.argument_block = 0, missing("the launcher's part");
    found.settings_work_area = shaped.settings_work_area, found.get_language = shaped.get_language;
    found.get_sound_mode = shaped.get_sound_mode, found.set_sound_mode = shaped.set_sound_mode;
    if (!found.settings_work_area) {
        found.settings_work_area = at(known.settings_work_area), found.get_language = same(known.get_language);
        found.get_sound_mode = same(known.get_sound_mode), found.set_sound_mode = same(known.set_sound_mode);
        if (!all({found.settings_work_area, found.get_language, found.get_sound_mode, found.set_sound_mode})) {
            found.settings_work_area = found.get_language = found.get_sound_mode = found.set_sound_mode = 0;
            missing("the console's language and sound settings");
        }
    }
    found.unhandled_exception = same(known.unhandled_exception);
    out.setjmp = same(kKnownSetjmp);

    // Widescreen: the view's fields are where the known build has them only if what sets them does
    // the same there.
    found.view = at(known.view), found.copy_projection = same(known.copy_projection), found.multiply = same(known.multiply);
    found.camera_draw = same(known.camera_draw);
    if (!found.camera_draw)
        if (const auto camera = find_task(program, base, "CAMERA", functions)) found.camera_draw = camera->draw;
    if (!all({found.view, found.camera_draw, found.copy_projection, found.multiply}) ||
        !std::ranges::all_of(kViewSetUp, [&](uint32_t f) { return same(f) != 0; })) {
        found.view = found.copy_projection = found.multiply = 0;  // (the camera's drawing is the frame rates' too)
        missing("the widescreen picture and the draw distance");
    }

    found.time_zone_select = same(known.time_zone_select), found.time_zone = at(known.time_zone);
    if (!all({found.time_zone_select, found.time_zone})) found.time_zone_select = found.time_zone = 0, missing("the computer's time zone");

    // The busiest routines' natives: each leaves what the lifted code would, down to its return
    // addresses, so only where that code is the same to the instruction.
    ScenePlaces& scene = found.scene;
    const ScenePlaces& ks = known.scene;
    scene = {.points = exactly(ks.points), .points_clipped = exactly(ks.points_clipped), .vertices = exactly(ks.vertices),
             .strips = exactly(ks.strips), .indexed = exactly(ks.indexed), .indexed_reversed = exactly(ks.indexed_reversed),
             .number_records = same(ks.number_records), .field = exactly(ks.field), .view = at(ks.view), .lists = at(ks.lists),
             .facing_only = at(ks.facing_only)};
    if (!scene.view) scene.points_clipped = 0;
    if (!scene.lists) scene.vertices = scene.strips = scene.indexed = scene.indexed_reversed = 0;
    if (!all({scene.number_records, scene.field, scene.facing_only})) scene.strips = 0;
    if (!all({scene.points, scene.points_clipped, scene.vertices, scene.strips, scene.indexed, scene.indexed_reversed}))
        missing("some of the faster drawing");
    LoadingPlaces& loading = found.loading;
    const LoadingPlaces& kl = known.loading;
    loading = {.unpack_byte = exactly(kl.unpack_byte), .read_byte = exactly(kl.read_byte), .wait_done = exactly(kl.wait_done),
               .read_ahead = exactly(kl.read_ahead), .next_sector = exactly(kl.next_sector), .done = same(kl.done),
               .status = same(kl.status), .request = same(kl.request), .reader = at(kl.reader), .reads = at(kl.reads)};
    if (!all({loading.reader, loading.read_byte})) loading.unpack_byte = 0;
    if (!loading.done) loading.wait_done = 0;
    if (!all({loading.reader, loading.status, loading.request, loading.reads})) loading.read_ahead = 0;
    if (!all({loading.reader, loading.status, loading.read_ahead})) loading.next_sector = 0;
    if (!all({loading.unpack_byte, loading.wait_done, loading.read_ahead, loading.next_sector})) missing("some of the faster loading");

    // Higher frame rates: the setters by shape, then everything of the race that goes by pictures.
    // The cars' words are read at the known build's offsets, so their step and update must do the
    // same; what only has to run at the game's own rate may be another version, known by its name.
    const RacePlaces& kr = known.race;
    RacePlaces race;
    if (const auto setters = find_frame_rate(program, base)) found.frame_rate = *setters;
    found.count_pictures = exactly(known.count_pictures);
    race.task_runner = exactly(kr.task_runner), race.run_chain = at(kr.run_chain);
    race.car_step = same(kr.car_step), race.car_update = same(kr.car_update);
    race.paused = at(kr.paused), race.picture_count = at(kr.picture_count), race.seconds = at(kr.seconds);
    race.random_seed = same(kRandomNumbers) ? at(kr.random_seed) : 0;
    race.player = at(kr.player), race.viewport = at(kr.viewport);
    const auto task = [&](std::string_view name, uint32_t k) {
        const auto named = find_task(program, base, name, functions);
        const uint32_t by_body = same(k);
        return !named ? by_body : by_body && by_body != named->frame ? 0u : named->frame;
    };
    const auto cars = find_task(program, base, "CARS", functions);
    race.setup = cars ? cars->setup : same(kr.setup);
    race.world_step = task("CARS", kr.world_step), race.corners = task("TYRE_TRACKS", kr.corners);
    struct Kept {
        std::string_view name;
        uint32_t RacePlaces::* frame;
    };
    static constexpr Kept kKept[] = {
        {"PRESENTATION", &RacePlaces::presentation}, {"ANIM_TEXT", &RacePlaces::animated_text}, {"BIRDS", &RacePlaces::birds},
        {"BOAT", &RacePlaces::boats}, {"CHOPPER", &RacePlaces::chopper}, {"CONES", &RacePlaces::cones}, {"FLAGS", &RacePlaces::flags},
        {"FOGSETUP", &RacePlaces::fog}, {"PARTICLE", &RacePlaces::particles}, {"PLANE", &RacePlaces::plane},
        {"RAINDROPS", &RacePlaces::raindrops}, {"SEAGULL", &RacePlaces::seagulls}, {"SPARKS", &RacePlaces::sparks},
        {"SPRAY", &RacePlaces::spray}, {"STOPZONES", &RacePlaces::stop_zones}, {"TRAFFIC", &RacePlaces::traffic},
        {"TRAIN", &RacePlaces::train}, {"LANDSCAPE", &RacePlaces::landscape}};
    bool paced = true;
    for (const Kept& k : kKept) paced &= (race.*k.frame = task(k.name, kr.*k.frame)) != 0;
    if (found.frame_rate.pictures_per_second) out.frame_steps = find_frame_steps(program, base, found.frame_rate.pictures_per_second);
    const bool faster =
        paced && found.camera_draw && out.frame_steps.size() == 2 &&
        all({found.frame_rate.every_blank, found.count_pictures, race.task_runner, race.run_chain, race.car_step, race.car_update, race.paused,
             race.picture_count, race.seconds, race.random_seed, race.player, race.viewport, race.setup, race.world_step, race.corners});
    if (faster) {
        // What is shown between its steps: each where the code that moves and draws it is the
        // known build's; else that piece is shown a step at a time, as on the console.
        bool between = true;
        const auto fields = [&](std::initializer_list<uint32_t> code, std::initializer_list<uint32_t RacePlaces::*> places) {
            bool have = std::ranges::all_of(code, [&](uint32_t f) { return same(f) != 0; });
            for (const auto place : places) have &= (race.*place = at(kr.*place)) != 0;
            if (!have)
                for (const auto place : places) race.*place = 0;
            between &= have;
            return have;
        };
        using R = RacePlaces;
        fields({kr.landscape}, {&R::sky_turn});
        fields({kr.flags}, {&R::flag_list});
        fields({kr.cones}, {&R::cone_list});
        fields({kr.plane}, {&R::plane_count, &R::plane_list});
        fields({kr.train}, {&R::train_count, &R::train_list});
        fields({kr.chopper}, {&R::chopper_count, &R::chopper_list});
        fields({kr.boats}, {&R::boat_count, &R::boat_list});
        fields({kr.traffic}, {&R::traffic_count, &R::traffic_list});
        fields({kr.sparks}, {&R::spark_list});
        fields({kr.spray}, {&R::spray_first, &R::spray_nodes});
        if (fields({kr.birds}, {&R::flock_count, &R::flock_list}) && fields({kr.birds_draw}, {&R::wing_table}))
            race.birds_draw = same(kr.birds_draw);
        if (fields({kr.raindrops}, {&R::weather, &R::drops}) &&
            fields({kr.raindrops_draw}, {&R::rain_camera, &R::rain_camera_before, &R::live_camera}))
            race.raindrops_draw = same(kr.raindrops_draw);
        if (fields({kr.intro_camera}, {&R::intro_view, &R::shot_fraction})) race.intro_camera = same(kr.intro_camera);
        fields({known.camera_draw}, {&R::camera_scale, &R::scale_targets, &R::scale_choice, &R::sway_on, &R::sway_angle});
        race.seagulls_draw = same(kr.seagulls_draw), race.light_fade = same(kr.light_fade);
        between &= race.seagulls_draw && race.light_fade;
        found.race = race;
        if (!between) missing("some of the scenery's movement between its steps");
    } else {
        // At the game's own rate everything is as its own code has it: nothing of the part is needed.
        found.frame_rate = {}, found.count_pictures = 0, out.frame_steps.clear();
        missing("frame rates above the game's own");
    }

    // The wait for the sound or the disc, where the processor can rest.
    out.idle = {at(kKnownWait)};
    if (!out.idle[0]) out.idle.clear(), missing("the rest while the menus wait");
    for (const uint32_t k : kKnownEntries)
        if (const uint32_t a = at(k)) out.extra_entries.push_back(a);

    out.replaced = unchecked_replaced(found);
    if (faster) out.replaced.insert(out.replaced.end(), {found.frame_rate.every_blank, found.frame_rate.every_second_blank, found.count_pictures});
    const RacePlaces& r = found.race;
    out.wrapped = {r.task_runner, r.setup, r.world_step, r.car_step, r.corners, r.car_update, r.light_fade, r.seagulls_draw,
                   r.intro_camera, r.raindrops_draw, r.birds_draw, found.camera_draw, found.time_zone_select,
                   scene.points, scene.points_clipped, scene.vertices, scene.strips, scene.indexed, scene.indexed_reversed,
                   loading.unpack_byte, loading.wait_done, loading.read_ahead, loading.next_sector};
    for (const Kept& k : kKept) out.wrapped.push_back(r.*k.frame);
    std::erase(out.wrapped, 0u);
    for (auto* list : {&out.replaced, &out.wrapped, &out.idle, &out.frame_steps, &out.extra_entries}) std::ranges::sort(*list);
    return out;
}

}  // namespace msr
