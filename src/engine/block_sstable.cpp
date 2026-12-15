#include "block_sstable.h"
#include "block.h"
#include "memtable.h"
#include "table_files.h"
#include "../utils/bloom_filter.h"
#include <fstream>
#include <filesystem>
#include <iostream>
#include <cstring>
#include <algorithm>

int BlockSSTable::getNextSSTableID(const std::string& directory) {
    return tablefs::nextTableId(directory, ".blk");
}

std::string BlockSSTable::writeToFile(
    const std::map<std::string, std::string>& data,
    const std::string& directory,
    const int& level
) {
    std::string levelPath = directory + "/" + std::to_string(level);
    std::filesystem::create_directories(levelPath);

    int sstableId = getNextSSTableID(levelPath);
    std::string filename = levelPath + "/sstable_" + std::to_string(sstableId) + ".blk";

    std::ofstream file(filename, std::ios::binary);
    if (!file.is_open()) {
        throw std::runtime_error("Failed to open file for writing: " + filename);
    }

    std::vector<BlockIndex> index;
    Block currentBlock;
    BloomFilter bloom;

    // Write data blocks
    for (const auto& [key, value] : data) {
        if (currentBlock.isFull()) {
            // Write current block
            uint64_t blockOffset = file.tellp();
            std::vector<uint8_t> blockData = currentBlock.serialize();

            BlockIndex indexEntry;
            indexEntry.firstKey = currentBlock.getFirstKey();
            indexEntry.lastKey = currentBlock.getLastKey();
            indexEntry.offset = blockOffset;
            indexEntry.size = static_cast<uint32_t>(blockData.size());

            file.write(reinterpret_cast<const char*>(blockData.data()), blockData.size());
            index.push_back(indexEntry);

            currentBlock.clear();
        }

        currentBlock.addEntry(key, value);
        bloom.add(key);
    }

    // Write last block if not empty
    if (!currentBlock.isEmpty()) {
        uint64_t blockOffset = file.tellp();
        std::vector<uint8_t> blockData = currentBlock.serialize();

        BlockIndex indexEntry;
        indexEntry.firstKey = currentBlock.getFirstKey();
        indexEntry.lastKey = currentBlock.getLastKey();
        indexEntry.offset = blockOffset;
        indexEntry.size = static_cast<uint32_t>(blockData.size());

        file.write(reinterpret_cast<const char*>(blockData.data()), blockData.size());
        index.push_back(indexEntry);
    }

    // Write index
    uint64_t indexOffset = file.tellp();

    for (const auto& entry : index) {
        // Write firstKey
        uint32_t firstKeyLen = static_cast<uint32_t>(entry.firstKey.size());
        file.write(reinterpret_cast<const char*>(&firstKeyLen), sizeof(uint32_t));
        file.write(entry.firstKey.data(), entry.firstKey.size());

        // Write lastKey
        uint32_t lastKeyLen = static_cast<uint32_t>(entry.lastKey.size());
        file.write(reinterpret_cast<const char*>(&lastKeyLen), sizeof(uint32_t));
        file.write(entry.lastKey.data(), entry.lastKey.size());

        // Write offset and size
        file.write(reinterpret_cast<const char*>(&entry.offset), sizeof(uint64_t));
        file.write(reinterpret_cast<const char*>(&entry.size), sizeof(uint32_t));
    }

    uint64_t indexEnd = file.tellp();
    uint32_t indexSize = static_cast<uint32_t>(indexEnd - indexOffset);

    // Write footer
    Footer footer;
    footer.indexOffset = indexOffset;
    footer.indexSize = indexSize;
    footer.numBlocks = static_cast<uint32_t>(index.size());
    footer.magicNumber = Footer::MAGIC;

    file.write(reinterpret_cast<const char*>(&footer.indexOffset), sizeof(uint64_t));
    file.write(reinterpret_cast<const char*>(&footer.indexSize), sizeof(uint32_t));
    file.write(reinterpret_cast<const char*>(&footer.numBlocks), sizeof(uint32_t));
    file.write(reinterpret_cast<const char*>(&footer.magicNumber), sizeof(uint32_t));

    file.close();

    // Write bloom filter
    std::string bloomFile = filename + ".bloom";
    std::ofstream bloomOut(bloomFile);
    if (bloomOut.is_open()) {
        bloomOut << bloom.serialize();
        bloomOut.close();
    }

    return filename;
}

