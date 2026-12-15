#include "table_files.h"

#include <algorithm>
#include <cctype>

namespace fs = std::filesystem;

namespace tablefs {

namespace {

bool isAllDigits(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); });
}

}  // namespace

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

}  // namespace tablefs
