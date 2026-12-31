// Runtime code: no std::format.
#include "drive.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <condition_variable>
#include <exception>
#include <limits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <string_view>
#include <mutex>
#include <thread>

#include "gdrom.hpp"
#include "json.hpp"
#include "path.hpp"
#include "sha256.hpp"
#include "system.hpp"

namespace shinobi {

namespace {

constexpr uint32_t kHighDensity = 45000;
constexpr uint32_t kSector = 2048;

// One speculative batch and one staging batch per image. This thread uses
// a separate disc reader so demand I/O and CD audio never share its files
// or decompression state. Only submission and completed copies take the lock.
class ReadAhead {
public:
    explicit ReadAhead(const qilin::GdRom& disc)
        : disc_(disc), cached_(kMaxBytes), staging_(kMaxBytes), thread_([this] { run(); }) {}
    ~ReadAhead() {
        {
            const std::lock_guard held(mutex_);
            stopping_ = true;
        }
        changed_.notify_one();
        thread_.join();
    }

    void request(uint32_t sector, uint32_t count) {
        if (!count) return;
        const std::lock_guard held(mutex_);
        // Keep partially consumed windows. Also keep a failed window until
        // the stream moves past it so speculative errors aren't retried.
        if (state_ != State::idle && covers(sector, 1)) return;
        ++generation_;
        sector_ = sector;
        count_ = std::min(count, Drive::kStreamBatchSectors);
        state_ = State::queued;
        changed_.notify_one();
    }

    bool copy(uint32_t sector, uint32_t count, uint8_t* out) {
        if (!count) return false;
        const std::lock_guard held(mutex_);
        if (state_ != State::ready || !covers(sector, count)) return false;
        std::memcpy(out, cached_.data() + size_t{sector - sector_} * kSector, size_t{count} * kSector);
        return true;
    }

    void discard() {
        const std::lock_guard held(mutex_);
        ++generation_;
        state_ = State::idle;
    }

private:
    static constexpr size_t kMaxBytes = size_t{Drive::kStreamBatchSectors} * kSector;
    enum class State { idle, queued, reading, ready, failed };
    qilin::GdRom disc_;
    std::vector<uint8_t> cached_, staging_;
    std::mutex mutex_;
    std::condition_variable changed_;
    uint64_t generation_ = 0;
    uint32_t sector_ = 0, count_ = 0;
    State state_ = State::idle;
    bool stopping_ = false;
    std::thread thread_;

    bool covers(uint32_t sector, uint32_t count) const {
        return sector >= sector_ && uint64_t{sector - sector_} + count <= count_;
    }

    void run() {
        std::unique_lock held(mutex_);
        for (;;) {
            changed_.wait(held, [&] { return stopping_ || state_ == State::queued; });
            if (stopping_) return;
            const auto generation = generation_;
            const uint32_t sector = sector_, count = count_;
            state_ = State::reading;
            held.unlock();
            const size_t bytes = size_t{count} * kSector;
            bool ok = false;
            try {
                ok = disc_.read(sector, count, {staging_.data(), bytes}).has_value();
            } catch (const std::exception&) {
                // Speculative I/O must not stop normal demand reads.
            }
            held.lock();
            if (generation != generation_) continue;
            if (ok) cached_.swap(staging_);
            state_ = ok ? State::ready : State::failed;
        }
    }
};

// ---- the image: the disc reader over the player's dump ----
class ImageDrive final : public Drive {
public:
    explicit ImageDrive(qilin::GdRom disc) : disc_(std::move(disc)) {}
    bool read(uint32_t sector, uint8_t* out) override { return read_many(sector, 1, out); }
    bool read_many(uint32_t sector, uint32_t count, uint8_t* out) override {
        auto ok = disc_.read(sector, count, std::span<uint8_t>(out, size_t{count} * kSector));
        if (!ok) error_ = ok.error();
        return ok.has_value();
    }
    std::vector<DriveTrack> tracks() const override {
        std::vector<DriveTrack> t;
        for (const qilin::GdTrack& g : disc_.tracks) t.push_back({g.number, g.data, g.high_density, g.index1(), g.end_with_postgap() - g.index1()});
        return t;
    }
    const qilin::GdRom* image() const override { return &disc_; }

