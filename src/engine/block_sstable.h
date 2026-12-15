#pragma once

#include <string>
#include <map>
#include <vector>
#include <optional>
#include <filesystem>
#include "table_files.h"
#include <cstdint>
#include <cstddef>

class BlockSSTable {
public:
    // Write data to a block-based SSTable file
    // Returns the filename of the created SSTable
    static std::string writeToFile(
        const std::map<std::string, std::string>& data,
        const std::string& directory,
        const int& level,
        double bloomFalsePositiveRate = 0.01
    );

    // Read a specific key from one SSTable file. Returns "" if absent or deleted.
    static std::string readFromFile(
        const std::string& filename,
        const std::string& key
    );

    // Raw value for key in one file (tombstones included); nullopt if the file lacks the key.
    static std::optional<std::string> lookupInFile(
        const std::string& filename,
        const std::string& key
    );

    // Raw entries of one file in [startKey, endKey] (tombstones included).
    static tablefs::Entries scanFile(
        const std::string& filename,
        const std::string& startKey,
        const std::string& endKey
    );

    // Every raw entry of one file (tombstones included).
    static tablefs::TableData readAllFromFile(const std::string& filename);

    // Find a key across all levels (L0 first, newest file first). "" if absent or deleted.
    static std::string findInBlockSSTable(
        const std::string& directory,
        const std::string& key
    );

    // Scan a range of keys across all levels. Deleted keys are omitted.
    static std::vector<std::pair<std::string, std::string>> scanSSTable(
        const std::string& directory,
        const std::string& startKey,
        const std::string& endKey
    );

    // Merge all SSTables at `level` into `level + 1` (see tablefs::compactLevel).
    static void compactSSTables(
        const std::string& directory,
        const int& level,
        const int& maxLevels,
        double bloomFalsePositiveRate = 0.01
    );

    // Format hooks used by the engine and the shared read/compaction code.
    static const tablefs::TableFormat& format();

private:
    // Block index entry
    struct BlockIndex {
        std::string firstKey;  // First key in the block
        std::string lastKey;   // Last key in the block
        uint64_t offset;       // Offset in file where block starts
        uint32_t size;         // Size of the block in bytes
    };

    // File footer
    struct Footer {
        uint64_t indexOffset;  // Offset where index starts
        uint32_t indexSize;    // Size of the index in bytes
        uint32_t numBlocks;    // Number of data blocks
        uint32_t magicNumber;  // Magic number for validation (0xBEEFCAFE)

        static constexpr uint32_t MAGIC = 0xBEEFCAFE;
        static constexpr size_t SIZE = 20;  // Total footer size in bytes
    };

    // Read the footer from a file
    static Footer readFooter(const std::string& filename);

    // Read the index from a file
    static std::vector<BlockIndex> readIndex(const std::string& filename, const Footer& footer);

    // Find which block might contain the key (using binary search on index)
    static int findBlockForKey(const std::vector<BlockIndex>& index, const std::string& key);

    // Get next SSTable ID
    static int getNextSSTableID(const std::string& directory);
};
