// `qilin identify` (identify.hpp), after Toy Commander--QilinRecomp's.
#include "identify.hpp"

#include <algorithm>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

#include "bootfile.hpp"
#include "gdrom.hpp"
#include "path.hpp"
#include "sha256.hpp"

namespace qilin {

namespace fs = std::filesystem;

namespace {

// "V1.010" as "1.010".
std::string plain_version(std::string_view v) {
    if (!v.empty() && (v.front() == 'V' || v.front() == 'v')) v.remove_prefix(1);
    return std::string(v);
}

// "Some Game (USA), MK-00000 version 1.000": title, product number and version.
std::string describe(const SupportedDisc& d) {
    return std::string(d.title) + ", " + std::string(d.product) + " version " + plain_version(d.version);
}

// Every supported disc, as " This download is for A or B.": what a player needs.
std::string for_any(std::span<const SupportedDisc> discs) {
    if (discs.empty()) return {};
    std::string out = " This download is for ";
    for (size_t i = 0; i < discs.size(); ++i) out += (i ? i + 1 < discs.size() ? "; " : " or " : "") + describe(discs[i]);
    return out + ".";
}

// IP.BIN's area symbols (J, U, E) as ", region USA" or ", regions Japan,
// USA and Europe"; empty when it names none.
std::string regions(std::string_view areas) {
    std::vector<std::string_view> names;
    if (areas.find('J') != std::string_view::npos) names.push_back("Japan");
    if (areas.find('U') != std::string_view::npos) names.push_back("USA");
    if (areas.find('E') != std::string_view::npos) names.push_back("Europe");
    if (names.empty()) return {};
    std::string out = names.size() == 1 ? ", region " : ", regions ";
    for (size_t i = 0; i < names.size(); ++i) out += std::string(i ? i + 1 < names.size() ? ", " : " and " : "") + std::string(names[i]);
    return out;
}

// "a .gdi image": the kind of file chosen, by its extension.
std::string image_kind(const fs::path& input) {
    std::string ext = utf8_path(input.extension());
    for (char& c : ext)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return "a " + ext + " image";
}

// Letters and digits only, in capitals: "18 Wheeler" and "18WHEELER" are one name.
std::string plain_name(std::string_view s) {
    std::string out;
    for (const char c : s) {
        if (c >= 'a' && c <= 'z') out += static_cast<char>(c - 'a' + 'A');
        else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) out += c;
    }
    return out;
}

// A product number's family: Sega's European number is the American one with
// "50" after it ("MK-5106450", "MK-51064"), so "MK-" and five digits name the
// game; any other number stands for itself. Spaces around it don't count.
std::string product_family(std::string_view p) {
    while (!p.empty() && p.front() == ' ') p.remove_prefix(1);
    while (!p.empty() && p.back() == ' ') p.remove_suffix(1);
    const bool sega = p.size() >= 8 && p.starts_with("MK-") &&
                      std::all_of(p.begin() + 3, p.begin() + 8, [](char c) { return c >= '0' && c <= '9'; });
    return std::string(sega ? p.substr(0, 8) : p);
}

// Whether the bootstrap names `d`'s game (another release of it, perhaps): the
// same title, or a product number of the same family.
bool same_game(const IpBin& ip, const SupportedDisc& d) {
    if (!d.ip_title.empty() && !plain_name(d.ip_title).empty() && plain_name(ip.title) == plain_name(d.ip_title)) return true;
    const std::string family = product_family(ip.product_number);
    return !family.empty() && family == product_family(d.product);
}

// "Some Game (USA)" as "Some Game": the game's name without its region.
std::string_view game_name(std::string_view title) {
    const size_t bracket = title.rfind(" (");
    return bracket == std::string_view::npos ? title : title.substr(0, bracket);
}

// "Europe", "Japan, USA and Europe": the regions IP.BIN's area symbols name.
std::string region_names(std::string_view areas) {
    const std::string listed = regions(areas);  // ", region Europe" or ", regions ..."
    const size_t space = listed.find(' ', 2);
    return space == std::string::npos ? std::string() : listed.substr(space + 1);
}

Identity answer(int code, std::string message) {
    Identity i;
    i.code = code;
    i.ok = code == 0;
    i.message = std::move(message);
    return i;
}

// The length of the well-formed UTF-8 sequence at s[i], or 0 (RFC 3629: no overlong forms, no
// surrogates, nothing past U+10FFFF).
size_t utf8_length(std::string_view s, size_t i) {
    const auto b = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char c = b(i);
    size_t n = 0;
    unsigned char lo = 0x80, hi = 0xBF;
    if (c >= 0xC2 && c <= 0xDF) n = 2;
    else if (c >= 0xE0 && c <= 0xEF) n = 3, lo = c == 0xE0 ? 0xA0 : 0x80, hi = c == 0xED ? 0x9F : 0xBF;
    else if (c >= 0xF0 && c <= 0xF4) n = 4, lo = c == 0xF0 ? 0x90 : 0x80, hi = c == 0xF4 ? 0x8F : 0xBF;
    else return 0;
    if (i + n > s.size() || b(i + 1) < lo || b(i + 1) > hi) return 0;
    for (size_t k = 2; k < n; ++k)
        if (b(i + k) < 0x80 || b(i + k) > 0xBF) return 0;
    return n;
}

std::string json_string(std::string_view s) {
    std::string out = "\"";
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        const auto u = static_cast<unsigned char>(c);
        if (u >= 0x80) {
            // UTF-8 as it is; anything else (a Latin-1 file name on Linux, a system message in the
            // code page) as U+FFFD, which made the whole answer JSON a strict reader refuses.
            if (const size_t n = utf8_length(s, i)) {
                out.append(s.substr(i, n));
                i += n - 1;
            } else {
                out += "\xEF\xBF\xBD";
            }
            continue;
        }
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (u < 0x20) {
            static constexpr char kHex[] = "0123456789abcdef";
            out += "\\u00";
            out += kHex[u >> 4];
            out += kHex[u & 15];
        } else {
            out += c;
        }
    }
    return out + "\"";
}

}  // namespace