    void prefetch(uint32_t sector, uint32_t count) override {
        if (!count || read_ahead_unavailable_) return;
        if (!ahead_) {
            try {
                ahead_ = std::make_unique<ReadAhead>(disc_);
            } catch (const std::exception& e) {
                // Streams still read, on demand: said once, so a slow load has its reason.
                std::fprintf(stderr, "%s: the disc's read-ahead can't start (%s): streams are read as they are asked for\n", qilin::rt::app_name(),
                             e.what());
                read_ahead_unavailable_ = true;
                return;
            }
        }
        ahead_->request(sector, count);
    }
    bool read_prefetched(uint32_t sector, uint32_t count, uint8_t* out) override {
        return ahead_ && ahead_->copy(sector, count, out);
    }
    void discard_prefetch() override {
        if (ahead_) ahead_->discard();
    }

private:
    qilin::GdRom disc_;
    std::unique_ptr<ReadAhead> ahead_;
    bool read_ahead_unavailable_ = false;
};

// ---- a folder, as an ISO 9660 file system built in memory ----
// Layout from sector 45000: IP.BIN (16 sectors), the primary volume
// descriptor, the terminator, the two path tables (one sector each), the
// directories (each in whole sectors, records never across a sector's end)
// and the files, each from a sector of its own. ECMA-119's structures; dates
// are 2000-11-30, the disc's own.
struct Entry {
    std::string name;  // ISO name: "NAME.EXT;1" for a file, "NAME" for a directory
    std::filesystem::path path;
    bool dir = false;
    uint32_t size = 0;    // bytes (a directory's: its sectors * 2048)
    uint32_t sector = 0;  // its extent
    std::vector<size_t> children;  // directories: indices into the entries
    size_t parent = 0;
    unsigned number = 0;  // directories: path table number (from 1)
};

void both16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v), p[1] = uint8_t(v >> 8), p[2] = uint8_t(v >> 8), p[3] = uint8_t(v); }
void both32(uint8_t* p, uint32_t v) {
    for (int k = 0; k < 4; ++k) p[k] = uint8_t(v >> (8 * k)), p[7 - k] = uint8_t(v >> (8 * k));
}
void le32(uint8_t* p, uint32_t v) {
    for (int k = 0; k < 4; ++k) p[k] = uint8_t(v >> (8 * k));
}
void be32(uint8_t* p, uint32_t v) {
    for (int k = 0; k < 4; ++k) p[3 - k] = uint8_t(v >> (8 * k));
}
void le16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v), p[1] = uint8_t(v >> 8); }
void be16(uint8_t* p, uint16_t v) { p[1] = uint8_t(v), p[0] = uint8_t(v >> 8); }
constexpr uint8_t kDate[7] = {100, 11, 30, 0, 0, 0, 0};  // years since 1900, month, day, h, m, s, GMT offset

size_t record_size(const std::string& name) { return (33 + name.size() + 1) & ~size_t{1}; }

