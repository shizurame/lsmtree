#pragma once

#include "memtable.h"
#include "wal_writer.h"
#include "table_files.h"
#include <vector>

class LSMEngine {
public:
    // flushThreshold:         MemTable entries before it is flushed to a level-0 SSTable.
    // maxLevels:              number of SSTable levels (0 .. maxLevels-1).
    // bloomFalsePositiveRate: target false-positive rate for each SSTable's bloom
    //                         filter, which is sized from that table's key count.
    // compactionTrigger:      a level is merged into the next once it holds this many
    //                         tables (size-tiered). Checked after every flush.
    LSMEngine(const std::string& baseDir, int flushThreshold, int maxLevels, bool useBlockBasedFormat = true,
              double bloomFalsePositiveRate = 0.01, int compactionTrigger = 4);

    void put(const std::string& key, const std::string& value);
    std::string get(const std::string& key);
    void remove(const std::string& key);
    std::vector<std::pair<std::string, std::string>> scan(const std::string& startKey, const std::string& endKey);
    void flush();
    // Merges every level down into the last one (drops shadowed values and tombstones).
    void manualCompact();
    // Compacts only levels that have reached compactionTrigger tables. Runs after every flush.
    void autoCompact();

private:
    MemTable memTable;
    WALWriter wal;
    std::string baseDir;
    int flushThreshold;
    int maxLevels;
    bool useBlockBasedFormat;
    double bloomFalsePositiveRate;
    int compactionTrigger;

    void runCompactionCascade(bool force);
    std::string getSSTableBaseDir() const;
    const tablefs::TableFormat& tableFormat() const;
};
