#include "disc_track_path.hpp"
#include "gdrom.hpp"
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

unsigned check_iso(const std::filesystem::path& root) {
    constexpr size_t block = qilin::kSectorData;
    constexpr uint32_t base = qilin::kHighDensityStart;
    std::vector<uint8_t> cooked(32 * block);
    auto sector = [&](size_t index) { return cooked.data() + index * block; };
    auto descriptor = [&](size_t index, uint8_t kind) {
        auto* p = sector(index);
        p[0] = kind;
        std::memcpy(p + 1, "CD001", 5);
        p[6] = 1;
        return p;
    };
    auto record = [](uint8_t* p, std::string_view name, uint32_t extent, uint32_t length,
                     bool directory, uint8_t attributes) {
        p[0] = static_cast<uint8_t>((34 + name.size()) & ~size_t{1});
        p[1] = attributes;
        for (unsigned i = 0; i < 4; ++i) {
            p[2 + i] = p[9 - i] = static_cast<uint8_t>(extent >> (8u * i));
            p[10 + i] = p[17 - i] = static_cast<uint8_t>(length >> (8u * i));
        }
        p[25] = directory ? 2 : 0;
        p[28] = p[31] = 1;
        p[32] = static_cast<uint8_t>(name.size());
        std::memcpy(p + 33, name.data(), name.size());
    };
    descriptor(16, 0);
    auto* pvd = descriptor(17, 1);
    pvd[129] = pvd[130] = 8;
    descriptor(18, 255);
    record(pvd + 156, std::string_view("\0", 1), base + 20, block, true, 1);
    record(sector(21), "DATA.BIN;1", base + 22, 3, false, 1);
    std::memcpy(sector(23), "GD!", 3);

    const auto path = root / "filesystem.gdi";
    {
        std::ofstream out(path, std::ios::binary);
        out << "3\n1 0 4 2352 one.bin 0\n2 1 0 2352 two.bin 0\n3 45000 4 2048 filesystem.bin 0\n";
    }
    auto index = [&]() -> std::expected<std::vector<qilin::GdFile>, std::string> {
        {
            std::ofstream out(root / "filesystem.bin", std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(cooked.data()), static_cast<std::streamsize>(cooked.size()));
            if (!out) return std::unexpected("cannot write synthetic disc");
        }
        auto disc = qilin::GdRom::open(path);
        if (!disc) return std::unexpected(disc.error());
        auto files = disc->files();
        if (files && !files->empty()) {
            const auto bytes = disc->read_file(files->front());
            if (bytes != std::vector<uint8_t>{'G', 'D', '!'}) return std::unexpected("wrong file data");
        }
        return files;
    };

    unsigned failed = 0;
    const auto valid = index();
    if (!valid || valid->size() != 1 || valid->front().path != "DATA.BIN" || valid->front().sector != base + 23) {
        ++failed;
        std::fprintf(stderr, "FAIL boot descriptor and extended attributes: %s\n", valid ? "wrong extent" : valid.error().c_str());
    }


    // Optional system-use bytes can follow an identifier and its padding.
    auto* root_record = pvd + 156;
    auto* entry = sector(21);
    const uint8_t entry_length = entry[0];
    entry[entry_length] = 0x53;
    entry[0] += 2;
    const auto with_system_use = index();
    if (!with_system_use || with_system_use->size() != 1) {
        ++failed;
        std::fprintf(stderr, "FAIL directory record with system-use data\n");
    }
    entry[0] = entry_length;
    entry[entry_length] = 0;

    const auto reject_field = [&](uint8_t& field, uint8_t invalid, const char* label, std::string_view diagnostic) {
        const uint8_t original = field;
        field = invalid;
        const auto result = index();
        field = original;
        if (result || !result.error().contains(diagnostic)) {
            ++failed;
            std::fprintf(stderr, "FAIL ISO record layout: %s\n", label);
        }
    };
    constexpr auto root_error = "malformed root directory record";
    reject_field(root_record[0], 36, "root record exceeds descriptor field", root_error);
    reject_field(root_record[32], 2, "root identifier has wrong length", root_error);
    reject_field(root_record[33], 1, "root identifier names parent", root_error);
    reject_field(root_record[25], 0x82, "root uses multiple extents", root_error);
    reject_field(root_record[25], 0x06, "root is associated data", root_error);
    reject_field(root_record[26], 1, "root has an interleaved unit size", root_error);
    reject_field(root_record[27], 1, "root has an interleave gap", root_error);
    reject_field(entry[entry_length - 1], 1, "identifier padding is nonzero", "malformed record");
    reject_field(entry[0], entry_length - 1, "identifier padding is missing", "malformed record");

    sector(21)[9] ^= 1;   // one byte of the big-endian extent copy
    const auto inconsistent = index();
    if (inconsistent || !inconsistent.error().contains("inconsistent endian copies")) {
        ++failed;
        std::fprintf(stderr, "FAIL file index accepted disagreeing extent copies\n");
    }
    sector(21)[9] ^= 1;
    pvd[130] = 4;
    const auto inconsistent_block = index();
    if (inconsistent_block || !inconsistent_block.error().contains("logical block size")) {
        ++failed;
        std::fprintf(stderr, "FAIL volume descriptor accepted disagreeing block sizes\n");
    }
    pvd[130] = 8;

    record(sector(21), "DATA.BIN;1", base + 31, 3, false, 1);
    const auto beyond = index();
    if (beyond || !beyond.error().contains("not on the disc")) {
        ++failed;
        std::fprintf(stderr, "FAIL file index should reject a missing extent\n");
    }

    // A directory can occupy more than one block, but one record stays in
    // one block. Give the last record more bytes than remain in its block.
    record(pvd + 156, std::string_view("\0", 1), base + 20, 2 * block, true, 1);
    for (size_t i = 0; i < 9; ++i) {
        auto* directory_entry = sector(21) + i * 220;
        record(directory_entry, "FILE" + std::to_string(i) + ";1", base + 24, 0, false, 0);
        directory_entry[0] = 220;
    }
    auto* last = sector(21) + 9 * 220;
    record(last, "LAST;1", base + 24, 0, false, 0);
    last[0] = 100;
    const auto across = index();
    if (across || !across.error().contains("malformed record")) {
        ++failed;
        std::fprintf(stderr, "FAIL directory record crosses a logical sector\n");
    }

    descriptor(17, 255);
    const auto no_primary = index();
    if (no_primary || !no_primary.error().contains("no primary descriptor")) {
        ++failed;
        std::fprintf(stderr, "FAIL volume descriptor set ended without a primary descriptor\n");
    }
    return failed;
}