class FolderDrive final : public Drive {
public:
    bool build(const std::filesystem::path& folder, std::string& why) {
        std::ifstream ip(find_any_case(folder, "IP.BIN"), std::ios::binary);
        if (!ip) return why = "no IP.BIN in " + qilin::utf8_path(folder), false;
        ip_.resize(16 * kSector);
        if (!ip.read(reinterpret_cast<char*>(ip_.data()), static_cast<std::streamsize>(ip_.size())) ||
            ip.peek() != std::char_traits<char>::eof() || ip.bad()) return why = "IP.BIN isn't 32 KB", false;
        Entry root;
        root.path = folder, root.dir = true;
        entries_.push_back(std::move(root));
        if (!scan(0, 1, why)) return false;
        // Directories in path table order: breadth first.
        std::vector<size_t> order{0};
        for (size_t k = 0; k < order.size(); ++k)
            for (size_t c : entries_[order[k]].children)
                if (entries_[c].dir) order.push_back(c);
        if (order.size() > UINT16_MAX) return why = "too many directories for the ISO path tables", false;
        for (size_t k = 0; k < order.size(); ++k) entries_[order[k]].number = static_cast<unsigned>(k + 1);
        dirs_ = order;
        build_path_tables();
        path_sectors_ = static_cast<uint32_t>((path_l_.size() + kSector - 1) / kSector);
        uint32_t next = kHighDensity + 18 + 2 * path_sectors_;
        for (size_t d : dirs_) {
            Entry& e = entries_[d];
            size_t used = 0, sectors = 1;
            for (const std::string& n : {std::string(1, '\0'), std::string(1, '\1')}) used += record_size(n);
            for (size_t c : e.children) {
                const size_t r = record_size(entries_[c].name);
                if (used + r > kSector) ++sectors, used = 0;
                used += r;
            }
            e.sector = next, e.size = static_cast<uint32_t>(sectors * kSector);
            next += static_cast<uint32_t>(sectors);
        }
        metadata_end_ = next;
        // The files at the sectors the disc has them (disc.json, written by qilin extract): the game
        // reads some by sector numbers of its own, not through the file system (IMAGES/LOADING.TGA
        // at 293133), so a layout of the port's own would hand it the wrong file.
        std::map<std::string, std::pair<uint32_t, uint32_t>> layout;
        if (!read_layout(folder, layout, why)) return false;
        std::set<std::string> matched;
        for (Entry& e : entries_)
            if (!e.dir) {
                const auto path = e.path.lexically_relative(folder).generic_u8string();
                const std::string rel = upper(std::string(reinterpret_cast<const char*>(path.data()), path.size()));
                const auto it = layout.find(rel);
                if (it == layout.end()) return why = rel + " is in the folder but not on the disc (disc.json)", false;
                matched.insert(it->first);
                if (it->second.second != e.size)
                    return why = rel + " isn't the size the disc has (" + std::to_string(e.size) + " bytes, the disc " +
                                 std::to_string(it->second.second) + ")", false;
                e.sector = it->second.first;
                if (e.sector < next) return why = rel + ": its sector on the disc is among the file system's own", false;
                const uint64_t end = uint64_t(e.sector) + (uint64_t(e.size) + kSector - 1) / kSector;
                if (end > UINT32_MAX) return why = rel + ": its extent exceeds the sector address range", false;
                if (e.size) {
                    const auto after = files_.lower_bound(e.sector);
                    if (after != files_.end() && end > after->first)
                        return why = rel + ": overlapping file extents in disc.json", false;
                    if (after != files_.begin()) {
                        const Entry& before = entries_[std::prev(after)->second];
                        const uint64_t previous_end = uint64_t(before.sector) + (uint64_t(before.size) + kSector - 1) / kSector;
                        if (previous_end > e.sector) return why = rel + ": overlapping file extents in disc.json", false;
                    }
                    files_.emplace(e.sector, &e - entries_.data());
                }
                end_ = std::max(end_, static_cast<uint32_t>(end));
            }
        // And the other way: a file the disc has but the folder lost (deleted, or an extraction cut
        // short) would be read by sector as zeros, without a word. A development run may stage only
        // some of the files (a test machine's upload limit, docs/runtime.md): QILIN_PARTIAL_DISC=1
        // allows that, and says how many are missing.
        size_t missing = 0;
        std::string first_missing;
        for (const auto& [name, extent] : layout)
            if (!matched.contains(name) && !missing++) first_missing = name;
        if (missing) {
            // Set and not 0, as the other switches read (QILIN_PARTIAL_DISC=0 allowed it too).
            const char* partial = std::getenv("QILIN_PARTIAL_DISC");
            if (!partial || !*partial || *partial == '0')
                return why = first_missing + " is on the disc (disc.json) but not in the folder" +
                             (missing > 1 ? " (and " + std::to_string(missing - 1) + " more)" : std::string()) +
                             "; QILIN_PARTIAL_DISC=1 runs a partly staged disc, its missing files read as zeros",
                       false;
            std::fprintf(stderr, "%s: QILIN_PARTIAL_DISC: %zu of the disc's files aren't in the folder (%s first): they read as zeros\n",
                         qilin::rt::app_name(), missing, first_missing.c_str());
        }
        end_ = std::max(end_, next);
        fill_path_table(path_l_, false);
        fill_path_table(path_m_, true);
        return true;
    }

    bool read(uint32_t sector, uint8_t* out) override { return read_many(sector, 1, out); }

