#include "table_files.h"

#include "memtable.h"
#include "../utils/bloom_filter.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>

#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace tablefs {

namespace {

bool isAllDigits(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); });
}

ReadStats g_readStats;

// False only if the table's bloom filter proves the key is absent.
bool bloomMightContain(const fs::path& table, const std::string& key) {
    std::ifstream in(table.string() + ".bloom", std::ios::binary);
    if (!in.is_open()) return true;  // no filter: must read the table
    const std::string contents((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    BloomFilter bloom;
    if (!bloom.deserialize(contents)) return true;  // unreadable filter: be safe, read the table
    return bloom.mightContain(key);
}

}  // namespace

namespace {
DurabilityStats g_durability;

void fsyncPathOrThrow(const fs::path& p, int flags) {
    const int fd = ::open(p.c_str(), flags);
    if (fd < 0) {
        throw std::system_error(errno, std::generic_category(), "open for fsync: " + p.string());
    }
    int rc = -1;
#if defined(__APPLE__) && defined(F_FULLFSYNC)
    rc = ::fcntl(fd, F_FULLFSYNC);  // flush through the drive cache
    if (rc != 0) rc = ::fsync(fd);  // some filesystems do not support F_FULLFSYNC
#else
    rc = ::fsync(fd);
#endif
    const int savedErrno = errno;
    ::close(fd);
    if (rc != 0) {
        throw std::system_error(savedErrno, std::generic_category(), "fsync: " + p.string());
    }
}
}  // namespace

ReadStats readStats() {
    return g_readStats;
}

void resetReadStats() {
    g_readStats = ReadStats{};
}

DurabilityStats durabilityStats() {
    return g_durability;
}

fs::path tempPathFor(const fs::path& finalPath) {
    return fs::path(finalPath.string() + ".tmp");
}

void syncFile(const fs::path& file) {
    fsyncPathOrThrow(file, O_RDONLY);
    ++g_durability.fileSyncs;
}

void syncDir(const fs::path& dir) {
    fsyncPathOrThrow(dir, O_RDONLY | O_DIRECTORY);
    ++g_durability.dirSyncs;
}

void commitFiles(const std::vector<std::pair<fs::path, fs::path>>& tempToFinal) {
    for (const auto& [tmp, final] : tempToFinal) syncFile(tmp);
    for (const auto& [tmp, final] : tempToFinal) fs::rename(tmp, final);
    std::vector<fs::path> dirs;
    for (const auto& [tmp, final] : tempToFinal) {
        const fs::path dir = final.parent_path();
        if (std::find(dirs.begin(), dirs.end(), dir) == dirs.end()) dirs.push_back(dir);
    }
    for (const auto& dir : dirs) syncDir(dir);
}

void removeStaleTempFiles(const std::string& sstableDir) {
    std::error_code ec;
    if (!fs::is_directory(sstableDir, ec)) return;
    for (const auto& levelDir : fs::directory_iterator(sstableDir)) {
        if (!levelDir.is_directory()) continue;
        for (const auto& entry : fs::directory_iterator(levelDir.path())) {
            if (entry.is_regular_file() && entry.path().extension() == ".tmp") {
                fs::remove(entry.path(), ec);
            }
        }
    }
}

bool isTombstone(const std::string& value) {
    return value == MemTable::TOMBSTONE;
}

int parseTableId(const fs::path& file, const std::string& ext) {
    static const std::string prefix = "sstable_";
    const std::string name = file.filename().string();
    if (name.size() <= prefix.size() + ext.size()) return -1;
    if (name.compare(0, prefix.size(), prefix) != 0) return -1;
    if (name.compare(name.size() - ext.size(), ext.size(), ext) != 0) return -1;
    const std::string digits = name.substr(prefix.size(), name.size() - prefix.size() - ext.size());
    if (!isAllDigits(digits) || digits.size() > 9) return -1;
    return std::stoi(digits);
}

std::vector<TableFile> listLevel(const std::string& sstableDir, int level, const std::string& ext) {
    std::vector<TableFile> out;
    const fs::path levelDir = fs::path(sstableDir) / std::to_string(level);
    std::error_code ec;
    if (!fs::is_directory(levelDir, ec)) return out;

    for (const auto& entry : fs::directory_iterator(levelDir)) {
        if (!entry.is_regular_file()) continue;
        const int id = parseTableId(entry.path(), ext);
        if (id >= 0) out.push_back({level, id, entry.path()});
    }
    std::sort(out.begin(), out.end(), [](const TableFile& a, const TableFile& b) { return a.id > b.id; });
    return out;
}

std::vector<TableFile> listAllNewestFirst(const std::string& sstableDir, const std::string& ext) {
    std::vector<int> levels;
    std::error_code ec;
    if (!fs::is_directory(sstableDir, ec)) return {};

    for (const auto& entry : fs::directory_iterator(sstableDir)) {
        const std::string name = entry.path().filename().string();
        if (entry.is_directory() && isAllDigits(name) && name.size() <= 4) {
            levels.push_back(std::stoi(name));
        }
    }
    std::sort(levels.begin(), levels.end());

    std::vector<TableFile> out;
    for (int level : levels) {
        auto tables = listLevel(sstableDir, level, ext);
        out.insert(out.end(), tables.begin(), tables.end());
    }
    return out;
}

int nextTableId(const fs::path& levelDir, const std::string& ext) {
    int maxId = 0;
    std::error_code ec;
    if (!fs::is_directory(levelDir, ec)) return 1;
    for (const auto& entry : fs::directory_iterator(levelDir)) {
        maxId = std::max(maxId, parseTableId(entry.path(), ext));
    }
    return maxId + 1;
}

std::optional<std::string> findNewest(const std::string& sstableDir, const TableFormat& fmt, const std::string& key) {
    for (const auto& table : listAllNewestFirst(sstableDir, fmt.ext)) {
        ++g_readStats.tablesConsidered;
        if (!bloomMightContain(table.path, key)) {
            ++g_readStats.bloomSkips;
            continue;
        }
        ++g_readStats.tableLookups;
        if (auto value = fmt.lookup(table.path, key)) {
            return value;  // may be a tombstone: the newest version decides
        }
        ++g_readStats.lookupMisses;
    }
    return std::nullopt;
}

TableData scanNewest(const std::string& sstableDir, const TableFormat& fmt,
                     const std::string& start, const std::string& end) {
    TableData merged;
    for (const auto& table : listAllNewestFirst(sstableDir, fmt.ext)) {
        for (auto& [key, value] : fmt.scanRange(table.path, start, end)) {
            merged.try_emplace(key, std::move(value));  // newest table seen first wins
        }
    }
    return merged;
}

void compactLevel(const std::string& sstableDir, const TableFormat& fmt, int level, int maxLevels,
                  double bloomFpr) {
    const int target = level + 1;
    if (target >= maxLevels) return;  // the last level has nowhere to go

    std::vector<TableFile> inputs = listLevel(sstableDir, level, fmt.ext);
    if (inputs.empty()) return;

    const bool targetIsLast = (target == maxLevels - 1);
    if (targetIsLast) {
        // Merge the last level in as well (its data is older than `level`'s),
        // so the last level stays one table and tombstones can be dropped.
        auto existing = listLevel(sstableDir, target, fmt.ext);
        inputs.insert(inputs.end(), existing.begin(), existing.end());
    }

    // A tombstone may only be dropped if no table outside this merge is older
    // than it, otherwise the older value it hides would come back.
    bool dropTombstones = true;
    for (const auto& table : listAllNewestFirst(sstableDir, fmt.ext)) {
        const bool isInput = table.level == level || (targetIsLast && table.level == target);
        if (table.level > level && !isInput) {
            dropTombstones = false;
            break;
        }
    }

    TableData merged;
    for (const auto& table : inputs) {  // newest first
        for (auto& [key, value] : fmt.readAll(table.path)) {
            merged.try_emplace(key, std::move(value));
        }
    }
    if (dropTombstones) {
        std::erase_if(merged, [](const auto& kv) { return isTombstone(kv.second); });
    }

    // Order matters for crash safety: the output is written, fsynced and renamed
    // into place (inside fmt.write) before any input is deleted. A crash between
    // the two steps leaves the same data in both places, which reads resolve
    // correctly (the inputs are in a newer position) and the next compaction
    // merges away.
    if (!merged.empty()) {
        fmt.write(merged, sstableDir, target, bloomFpr);
    }

    // Delete oldest input first. If the process dies part-way, the inputs left
    // behind are always the newest ones, so for any key the first version a read
    // finds is still the newest. (Deleting newest-first could leave an older
    // input in front of the output and serve a stale value.)
    std::vector<fs::path> touchedDirs;
    for (auto it = inputs.rbegin(); it != inputs.rend(); ++it) {
        const TableFile& table = *it;
        fs::remove(table.path);
        fs::remove(table.path.string() + ".bloom");
        const fs::path dir = table.path.parent_path();
        if (std::find(touchedDirs.begin(), touchedDirs.end(), dir) == touchedDirs.end()) touchedDirs.push_back(dir);
    }
    for (const auto& dir : touchedDirs) syncDir(dir);
}

}  // namespace tablefs
