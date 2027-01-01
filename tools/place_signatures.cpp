// Makes msr/recomp/signatures.inc: the signatures (msr/recomp/signatures.hpp) by which the port's
// places are found in another build of the game. Run by hand when a place is added:
//
//   place_signatures <MSR.BIN> <functions.txt> > msr/recomp/signatures.inc
//
// MSR.BIN is the North American disc's; functions.txt its functions' starts, a hexadecimal address
// a line, as `qilin lift` lists them in functions.hpp. The output holds hashes and addresses only.
// The places wanted are every address in msr/recomp/known_builds.cpp's row and the ones below.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "bootfile.hpp"
#include "game_places.hpp"
#include "signatures.hpp"

namespace {

// What the view's fields are known from (msr/src/game.cpp, "Widescreen"): its viewport, its
// projection and both ways it is set up; and the random numbers' routine.
constexpr uint32_t kAlso[] = {0x8C092B26u, 0x8C092F1Cu, 0x8C092CE6u, 0x8C01DA0Cu, 0x8C02FC08u};
constexpr size_t kVotes = 5;  // functions naming each place, where there are that many

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) return std::fprintf(stderr, "place_signatures <MSR.BIN> <functions.txt>\n"), 1;
    std::ifstream file(argv[1], std::ios::binary);
    const std::vector<char> raw((std::istreambuf_iterator<char>(file)), {});
    const std::vector<uint8_t> program(raw.begin(), raw.end());
    std::ifstream list(argv[2]);
    std::vector<uint32_t> functions;
    for (std::string word; list >> word;) functions.push_back(static_cast<uint32_t>(std::stoul(word, nullptr, 16)));
    std::ranges::sort(functions);
    const msr::GamePlaces* const places = msr::game_places(qilin::known_sha256("MSR.BIN", "MK-51012"));
    const qilin::KnownBuild* const build = places ? qilin::known_build(places->sha256) : nullptr;
    if (!build || program.empty() || functions.empty()) return std::fprintf(stderr, "no program, no functions or no known build\n"), 1;

    std::map<uint32_t, msr::Signature> all;
    std::map<uint64_t, unsigned> times;
    for (const uint32_t f : functions) {
        msr::Signature s = msr::signature(program, qilin::kBootFileAddress, f, functions);
        if (!s.hash) continue;
        ++times[s.hash];
        all.emplace(f, std::move(s));
    }
    std::erase_if(all, [&](const auto& e) { return times.at(e.second.hash) != 1; });

    std::set<uint32_t> wanted(std::begin(kAlso), std::end(kAlso));
    msr::GamePlaces row = *places;
    msr::each_place(row, [&](uint32_t& at) { wanted.insert(at); });
    wanted.erase(0);
    std::set<uint32_t> heads(build->idle.begin(), build->idle.end());
    heads.insert(build->frame_steps.begin(), build->frame_steps.end());
    wanted.insert(build->extra_entries.begin(), build->extra_entries.end());
    wanted.insert(build->setjmp);

    std::set<uint32_t> chosen;
    for (const uint32_t w : wanted)
        if (all.contains(w)) chosen.insert(w);
    for (const auto& [f, s] : all)
        if (std::ranges::any_of(s.insns, [&](uint32_t pc) { return heads.contains(pc); })) chosen.insert(f);
    bool complete = true;
    for (const uint32_t w : wanted) {
        // The functions that name it, those chosen already first, then the smallest (the likeliest
        // to be the same in another build).
        std::vector<std::pair<size_t, uint32_t>> naming;
        size_t have = 0;
        for (const auto& [f, s] : all) {
            if (std::ranges::find(s.refs, w) == s.refs.end()) continue;
            if (chosen.contains(f)) ++have;
            else naming.emplace_back(s.insns.size(), f);
        }
        std::ranges::sort(naming);
        for (const auto& [size, f] : naming)
            if (have < kVotes) chosen.insert(f), ++have;
        if (w == places->frame_rate.refresh) continue;  // (reached by an offset: found with the setters)
        if (!have && !chosen.contains(w)) std::fprintf(stderr, "nothing names %08X\n", w), complete = false;
    }
    std::printf("// Made by tools/place_signatures.cpp: don't edit.\n");
    std::string table;
    for (const uint32_t f : chosen) {
        const msr::Signature& s = all.at(f);
        std::set<uint32_t> named;
        std::string named_here;
        char text[96];
        const auto note = [&](const std::vector<uint32_t>& in, const std::set<uint32_t>& of, bool instruction) {
            for (size_t i = 0; i < in.size() && i < 65536; ++i)
                if (of.contains(in[i]) && named.insert(in[i]).second) {
                    std::snprintf(text, sizeof text, "{%zu, %s, 0x%08Xu}, ", i, instruction ? "true" : "false", in[i]);
                    named_here += text;
                }
        };
        note(s.refs, wanted, false), note(s.insns, heads, true);
        if (!named_here.empty()) {
            named_here.resize(named_here.size() - 2);
            std::printf("constexpr AnchorPlace kIn%08X[] = {%s};\n", f, named_here.c_str());
        }
        std::snprintf(text, sizeof text, "    {0x%08Xu, 0x%016llXull, 0x%016llXull, ", f, static_cast<unsigned long long>(s.hash),
                      static_cast<unsigned long long>(s.exact));
        table += text;
        std::snprintf(text, sizeof text, "kIn%08X},\n", f);
        table += named_here.empty() ? "{}},\n" : text;
    }
    std::printf("constexpr Anchor kAnchors[] = {\n%s};\n", table.c_str());
    std::fprintf(stderr, "%zu functions\n", chosen.size());
    return complete ? 0 : 2;
}