    bool read_many(uint32_t sector, uint32_t count, uint8_t* out) override {
        if (!count) return true;
        if (sector < kHighDensity || sector >= end_) return missing_sector(sector);
        if (count > end_ - sector) return missing_sector(end_);
        while (count && sector < metadata_end_) {
            read_metadata(sector, out);
            ++sector;
            --count;
            out += kSector;
        }
        while (count) {
            const auto after = files_.upper_bound(sector);
            uint32_t run = after == files_.end() ? count : std::min(count, after->first - sector);
            const Entry* file = nullptr;
            uint64_t offset = 0;
            if (after != files_.begin()) {
                const Entry& candidate = entries_[std::prev(after)->second];
                offset = uint64_t(sector - candidate.sector) * kSector;
                if (offset < candidate.size) {
                    file = &candidate;
                    const uint64_t available = candidate.size - offset;
                    run = std::min(run, static_cast<uint32_t>((available + kSector - 1) / kSector));
                }
            }
            const size_t output = size_t{run} * kSector;
            const size_t payload = file ? static_cast<size_t>(std::min<uint64_t>(file->size - offset, output)) : 0;
            if (file && !read_file_run(*file, offset, out, payload)) return false;
            if (payload < output) std::memset(out + payload, 0, output - payload);
            sector += run;
            count -= run;
            out += output;
        }
        return true;
    }

    std::vector<DriveTrack> tracks() const override {
        // The single-density area's two tracks (data, then the warning's audio) aren't served;
        // they are listed so the table of contents has the disc's shape.
        return {{1, true, false, 0, 300}, {2, false, false, 300, 4000}, {3, true, true, kHighDensity, end_ - kHighDensity}};
    }

private:
    bool missing_sector(uint32_t sector) {
        error_ = "sector " + std::to_string(sector) + " isn't on the disc";
        return false;
    }

    void read_metadata(uint32_t sector, uint8_t* out) const {
        std::memset(out, 0, kSector);
        const uint32_t k = sector - kHighDensity;
        if (k < 16) { std::memcpy(out, ip_.data() + size_t{k} * kSector, kSector); return; }
        if (k == 16) { volume_descriptor(out); return; }
        if (k == 17) { out[0] = 255, std::memcpy(out + 1, "CD001", 5), out[6] = 1; return; }
        if (k >= 18 && k < 18 + 2 * path_sectors_) {
            const bool big = k >= 18 + path_sectors_;
            const auto& table = big ? path_m_ : path_l_;
            const size_t offset = size_t(k - 18 - (big ? path_sectors_ : 0)) * kSector;
            std::memcpy(out, table.data() + offset, std::min<size_t>(kSector, table.size() - offset));
            return;
        }
        for (size_t d : dirs_) {
            const Entry& e = entries_[d];
            if (sector >= e.sector && sector < e.sector + e.size / kSector) {
                directory(e, sector - e.sector, out);
                return;
            }
        }
    }

