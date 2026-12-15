#include "lsm_engine.h"
#include "sstable.h"
#include "block_sstable.h"
#include <filesystem>
#include <algorithm>
#include <map>

namespace {
// Creates baseDir before the WAL (a member) is opened inside it.
std::string walPathIn(const std::string& baseDir) {
    std::filesystem::create_directories(baseDir);
    return baseDir + "/wal.log";
}
}  // namespace

LSMEngine::LSMEngine(const std::string& baseDir, int flushThreshold, int maxLevels, bool useBlockBasedFormat,
                     double bloomFalsePositiveRate, int compactionTrigger)
    : wal(walPathIn(baseDir)),
      baseDir(baseDir),
      flushThreshold(flushThreshold),
      maxLevels(maxLevels),
      useBlockBasedFormat(useBlockBasedFormat),
      bloomFalsePositiveRate(bloomFalsePositiveRate),
      compactionTrigger(compactionTrigger < 2 ? 2 : compactionTrigger) {
    tablefs::removeStaleTempFiles(getSSTableBaseDir());  // half-written tables from a crash
    WALWriter::replay(baseDir + "/wal.log", memTable);
}

std::string LSMEngine::getSSTableBaseDir() const {
    return baseDir + "/ssTables";
}

void LSMEngine::put(const std::string& key, const std::string& value) {
    wal.logPut(key, value);  // log first, then apply
    memTable.put(key, value);
    if (memTable.size() >= static_cast<std::size_t>(flushThreshold)) {
        flush();
    }
}

const tablefs::TableFormat& LSMEngine::tableFormat() const {
    return useBlockBasedFormat ? BlockSSTable::format() : SSTable::format();
}

std::string LSMEngine::get(const std::string& key) {
    // Newest data first: MemTable, then SSTables (L0 -> Ln, newest file first).
    // The first version found decides; a tombstone means "deleted", not "keep looking".
    if (auto optValue = memTable.get(key); optValue.has_value()) {
        return optValue.value();  // "" for a tombstone
    }

    auto value = tablefs::findNewest(getSSTableBaseDir(), tableFormat(), key);
    if (!value || tablefs::isTombstone(*value)) {
        return "";
    }
    return *value;
}

std::vector<std::pair<std::string, std::string>> LSMEngine::scan(const std::string& startKey, const std::string& endKey) {
    if (endKey < startKey) return {};

    // Raw MemTable entries (tombstones included) take precedence over SSTables.
    std::map<std::string, std::string> merged;
    const auto& mem = memTable.data();
    for (auto it = mem.lower_bound(startKey), end = mem.upper_bound(endKey); it != end; ++it) {
        merged.emplace(it->first, it->second);
    }

    for (auto& [key, value] : tablefs::scanNewest(getSSTableBaseDir(), tableFormat(), startKey, endKey)) {
        merged.try_emplace(key, std::move(value));
    }

    std::vector<std::pair<std::string, std::string>> results;
    for (auto& [key, value] : merged) {
        if (!tablefs::isTombstone(value)) results.emplace_back(key, std::move(value));
    }
    return results;
}

void LSMEngine::remove(const std::string& key) {
    wal.logDelete(key);  // log first, then apply
    memTable.remove(key);

    if (memTable.size() >= static_cast<std::size_t>(flushThreshold)) {
        flush();
    }
}

void LSMEngine::flush() {
    if (memTable.size() == 0) return;
    // The table is fsynced and renamed into place before the WAL is truncated,
    // so a crash at any point leaves the data in the WAL, the table, or both.
    tableFormat().write(memTable.data(), getSSTableBaseDir(), 0, bloomFalsePositiveRate);
    memTable.clear();
    wal.clear();
    runCompactionCascade(/*force=*/false);
}

void LSMEngine::manualCompact() {
    runCompactionCascade(/*force=*/true);
}

void LSMEngine::autoCompact() {
    runCompactionCascade(/*force=*/false);
}

void LSMEngine::runCompactionCascade(bool force) {
    // Level by level, so a merge into level i+1 is considered for i+1 in the same pass.
    for (int i = 0; i < maxLevels - 1; ++i) {
        const auto tables = tablefs::listLevel(getSSTableBaseDir(), i, tableFormat().ext);
        const bool due = force ? !tables.empty()
                               : tables.size() >= static_cast<std::size_t>(compactionTrigger);
        if (due) {
            tablefs::compactLevel(getSSTableBaseDir(), tableFormat(), i, maxLevels, bloomFalsePositiveRate);
        }
    }
}