#if defined(_WIN32)
// A disc in a folder too deep for Windows' 260 characters, given as the launcher gives it
// (\\?\C:\...): the tracks beside a .gdi and a .cue are found and read.
unsigned check_deep(const std::filesystem::path& root, const std::string& gdi, const std::string& cue) {
    namespace fs = std::filesystem;
    unsigned failed = 0;
    const auto wrong = [&](const std::string& what) {
        ++failed;
        std::fprintf(stderr, "FAIL deep folder: %s\n", what.c_str());
    };
    if (qilin::keep_long_form(L"\\\\?\\C:\\a", L"C:\\a\\one.bin") != fs::path(L"\\\\?\\C:\\a\\one.bin") ||
        qilin::keep_long_form(L"\\\\?\\UNC\\pc\\discs", L"\\\\pc\\discs\\one.bin") != fs::path(L"\\\\?\\UNC\\pc\\discs\\one.bin") ||
        qilin::keep_long_form(L"\\\\?\\C:\\a", L"\\\\?\\C:\\a\\one.bin") != fs::path(L"\\\\?\\C:\\a\\one.bin") ||
        qilin::keep_long_form(L"C:\\a", L"C:\\a\\one.bin") != fs::path(L"C:\\a\\one.bin"))
        wrong("a found path's form");

    const fs::path top = fs::path(L"\\\\?\\" + root.native()) / "deep";
    struct Cleanup { fs::path top; ~Cleanup() { std::error_code ec; fs::remove_all(top, ec); } } cleanup{top};
    fs::path folder = top;
    std::error_code ec;
    fs::create_directory(folder, ec);
    while (!ec && folder.native().size() < 300) {
        folder /= std::string(40, 'd');
        fs::create_directory(folder, ec);
    }
    if (ec) {
        wrong("cannot be made: " + ec.message());
        return failed;
    }
    for (const char* name : {"one.bin", "two.bin", "three.bin"}) fs::copy_file(root / name, folder / name, ec);
    for (const auto& [name, text] : {std::pair<const char*, const std::string&>{"disc.gdi", gdi}, {"disc.cue", cue}}) {
        std::ofstream(folder / name, std::ios::binary) << text;
        const auto disc = qilin::GdRom::open(folder / name);
        if (!disc) wrong(std::string(name) + ": " + disc.error());
        else if (!disc->read_audio(1, 1)) wrong(std::string(name) + ": the second track isn't read");
    }
    return failed;
}
#endif

} // namespace

