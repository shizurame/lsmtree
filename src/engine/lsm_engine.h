#pragma once

#include "memtable.h"
#include "wal_writer.h"
#include "table_files.h"
#include <vector>

class LSMEngine {
public:
    // bloomFalsePositiveRate: target false-positive rate for each SSTable's bloom
    // filter, which is sized from that table's key count.
    LSMEngine(const std::string& baseDir, int flushThreshold, int maxLevels, bool useBlockBasedFormat = true,
              double bloomFalsePositiveRate = 0.01);

    void put(const std::string& key, const std::string& value);
    std::string get(const std::string& key);
    void remove(const std::string& key);
    std::vector<std::pair<std::string, std::string>> scan(const std::string& startKey, const std::string& endKey);
    void flush();
    void manualCompact();
    void autoCompact();

private:
    MemTable memTable;
    WALWriter wal;
    std::string baseDir;
    int flushThreshold;
    int maxLevels;
    bool useBlockBasedFormat;
    double bloomFalsePositiveRate;

    void runCompactionCascade();
    std::string getSSTableBaseDir() const;
    const tablefs::TableFormat& tableFormat() const;
};