Identity identify(const fs::path& input, std::string_view want, std::span<const SupportedDisc> discs) {
    const SupportedDisc* wanted = nullptr;
    if (!want.empty()) {
        for (const SupportedDisc& d : discs)
            if (d.title == want) wanted = &d;
        if (!wanted) return answer(2, "This recompiler knows no build called " + std::string(want) + ".");
    }
    const std::string for_text = wanted ? " This download is for " + describe(*wanted) + "." : std::string();
    // What a player needs, for a disc that isn't it: the wanted disc, or any.
    const std::string needed = wanted ? for_text : for_any(discs);
    const std::string shown = utf8_path(input);
    std::error_code ec;
    if (!fs::exists(input, ec)) {
        // An error (a folder that can't be listed) isn't absence: say which.
        if (ec) return answer(2, "Can't look at " + shown + ": " + ec.message() + ".");
        return answer(2, "Can't find " + shown + ".");
    }
    if (fs::is_directory(input, ec))
        return answer(2, shown + " is a folder, not a disc image: choose the disc's .cue, .gdi or .chd file." + for_text);
    if (!GdRom::is_image(input))
        return answer(2, utf8_path(input.filename()) + " isn't a disc image: choose the disc's .cue, .gdi or .chd file." + for_text);

    auto disc = GdRom::open(input);
    if (!disc) return answer(2, "Can't read this disc image: " + disc.error() + ".");
    auto system_area = disc->system_area();
    if (!system_area) return answer(2, "Can't read this disc's bootstrap (IP.BIN): " + system_area.error() + ".");
    auto ip = IpBin::parse(*system_area);
    if (!ip) return answer(3, "This disc image has no Dreamcast bootstrap (" + ip.error() + ")." + for_text);
    const std::string says = (ip->title.empty() ? std::string("a Dreamcast disc") : ip->title) +
                             (ip->product_number.empty() ? "" : ", product " + ip->product_number) +
                             (ip->version.empty() ? "" : ", version " + plain_version(ip->version)) + regions(ip->area_symbols);
    // What the input is, as far as its bootstrap says.
    const auto as_ip = [&](int code, std::string message) {
        Identity i = answer(code, std::move(message));
        i.title = ip->title;
        i.id = ip->product_number;
        i.version = plain_version(ip->version);
        return i;
    };
    const auto files = disc->files();
    if (!files) return answer(2, "Can't read this disc's files: " + files.error() + ".");

    // Each supported disc's program that this disc has, hashed once.
    const SupportedDisc* build = nullptr;
    bool any_program = false;
    std::string_view alias;
    std::vector<std::pair<std::string_view, std::string>> hashed;  // program, its SHA-256
    for (const SupportedDisc& d : discs) {
        if (std::ranges::contains(hashed, d.program, &std::pair<std::string_view, std::string>::first)) continue;
        const GdFile* file = game_program(*files, d.program, same_game(*ip, d) ? std::string_view(ip->boot_file) : std::string_view{});
        if (!file) continue;
        auto bytes = disc->read_file(*file);
        if (!bytes) return answer(2, "Can't read " + file->path + " from this disc: " + bytes.error() + ".");
        std::string hash = sha256_hex(*bytes);
        if (!iso9660::same_path(file->path, d.program)) {
            // The bootstrap file may be an intro or launcher. An exact game digest
            // is required before treating an alternate filename as the game.
            if (hash == d.sha256) {
                build = &d;
                alias = file->path;
                break;
            }
            continue;
        }
        any_program = true;
        hashed.emplace_back(d.program, std::move(hash));
        for (const SupportedDisc& e : discs)
            if (e.program == d.program && e.sha256 == hashed.back().second) build = &e;
        if (build) break;
    }
    if (!build) {
        if (!any_program) {
            const std::string_view program = wanted ? wanted->program : discs.empty() ? std::string_view("1ST_READ.BIN") : discs.front().program;
            return as_ip(3, "This disc (" + says + ") has no " + std::string(program) + ", the game's program." + needed);
        }
        // Another release of a supported game: its bootstrap names the game and it has the game's
        // program, which none of the known builds is. It is built unchecked (qilin lift
        // --unchecked): the player is told so, and what to report.
        const SupportedDisc* game = nullptr;
        const std::string* program_sha = nullptr;
        for (const SupportedDisc& d : discs) {
            const auto h = std::ranges::find(hashed, d.program, &std::pair<std::string_view, std::string>::first);
            if (h != hashed.end() && same_game(*ip, d)) {
                game = &d;
                program_sha = &h->second;
                break;
            }
        }
        if (game) {
            const std::string where = region_names(ip->area_symbols);
            const std::string name = std::string(game_name(game->title)) + (where.empty() ? "" : " (" + where + ")");
            const std::string release = (ip->product_number.empty() ? std::string() : ", " + ip->product_number) +
                                        (ip->version.empty() ? "" : " version " + plain_version(ip->version));
            Identity i = as_ip(0, "");
            i.title = name;
            i.checked = false;
            i.report = std::string(game->program) + " SHA-256 " + *program_sha + ", IP.BIN SHA-256 " + sha256_hex(*system_area);
            if (wanted && game_name(wanted->title) != game_name(game->title)) {
                i.code = 3;
                i.ok = false;
                i.message = "This is " + name + release + ", a release this port has no description of." + for_text;
                return i;
            }
            // The very release a known build is (its product number and version), with another
            // program: not a release of its own but a damaged dump or a modified file. Said first, so
            // the player checks the dump instead of taking it for a region the port doesn't know.
            const auto trimmed = [](std::string_view p) {
                while (!p.empty() && p.front() == ' ') p.remove_prefix(1);
                while (!p.empty() && p.back() == ' ') p.remove_suffix(1);
                return p;
            };
            if (trimmed(ip->product_number) == trimmed(game->product) && plain_version(ip->version) == plain_version(game->version)) {
                i.message = "This is " + name + release + ", the release this port is made for, but its " + std::string(game->program) +
                            " isn't the known file (its SHA-256 is " + *program_sha + ", not " + std::string(game->sha256) +
                            "): the image is damaged or modified. Check the dump (a Redump-style dump's hashes are listed by "
                            "Redump) or make it again. It is built as it is, as an experimental build, plays only as far as the recompiler's own "
                            "analysis reaches, and may stop early.";
                return i;
            }
            i.message = "This is " + name + release + " (" + std::string(game->program) +
                        "): a release of the game this port has no description of, so it is built as an experimental build. " +
                        std::string(!game->others.empty() ? game->others
                                                          : std::string_view("It plays only as far as the recompiler's own analysis reaches, without "
                                                                             "widescreen and the port's other additions, and may stop early.")) +
                        " If it stops, please report it" +
                        (game->issues.empty() ? std::string() : " at " + std::string(game->issues)) +
                        ", with the game's message or with these: " + i.report + ".";
            return i;
        }
        // What it is (its region and the kind of file too), and what's needed.
        return as_ip(3, "This disc isn't a version this download knows. It is " + image_kind(input) + " whose bootstrap says it is " + says +
                            "." + needed);
    }
    Identity i = answer(0, "");
    i.title = std::string(build->title);
    i.id = std::string(build->product);
    i.version = plain_version(build->version);
    if (wanted && wanted != build) {
        i.code = 3;
        i.ok = false;
        i.message = "This is " + std::string(build->title) + "." + for_text;
        return i;
    }
    i.message = "This is " + describe(*build) + ": the right disc.";
    if (!alias.empty()) {
        i.id = ip->product_number;
        i.version = plain_version(ip->version);
        i.message = "This disc (" + says + ") has the exact game program from " + describe(*build) +
                    " under " + std::string(alias) + ". This release is experimental.";
    }
    return i;
}

std::string to_json(const Identity& i) {
    return std::string("{\"ok\": ") + (i.ok ? "true" : "false") + ", \"title\": " + json_string(i.title) + ", \"id\": " + json_string(i.id) +
           ", \"version\": " + json_string(i.version) + ", \"message\": " + json_string(i.message) +
           ", \"checked\": " + (i.checked ? "true" : "false") + "}\n";
}

}  // namespace qilin