    bool read_file_run(const Entry& f, uint64_t offset, uint8_t* out, size_t n) {
        // The file read last stays open, positioned after it: the drive reads a file's sectors
        // one after another, so that is one open and no seeks for the run.
        if (&f != open_entry_) {
            open_ = std::ifstream(f.path, std::ios::binary);
            open_entry_ = &f, open_at_ = UINT64_MAX;
        }
        if (open_at_ != offset) open_.clear(), open_.seekg(static_cast<std::streamoff>(offset));
        open_.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(n));
        if (!open_) {
            open_ = std::ifstream(), open_entry_ = nullptr;
            return error_ = "cannot read " + qilin::utf8_path(f.path), false;
        }
        open_at_ = offset + n;
        return true;
    }

    static std::string upper(std::string t) {
        for (char& ch : t)
            if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
        return t;
    }

    // A file in dir named name (upper case) in any case, as scan() skips IP.BIN and DISC.JSON and
    // the game finds its own files: a copy made on a system that lowers names (ip.bin) is the same
    // disc on a case-sensitive file system too. The exact name is preferred when it is there.
    static std::filesystem::path find_any_case(const std::filesystem::path& dir, std::string_view name) {
        const std::filesystem::path exact = dir / std::string(name);
        std::error_code ec;
        if (std::filesystem::is_regular_file(exact, ec)) return exact;
        for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            if (upper(qilin::utf8_path(it->path().filename())) == name) return it->path();
        return exact;
    }

    // disc.json beside the folder (qilin extract --out <folder> writes it there) or in it: each
    // file's path, sector and size. Only those three fields of its "files" list are read.
    static bool read_layout(const std::filesystem::path& folder, std::map<std::string, std::pair<uint32_t, uint32_t>>& out,
                            std::string& why) {
        std::ifstream in(find_any_case(folder, "DISC.JSON"), std::ios::binary | std::ios::ate);
        if (!in) in.open(find_any_case(folder.parent_path(), "DISC.JSON"), std::ios::binary | std::ios::ate);
        if (!in)
            return why = "no disc.json beside " + qilin::utf8_path(folder) +
                         " (qilin extract writes it; the files' sectors must be the disc's)", false;
        const auto length = in.tellg();
        if (length < 0 || length > 16 * 1024 * 1024) return why = "disc.json is too large or unreadable", false;
        std::string text(static_cast<size_t>(length), '\0');
        if (!in.seekg(0) || !in.read(text.data(), static_cast<std::streamsize>(text.size())))
            return why = "cannot read disc.json", false;
        using namespace qilin::launcher;
        std::string_view json_text = text;
        if (json_text.starts_with("\xEF\xBB\xBF")) json_text.remove_prefix(3);
        const auto doc = json::parse(json_text);
        if (!doc) return why = "disc.json: " + doc.error(), false;
        const json::Value* files = doc->find("files");
        if (!files || !files->is_array()) return why = "disc.json has no file list", false;
        const auto number = [](const json::Value* field, uint32_t& value) {
            if (!field || !field->is_number() || field->number < 0 || field->number > UINT32_MAX ||
                field->number != std::floor(field->number)) return false;
            value = static_cast<uint32_t>(field->number);
            return true;
        };
        for (const json::Value& file : files->items) {
            const auto path = file.string_or("path", "");
            uint32_t sector = 0, size = 0;
            if (path.empty() || path.find('\0') != std::string_view::npos ||
                !number(file.find("sector"), sector) || !number(file.find("size"), size))
                return why = "disc.json: invalid path, sector or size", false;
            if (!out.emplace(upper(std::string(path)), std::pair{sector, size}).second)
                return why = "disc.json: duplicate file path", false;
        }
        if (out.empty()) return why = "disc.json lists no files", false;
        return true;
    }

    bool scan(size_t dir, unsigned depth, std::string& why) {
        if (depth > 8) return why = "extracted disc exceeds eight directory levels", false;
        std::error_code ec;
        std::vector<std::filesystem::directory_entry> list;
        for (std::filesystem::directory_iterator it(entries_[dir].path, ec), end; !ec && it != end; it.increment(ec))
            list.push_back(*it);
        if (ec) return why = "cannot list " + qilin::utf8_path(entries_[dir].path), false;
        std::vector<Entry> kids;
        for (const auto& de : list) {
            const std::string name = upper(qilin::utf8_path(de.path().filename()));
            if (dir == 0 && (name == "IP.BIN" || name == "DISC.JSON")) continue;  // the system area; the layout
            Entry e;
            const auto status = de.status(ec);
            if (ec) return why = "cannot inspect " + qilin::utf8_path(de.path()), false;
            e.name = name, e.path = de.path(), e.dir = std::filesystem::is_directory(status);
            if (!e.dir) {
                if (!std::filesystem::is_regular_file(status)) return why = "not a regular file: " + qilin::utf8_path(de.path()), false;
                const auto size = de.file_size(ec);
                if (ec || size > 0xFFFFFFFFu) return why = "cannot size " + qilin::utf8_path(de.path()), false;
                e.size = static_cast<uint32_t>(size);
                e.name += ";1";
            }
            if (record_size(e.name) > 254)
                return why = "file name is too long for an ISO directory record: " + name, false;
            kids.push_back(std::move(e));
        }
        std::sort(kids.begin(), kids.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
        if (std::adjacent_find(kids.begin(), kids.end(), [](const Entry& a, const Entry& b) { return a.name == b.name; }) != kids.end())
            return why = "duplicate ISO name in " + qilin::utf8_path(entries_[dir].path), false;
        for (Entry& e : kids) {
            e.parent = dir;
            entries_.push_back(std::move(e));
            entries_[dir].children.push_back(entries_.size() - 1);
        }
        for (size_t c : std::vector<size_t>(entries_[dir].children))
            if (entries_[c].dir && !scan(c, depth + 1, why)) return false;
        return true;
    }

    void build_path_tables() {
        for (size_t d : dirs_) {
            const Entry& e = entries_[d];
            const std::string id = d == 0 ? std::string(1, '\0') : e.name;
            const uint16_t parent = static_cast<uint16_t>(d == 0 ? 1 : entries_[e.parent].number);
            for (int m = 0; m < 2; ++m) {
                std::vector<uint8_t>& t = m ? path_m_ : path_l_;
                const size_t at = t.size();
                t.resize(at + 8 + ((id.size() + 1) & ~size_t{1}));
                t[at] = static_cast<uint8_t>(id.size());
                if (m) be32(&t[at + 2], 0), be16(&t[at + 6], parent);
                else le32(&t[at + 2], 0), le16(&t[at + 6], parent);
                std::memcpy(&t[at + 8], id.data(), id.size());
            }
        }
    }
    // The directories' sectors are known only once laid out: the path tables are completed then.
    void fill_path_table(std::vector<uint8_t>& t, bool m) const {
        size_t at = 0;
        for (size_t d : dirs_) {
            if (m) be32(&t[at + 2], entries_[d].sector);
            else le32(&t[at + 2], entries_[d].sector);
            at += 8 + ((t[at] + 1) & ~size_t{1});
        }
    }

    void record(uint8_t* p, const Entry& e, const std::string& name) const {
        const size_t n = record_size(name);
        p[0] = static_cast<uint8_t>(n);
        both32(p + 2, e.sector);
        both32(p + 10, e.size);
        std::memcpy(p + 18, kDate, 7);
        p[25] = e.dir ? 2 : 0;
        both16(p + 28, 1);
        p[32] = static_cast<uint8_t>(name.size());
        std::memcpy(p + 33, name.data(), name.size());
    }

    void directory(const Entry& e, uint32_t index, uint8_t* out) const {
        size_t sector = 0, used = 0;
        const auto put = [&](const Entry& of, const std::string& name) {
            const size_t r = record_size(name);
            if (used + r > kSector) ++sector, used = 0;
            if (sector == index) record(out + used, of, name);
            used += r;
        };
        put(e, std::string(1, '\0'));
        put(entries_[e.parent], std::string(1, '\1'));
        for (size_t c : e.children) put(entries_[c], entries_[c].name);
    }

    void volume_descriptor(uint8_t* out) const {
        out[0] = 1;
        std::memcpy(out + 1, "CD001", 5);
        out[6] = 1;
        std::memset(out + 8, ' ', 32);
        std::memset(out + 40, ' ', 32);
        // The volume's name: the port's (MSR, WHEELER). The game finds its files by their names.
        for (size_t i = 0; i < 32 && qilin::rt::app_name()[i]; ++i)
            out[40 + i] = static_cast<uint8_t>(std::toupper(static_cast<unsigned char>(qilin::rt::app_name()[i])));
        both32(out + 80, end_);
        both16(out + 120, 1);
        both16(out + 124, 1);
        both16(out + 128, kSector);
        both32(out + 132, static_cast<uint32_t>(path_l_.size()));
        le32(out + 140, kHighDensity + 18);
        be32(out + 148, kHighDensity + 18 + path_sectors_);
        record(out + 156, entries_[0], std::string(1, '\0'));
        std::memset(out + 190, ' ', 623);
        out[881] = 1;
    }

    std::vector<uint8_t> ip_;
    std::vector<Entry> entries_;
    std::vector<size_t> dirs_;
    std::vector<uint8_t> path_l_, path_m_;
    std::map<uint32_t, size_t> files_;  // first sector -> entry
    uint32_t end_ = 0, metadata_end_ = 0, path_sectors_ = 1;
    std::ifstream open_;                  // the file read last (read)
    const Entry* open_entry_ = nullptr;   // its entry
    uint64_t open_at_ = 0;                // where it is positioned
};

}  // namespace

bool Drive::read_many(uint32_t sector, uint32_t count, uint8_t* out) {
    if (uint64_t{sector} + count > (uint64_t{1} << 32)) {
        error_ = "the sector range overflows the disc address";
        return false;
    }
    for (uint32_t i = 0; i < count; ++i)
        if (!read(sector + i, out + size_t{i} * kSector)) return false;
    return true;
}

bool same_disc(const Drive& drive, const qilin::GdFile& program, std::string_view sha256) {
    const qilin::GdRom* const image = drive.image();
    if (!image) return true;
    const auto bytes = image->read_file(program);
    if (bytes && qilin::sha256_hex(*bytes) == sha256) return true;
    image->close();
    return false;
}

std::unique_ptr<Drive> Drive::of_image(qilin::GdRom disc) { return std::make_unique<ImageDrive>(std::move(disc)); }

std::unique_ptr<Drive> Drive::of_folder(const std::filesystem::path& folder, std::string& why) {
    auto d = std::make_unique<FolderDrive>();
    if (!d->build(folder, why)) return nullptr;
    return d;
}

}  // namespace shinobi