BlockSSTable::Footer BlockSSTable::readFooter(const std::string& filename) {
    Footer footer = {0, 0, 0, 0};

    std::ifstream file(filename, std::ios::binary);
    if (!file.is_open()) {
        return footer;
    }

    // Seek to footer (last 20 bytes)
    file.seekg(-static_cast<int>(Footer::SIZE), std::ios::end);

    file.read(reinterpret_cast<char*>(&footer.indexOffset), sizeof(uint64_t));
    file.read(reinterpret_cast<char*>(&footer.indexSize), sizeof(uint32_t));
    file.read(reinterpret_cast<char*>(&footer.numBlocks), sizeof(uint32_t));
    file.read(reinterpret_cast<char*>(&footer.magicNumber), sizeof(uint32_t));

    file.close();

    if (footer.magicNumber != Footer::MAGIC) {
        std::cerr << "Warning: Invalid magic number in footer: " << filename << std::endl;
        footer = {0, 0, 0, 0};
    }

    return footer;
}

std::vector<BlockSSTable::BlockIndex> BlockSSTable::readIndex(
    const std::string& filename,
    const Footer& footer
) {
    std::vector<BlockIndex> index;

    std::ifstream file(filename, std::ios::binary);
    if (!file.is_open()) {
        return index;
    }

    file.seekg(footer.indexOffset);

    for (uint32_t i = 0; i < footer.numBlocks; ++i) {
        BlockIndex entry;

        // Read firstKey
        uint32_t firstKeyLen;
        file.read(reinterpret_cast<char*>(&firstKeyLen), sizeof(uint32_t));
        entry.firstKey.resize(firstKeyLen);
        file.read(&entry.firstKey[0], firstKeyLen);

        // Read lastKey
        uint32_t lastKeyLen;
        file.read(reinterpret_cast<char*>(&lastKeyLen), sizeof(uint32_t));
        entry.lastKey.resize(lastKeyLen);
        file.read(&entry.lastKey[0], lastKeyLen);

        // Read offset and size
        file.read(reinterpret_cast<char*>(&entry.offset), sizeof(uint64_t));
        file.read(reinterpret_cast<char*>(&entry.size), sizeof(uint32_t));

        index.push_back(entry);
    }

    file.close();
    return index;
}

int BlockSSTable::findBlockForKey(
    const std::vector<BlockIndex>& index,
    const std::string& key
) {
    // Binary search to find the block that might contain the key
    int left = 0;
    int right = static_cast<int>(index.size()) - 1;
    int result = -1;

    while (left <= right) {
        int mid = left + (right - left) / 2;

        if (key >= index[mid].firstKey && key <= index[mid].lastKey) {
            return mid;  // Key is definitely in this block's range
        }

        if (key < index[mid].firstKey) {
            right = mid - 1;
        } else {
            result = mid;  // This might be the block if key > lastKey
            left = mid + 1;
        }
    }

    return result;
}

std::optional<std::string> BlockSSTable::lookupInFile(
    const std::string& filename,
    const std::string& key
) {
    Footer footer = readFooter(filename);
    if (footer.magicNumber != Footer::MAGIC) {
        return std::nullopt;
    }

    std::vector<BlockIndex> index = readIndex(filename, footer);
    int blockIdx = findBlockForKey(index, key);

    if (blockIdx < 0 || blockIdx >= static_cast<int>(index.size())) {
        return std::nullopt;
    }

    std::ifstream file(filename, std::ios::binary);
    if (!file.is_open()) {
        return std::nullopt;
    }

    const BlockIndex& blockIndex = index[blockIdx];
    file.seekg(static_cast<std::streamoff>(blockIndex.offset));

    std::vector<uint8_t> blockData(blockIndex.size);
    file.read(reinterpret_cast<char*>(blockData.data()), blockIndex.size);

    return Block::deserialize(blockData).find(key);
}

