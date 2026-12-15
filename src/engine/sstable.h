#pragma once
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "table_files.h"

// Plain-text SSTable: one "key<TAB>value" line per entry, sorted by key.
// Keys and values must not contain tabs or newlines.
class SSTable {
    public:
        static std::string writeToFile(const std::map<std::string, std::string>& data, const std::string& directory, const int& level, double bloomFalsePositiveRate = 0.01);

        // Value for key in one file; "" if absent or deleted.
        static std::string readFromFile(const std::string& filename, const std::string& key);

        // Raw per-file primitives (tombstones included).
        static std::optional<std::string> lookupInFile(const std::string& filename, const std::string& key);
        static tablefs::Entries scanFile(const std::string& filename, const std::string& startKey, const std::string& endKey);
        static tablefs::TableData readAllFromFile(const std::string& filename);

        // Across all levels, L0 first and newest file first. Deleted keys read as "" / are omitted.
        static std::string findInSSTable(const std::string& directory, const std::string& key);
        static std::vector<std::pair<std::string, std::string>> scanSSTable(const std::string& directory, const std::string& startKey, const std::string& endKey);

        // Merge all SSTables at `level` into `level + 1` (see tablefs::compactLevel).
        static void compactSSTables(const std::string& directory, const int& level, const int& maxLevels, double bloomFalsePositiveRate = 0.01);

        static const tablefs::TableFormat& format();
    private:
        static int getNextSSTableID(const std::string& directory);
};
