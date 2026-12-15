#include "sstable.h"
#include "memtable.h"
#include "table_files.h"
#include "../utils/bloom_filter.h"
#include <fstream>
#include <sstream>
#include <filesystem>
#include <iostream>


std::string SSTable::writeToFile(const std::map<std::string, std::string>& data, const std::string& directory, const int& level){
    std::string path = directory + "/" + std::to_string(level);
    std::filesystem::create_directories(path);
    int sstable_id = getNextSSTableID(path);
    std::ostringstream filename;
    filename << path << "/sstable_" << sstable_id << ".dat";
    std::ofstream file(filename.str());

    if (!file.is_open()) {
        throw std::runtime_error("Failed to open SSTable file: " + filename.str());
    }

    BloomFilter bloom;

    for(const auto& [key,value] : data){
        file << key << "\t" << value << "\n";
        bloom.add(key);
    }

    std::string bloomFile = filename.str() + ".bloom";
    std::ofstream bloomOut(bloomFile);
    if (!bloomOut.is_open()) {
        throw std::runtime_error("Failed to open bloom filter file: " + bloomFile);
    }
    bloomOut << bloom.serialize();

    return filename.str();
}

int SSTable::getNextSSTableID(const std::string& directory) {
    return tablefs::nextTableId(directory, ".dat");
}


namespace {

// Splits "key<TAB>value". The value may be empty.
bool parseLine(const std::string& line, std::string& key, std::string& value) {
    const auto tab = line.find('\t');
    if (tab == std::string::npos) return false;
    key = line.substr(0, tab);
    value = line.substr(tab + 1);
    return true;
}

}  // namespace

std::optional<std::string> SSTable::lookupInFile(const std::string& filename, const std::string& key){
    std::ifstream file(filename);
    if (!file.is_open()) {
        std::cerr << "Warning: Could not open SSTable file: " << filename << std::endl;
        return std::nullopt;
    }

    std::string line, currKey, currValue;
    while (std::getline(file, line)) {
        if (!parseLine(line, currKey, currValue)) continue;
        if (currKey == key) return currValue;
        if (currKey > key) break;  // entries are sorted
    }
    return std::nullopt;
}

std::string SSTable::readFromFile(const std::string& filename, const std::string& key){
    auto value = lookupInFile(filename, key);
    if (!value || tablefs::isTombstone(*value)) {
        return "";
    }
    return *value;
}

tablefs::Entries SSTable::scanFile(const std::string& filename, const std::string& startKey, const std::string& endKey) {
    tablefs::Entries out;
    std::ifstream file(filename);
    std::string line, key, value;
    while (std::getline(file, line)) {
        if (!parseLine(line, key, value)) continue;
        if (key > endKey) break;
        if (key >= startKey) out.emplace_back(key, value);
    }
    return out;
}

tablefs::TableData SSTable::readAllFromFile(const std::string& filename) {
    std::ifstream file(filename);
    if (!file.is_open()) {
        throw std::runtime_error("Failed to open SSTable: " + filename);
    }
    tablefs::TableData out;
    std::string line, key, value;
    while (std::getline(file, line)) {
        if (parseLine(line, key, value)) out.emplace(key, value);
    }
    return out;
}

const tablefs::TableFormat& SSTable::format() {
    static const tablefs::TableFormat fmt{
        ".dat",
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

std::string SSTable::findInSSTable(const std::string& directory, const std::string& key){
    auto value = tablefs::findNewest(directory, format(), key);
    if (!value || tablefs::isTombstone(*value)) {
        return "";
    }
    return *value;
}

std::vector<std::pair<std::string, std::string>> SSTable::scanSSTable(const std::string& directory, const std::string& startKey, const std::string& endKey) {
    std::vector<std::pair<std::string, std::string>> out;
    for (auto& [key, value] : tablefs::scanNewest(directory, format(), startKey, endKey)) {
        if (!tablefs::isTombstone(value)) out.emplace_back(key, std::move(value));
    }
    return out;
}

void SSTable::compactSSTables(const std::string& directory, const int& level, const int& maxLevels){
    tablefs::compactLevel(directory, format(), level, maxLevels);
}