std::string BlockSSTable::readFromFile(
    const std::string& filename,
    const std::string& key
) {
    auto value = lookupInFile(filename, key);
    if (!value || tablefs::isTombstone(*value)) {
        return "";
    }
    return *value;
}

tablefs::Entries BlockSSTable::scanFile(
    const std::string& filename,
    const std::string& startKey,
    const std::string& endKey
) {
    tablefs::Entries out;
    Footer footer = readFooter(filename);
    if (footer.magicNumber != Footer::MAGIC) return out;

    std::vector<BlockIndex> index = readIndex(filename, footer);
    std::ifstream infile(filename, std::ios::binary);
    if (!infile.is_open()) return out;

    for (const auto& blockIdx : index) {
        // Skip blocks that don't overlap with the range
        if (blockIdx.lastKey < startKey || blockIdx.firstKey > endKey) {
            continue;
        }
        infile.seekg(static_cast<std::streamoff>(blockIdx.offset));
        std::vector<uint8_t> blockData(blockIdx.size);
        infile.read(reinterpret_cast<char*>(blockData.data()), blockIdx.size);

        const Block block = Block::deserialize(blockData);  // keep alive while iterating
        for (const auto& [key, value] : block.getEntries()) {
            if (key >= startKey && key <= endKey) {
                out.emplace_back(key, value);
            }
        }
    }
    return out;
}

tablefs::TableData BlockSSTable::readAllFromFile(const std::string& filename) {
    tablefs::TableData out;
    Footer footer = readFooter(filename);
    if (footer.magicNumber != Footer::MAGIC) {
        throw std::runtime_error("Corrupt or unreadable SSTable: " + filename);
    }

    std::vector<BlockIndex> index = readIndex(filename, footer);
    std::ifstream infile(filename, std::ios::binary);
    if (!infile.is_open()) {
        throw std::runtime_error("Failed to open SSTable: " + filename);
    }

    for (const auto& blockIdx : index) {
        infile.seekg(static_cast<std::streamoff>(blockIdx.offset));
        std::vector<uint8_t> blockData(blockIdx.size);
        infile.read(reinterpret_cast<char*>(blockData.data()), blockIdx.size);
        const Block block = Block::deserialize(blockData);  // keep alive while iterating
        for (const auto& [key, value] : block.getEntries()) {
            out.emplace(key, value);
        }
    }
    return out;
}

const tablefs::TableFormat& BlockSSTable::format() {
    static const tablefs::TableFormat fmt{
        ".blk",
        [](const std::filesystem::path& p, const std::string& key) { return lookupInFile(p.string(), key); },
        [](const std::filesystem::path& p, const std::string& start, const std::string& end) {
            return scanFile(p.string(), start, end);
        },
        [](const std::filesystem::path& p) { return readAllFromFile(p.string()); },
        [](const tablefs::TableData& data, const std::string& dir, int level) {
            return writeToFile(data, dir, level);
        },
    };
    return fmt;
}

std::string BlockSSTable::findInBlockSSTable(
    const std::string& directory,
    const std::string& key
) {
    auto value = tablefs::findNewest(directory, format(), key);
    if (!value || tablefs::isTombstone(*value)) {
        return "";
    }
    return *value;
}

std::vector<std::pair<std::string, std::string>> BlockSSTable::scanSSTable(
    const std::string& directory,
    const std::string& startKey,
    const std::string& endKey
) {
    std::vector<std::pair<std::string, std::string>> out;
    for (auto& [key, value] : tablefs::scanNewest(directory, format(), startKey, endKey)) {
        if (!tablefs::isTombstone(value)) out.emplace_back(key, std::move(value));
    }
    return out;
}

void BlockSSTable::compactSSTables(
    const std::string& directory,
    const int& level,
    const int& maxLevels
) {
    tablefs::compactLevel(directory, format(), level, maxLevels);
}
