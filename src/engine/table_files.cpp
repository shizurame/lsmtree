#include "table_files.h"

#include "memtable.h"
#include "../utils/bloom_filter.h"

#include <algorithm>
#include <cctype>
#include <fstream>

namespace fs = std::filesystem;

namespace tablefs {

namespace {

bool isAllDigits(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); });
}

// False only if the table's bloom filter proves the key is absent.
bool bloomMightContain(const fs::path& table, const std::string& key) {
    std::ifstream in(table.string() + ".bloom");
    if (!in.is_open()) return true;  // no filter: must read the table
    std::string bits;
    std::getline(in, bits);
    BloomFilter bloom;
    bloom.deserialize(bits);
    return bloom.mightContain(key);
}

}  // namespace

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
        if (!bloomMightContain(table.path, key)) continue;
        if (auto value = fmt.lookup(table.path, key)) {
            return value;  // may be a tombstone: the newest version decides
        }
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

void compactLevel(const std::string& sstableDir, const TableFormat& fmt, int level, int maxLevels) {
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

    for (const auto& table : inputs) {
        fs::remove(table.path);
        fs::remove(table.path.string() + ".bloom");
    }
    if (!merged.empty()) {
        fmt.write(merged, sstableDir, target);
    }
}

}  // namespace tablefs