int main(int argc,char** argv) {
    namespace fs=std::filesystem;
    if(argc!=2)return 2;
    const auto root=fs::absolute(argv[1]).lexically_normal();
    if(root.parent_path()!=fs::current_path() || !root.filename().string().starts_with("disc-text-"))return 2;
    fs::create_directories(root);
    struct Cleanup{fs::path root;~Cleanup(){std::error_code ec;fs::remove_all(root,ec);}}cleanup{root};
    for(const char* name:{"one.bin","two.bin","three.bin"}){std::ofstream file(root/name,std::ios::binary);file.seekp(2351);file.put(0);}
    const std::string gdi="3\n1 0 4 2352 one.bin 0\n2 1 0 2352 two.bin 0\n3 45000 4 2352 three.bin 0\n";
    const std::string cue="REM SINGLE-DENSITY AREA\nFILE \"one.bin\" BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n"
        "FILE \"two.bin\" BINARY\nTRACK 02 AUDIO\nINDEX 01 00:00:00\nREM HIGH-DENSITY AREA\n"
        "FILE \"three.bin\" BINARY\nTRACK 03 MODE1/2352\nINDEX 01 00:00:00\n";
    unsigned failed=0;
    const auto check=[&](const char* name,const std::string& text,bool valid){
        const auto path=root/name;
        {std::ofstream file(path,std::ios::binary|std::ios::trunc);file.write(text.data(),std::streamsize(text.size()));}
        const auto disc=qilin::GdRom::open(path);
        if(bool(disc)!=valid){++failed;std::fprintf(stderr,"FAIL %s: %s\n",name,disc?"accepted":disc.error().c_str());}
    };
    check("plain.gdi",gdi,true);check("plain.cue",cue,true);
    {
        std::array<char, 2352> sector{};
        std::ofstream bin(root / "combined.bin", std::ios::binary);
        for (char marker : {char(10), char(11), char(22), char(33)}) {
            sector.fill(0);
            if (marker == 10 || marker == 33) {
                for (size_t i = 1; i < 11; ++i) sector[i] = static_cast<char>(0xFF);
                // MSF 00:02:00 for sector 0, 10:02:00 for sector 45000.
                sector[12] = marker == 33 ? 0x10 : 0;
                sector[13] = 2;
                sector[15] = 1;
                sector[16] = marker;
            } else {
                sector[0] = marker;
            }
            bin.write(sector.data(), sector.size());
        }
    }
    const std::string combined =
        "REM SINGLE-DENSITY AREA\nFILE \"combined.bin\" BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n"
        "TRACK 02 AUDIO\nINDEX 00 00:00:01\nINDEX 01 00:00:02\nREM HIGH-DENSITY AREA\n"
        "TRACK 03 MODE1/2352\nINDEX 01 00:00:03\n";
    check("combined.cue", combined, true);
    if (const auto disc = qilin::GdRom::open(root / "combined.cue")) {
        const auto& track = disc->tracks;
        const auto audio = disc->read_audio(1, 2);
        std::array<uint8_t, 2048> data{};
        const bool data_ok = disc->read(45000, 1, data) && data[0] == 33;
        if (track[0].sectors != 1 || track[1].file_offset != 2352 ||
            !(track[1].index1() == 2 && track[1].start == 1) || track[2].file_offset != 7056 ||
            !audio || audio->size() != 2352 || (*audio)[0] != 11 || (*audio)[1176] != 22 || !data_ok) {
            ++failed;
            std::fprintf(stderr, "FAIL shared BIN offsets, pregap, or sector reads\n");
        }
    }
    {
        std::ifstream raw(root / "combined.bin", std::ios::binary);
        std::ofstream bin(root / "mixed-sector.bin", std::ios::binary);
        std::array<char, 2048> cooked{};
        cooked[0] = 10;
        bin.write(cooked.data(), cooked.size());
        raw.seekg(2352);
        bin << raw.rdbuf();
    }
    auto mixed_sector = combined;
    mixed_sector.replace(mixed_sector.find("combined.bin"), 12, "mixed-sector.bin");
    mixed_sector.replace(mixed_sector.find("MODE1/2352"), 10, "MODE1/2048");
    check("mixed-sector.cue", mixed_sector, true);
    if (const auto disc = qilin::GdRom::open(root / "mixed-sector.cue")) {
        std::array<uint8_t, 2048> data{};
        if (disc->tracks[1].file_offset != 2048 || disc->tracks[2].file_offset != 6752 ||
            !disc->read(45000, 1, data) || data[0] != 33) {
            ++failed;
            std::fprintf(stderr, "FAIL tracks with different sector sizes in one BIN\n");
        }
    }
    auto overlapping = combined;
    overlapping.replace(overlapping.find("INDEX 01 00:00:03"), 17, "INDEX 01 00:00:01");
    check("overlapping.cue", overlapping, false);
    auto past_end = combined;
    past_end.replace(past_end.find("INDEX 01 00:00:03"), 17, "INDEX 01 00:00:04");
    check("past-end.cue", past_end, false);
    {
        std::ofstream audio(root / "pregap.bin", std::ios::binary);
        audio.put(11);
        audio.seekp(2352);
        audio.put(22);
        audio.seekp(4703);
        audio.put(0);
    }
    std::string pregap = cue;
    pregap.replace(pregap.find("two.bin"), 7, "pregap.bin");
    const auto audio_index = pregap.find("INDEX 01", pregap.find("TRACK 02"));
    pregap.replace(audio_index, 17, "INDEX 00 00:00:00\nINDEX 01 00:00:01");
    check("pregap.cue", pregap, true);
    const auto indexes = [&](std::string_view marks) {
        std::string sheet = pregap;
        const auto end = sheet.find("REM HIGH-DENSITY AREA", audio_index);
        return sheet.replace(audio_index, end - audio_index, marks);
    };
    check("sub-index.cue", indexes("INDEX 01 00:00:00\nINDEX 02 00:00:01\n"), true);
    check("backward-pregap.cue", indexes("INDEX 00 00:00:01\nINDEX 01 00:00:00\n"), false);
    check("sub-index-before-start.cue", indexes("INDEX 02 00:00:00\nINDEX 01 00:00:01\n"), false);
    check("skipped-sub-index.cue", indexes("INDEX 01 00:00:00\nINDEX 03 00:00:01\n"), false);
    check("duplicate-sub-index.cue", indexes("INDEX 01 00:00:00\nINDEX 02 00:00:01\nINDEX 02 00:00:01\n"), false);
    check("backward-sub-index.cue", indexes("INDEX 01 00:00:01\nINDEX 02 00:00:00\n"), false);
    if (const auto disc = qilin::GdRom::open(root / "pregap.cue")) {
        const auto audio = disc->read_audio(1, 2);
        if (disc->tracks[1].index1() != 2 || !audio || audio->size() != 2352 ||
            (*audio)[0] != 11 || (*audio)[1176] != 22) {
            ++failed;
            std::fprintf(stderr, "FAIL pregap.cue: track start or stored pregap samples\n");
        }
    }
    check("duplicate-index.cue", std::string(cue).insert(cue.find("INDEX 01"), "INDEX 01 00:00:00\n"), false);
    check("duplicate-pregap.cue", std::string(cue).insert(cue.find("INDEX 01"),
          "INDEX 00 00:00:00\nINDEX 00 00:00:00\n"), false);
    auto missing_index = cue;
    auto marker = missing_index.find("INDEX 01", missing_index.find("TRACK 02"));
    missing_index.erase(marker, missing_index.find('\n', marker) + 1 - marker);
    check("missing-middle-index.cue", missing_index, false);
    missing_index = cue;
    missing_index.erase(missing_index.rfind("INDEX 01"));
    check("missing-last-index.cue", missing_index, false);
    check("bad-index-time.cue", std::string(cue).replace(cue.find("00:00:00"), 8, "00:00:75"), false);
    check("index-outside-track.cue", std::string(cue).replace(cue.find("00:00:00"), 8, "00:00:01"), false);
    check("extra-index-field.cue", std::string(cue).replace(cue.find("00:00:00"), 8, "00:00:00 extra"), false);
    fs::copy_file(root / "one.bin", root / "Cue Track One.bin");
    const auto first_track = cue.find("\"one.bin\"");
    check("unquoted.cue", std::string(cue).replace(first_track, 9, "one.bin"), true);
    check("unquoted-spaces.cue", std::string(cue).replace(first_track, 9, "Cue Track One.bin"), true);
    check("quoted-spaces.cue", std::string(cue).replace(first_track, 9, "\"Cue Track One.bin\""), true);
    check("no-separator.cue", std::string(cue).replace(first_track, 10, "\"one.bin\""), false);
    check("unclosed-file.cue", std::string(cue).replace(first_track, 9, "\"one.bin"), false);
    check("extra-file-field.cue", std::string(cue).replace(first_track, 9, "\"one.bin\" EXTRA"), false);
    check("unsupported-file.cue", std::string(cue).replace(cue.find("BINARY"), 6, "WAVE"), false);
    fs::create_directory(root / "Tracks");
    fs::copy_file(root / "three.bin", root / "Tracks" / "Data.Bin");
    check("windows-path.gdi", std::string(gdi).replace(gdi.find("three.bin"), 9, "Tracks\\Data.Bin"), true);
    check("windows-path.cue", std::string(cue).replace(cue.find("three.bin"), 9, "Tracks\\Data.Bin"), true);
    check("case-path.gdi", std::string(gdi).replace(gdi.find("three.bin"), 9, "tracks/DATA.bin"), true);
    check("case-path.cue", std::string(cue).replace(cue.find("three.bin"), 9, "tracks/DATA.bin"), true);
    if (!fs::exists(root / "Tracks" / "data.bin")) {
        fs::copy_file(root / "three.bin", root / "Tracks" / "data.bin");
        check("ambiguous.gdi", std::string(gdi).replace(gdi.find("three.bin"), 9, "Tracks/DATA.BIN"), false);
        check("exact.gdi", std::string(gdi).replace(gdi.find("three.bin"), 9, "Tracks/Data.Bin"), true);
    }
    const std::string mixed_cue = "rem single-density area\nfile \"one.bin\" binary\ntrack 01 mode1/2352\nindex 01 00:00:00\n"
        "FiLe \"two.bin\" BiNaRy\nTrAcK 02 AuDiO\nInDeX 01 00:00:00\nReM HiGh-DeNsItY ArEa\n"
        "file \"three.bin\" binary\ntrack 03 mode1/2352\nindex 01 00:00:00\n";
    check("mixed-keywords.cue", mixed_cue, true);
    check("metadata.cue", "TITLE \"Test disc\"\nPERFORMER \"Test artist\"\nSONGWRITER \"Test writer\"\n"
          "CDTEXTFILE \"test.cdt\"\n" + cue, true);
    check("density-order.cue", cue + "REM SINGLE-DENSITY AREA\nFILE \"one.bin\" BINARY\n"
          "TRACK 04 AUDIO\nINDEX 01 00:00:00\n", false);
    fs::copy_file(root / "one.bin", root / "track one.bin");
    const auto name_at = gdi.find("one.bin");
    check("unquoted-spaces.gdi", std::string(gdi).replace(name_at, 7, "track one.bin"), true);
    check("quoted-spaces.gdi", std::string(gdi).replace(name_at, 7, "\"track one.bin\""), true);
    check("bad-adjacent-offset.gdi", std::string(gdi).replace(name_at, 9, "\"one.bin\"0"), false);
    check("bom.gdi","\xEF\xBB\xBF"+gdi,true);check("bom.cue","\xEF\xBB\xBF"+cue,true);
    check("inner.gdi","\n\xEF\xBB\xBF"+gdi,false);check("inner.cue","\n\xEF\xBB\xBF"+cue,false);
    check("far.gdi","4"+gdi.substr(1) + "4 4294967295 4 2352 one.bin 0\n",false);
    check("bad-keyword.cue","REMARK invalid\n"+cue,false);
    check("bad-track.cue",std::string(cue).replace(cue.find("TRACK"),5,"TRACKED"),false);
    check("extra-track-field.cue",std::string(cue).replace(cue.find("MODE1/2352"),10,"MODE1/2352 extra"),false);
    check("bad-quote.gdi",std::string(gdi).replace(gdi.find("one.bin"),7,"\"one.bin"),false);
    check("large.gdi",gdi+std::string(1024*1024, '\n'),false);
    {
        std::ofstream shared(root/"shared.bin",std::ios::binary);
        shared.put(11);
        shared.seekp(2352);
        shared.put(22);
        shared.seekp(4703);
        shared.put(0);
    }
    {
        std::ofstream cooked(root / "shared-cooked.bin", std::ios::binary);
        cooked.seekp(4095);
        cooked.put(0);
    }
    check("same-offset.gdi", "4\n1 0 4 2352 one.bin 0\n2 1 0 2352 two.bin 0\n"
          "3 45000 4 2048 shared-cooked.bin 0\n4 45002 4 2048 ./SHARED-COOKED.BIN 0\n", false);
    check("shared.gdi","3\n1 0 4 2352 shared.bin 0\n2 1 0 2352 ./SHARED.BIN 2352\n3 45000 4 2352 three.bin 0\n",true);
    if (const auto shared = qilin::GdRom::open(root/"shared.gdi")) {
        if (shared->tracks[0].sectors != 1 || shared->tracks[1].sectors != 1) ++failed;
        const auto track = shared->read_audio(1, 1);
        if (!track || track->front() != 22) ++failed;
    }
    failed += check_iso(root);
#if defined(_WIN32)
    failed += check_deep(root, gdi, cue);
#endif
    return failed?1:0;
}
