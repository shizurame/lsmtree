#pragma once

#include <filesystem>
#include <functional>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Layout, ordering and the format-independent read/compaction logic for SSTables.
//
//   <baseDir>/ssTables/<level>/sstable_<id><ext>      (+ "<file>.bloom")
//
// Recency invariant: everything in level L is newer than everything in level
// L+1, and within a level a higher id is newer. Reads therefore search
// L0 -> Ln and, inside a level, highest id first. File mtimes are never used.
//
// Values are "raw" here: a deleted key is stored as MemTable::TOMBSTONE, and a
// tombstone is a real answer ("deleted") that ends a search.
namespace tablefs {

using TableData = std::map<std::string, std::string>;
using Entries = std::vector<std::pair<std::string, std::string>>;

struct TableFile {
    int level = 0;
    int id = 0;
    std::filesystem::path path;
};

// What a table format must provide. All values returned are raw (tombstones included).
struct TableFormat {
    std::string ext;  // ".blk" or ".dat"
    std::function<std::optional<std::string>(const std::filesystem::path&, const std::string& key)> lookup;
    std::function<Entries(const std::filesystem::path&, const std::string& start, const std::string& end)> scanRange;
    std::function<TableData(const std::filesystem::path&)> readAll;
    std::function<std::string(const TableData&, const std::string& sstableDir, int level, double bloomFpr)> write;
};

bool isTombstone(const std::string& value);

// ---- Read-path counters (process-wide; the engine is single-threaded) -----
struct ReadStats {
    std::uint64_t tablesConsidered = 0;  // tables whose bloom filter was checked
    std::uint64_t bloomSkips = 0;        // ...and that the filter ruled out (no data read)
    std::uint64_t tableLookups = 0;      // tables actually searched (index + block read)
    std::uint64_t lookupMisses = 0;      // ...that did not contain the key (bloom false positives)
};
ReadStats readStats();
void resetReadStats();

// ---- Durable writes -------------------------------------------------------
// A table is written to "<final>.tmp", fsynced, renamed into place, and the
// directory is fsynced. A crash leaves either the old state or the complete new
// table, never a partial one under a real name. On macOS, fsync() does not
// flush the drive's write cache, so F_FULLFSYNC is used there.

struct DurabilityStats {
    std::uint64_t fileSyncs = 0;
    std::uint64_t dirSyncs = 0;
};
DurabilityStats durabilityStats();

std::filesystem::path tempPathFor(const std::filesystem::path& finalPath);
void syncFile(const std::filesystem::path& file);
void syncDir(const std::filesystem::path& dir);

// fsyncs each temp file, renames each to its final path (in order), then fsyncs
// the directory. Pass the table last so it only becomes visible once its
// companion files (bloom filter) are in place.
void commitFiles(const std::vector<std::pair<std::filesystem::path, std::filesystem::path>>& tempToFinal);

// Removes "*.tmp" files left in level directories by a crash mid-write.
void removeStaleTempFiles(const std::string& sstableDir);

// Parses "sstable_<id><ext>"; returns -1 if the name does not match.
int parseTableId(const std::filesystem::path& file, const std::string& ext);

// Tables of one level, newest first (highest id first).
std::vector<TableFile> listLevel(const std::string& sstableDir, int level, const std::string& ext);

// Every table, in read order: level 0 first, then deeper levels; newest first within a level.
std::vector<TableFile> listAllNewestFirst(const std::string& sstableDir, const std::string& ext);

// Next unused id in a level directory (max existing id + 1).
int nextTableId(const std::filesystem::path& levelDir, const std::string& ext);

// Newest raw value for key across all tables (std::nullopt if no table has it).
// The first table that has the key decides, even when that value is a tombstone.
std::optional<std::string> findNewest(const std::string& sstableDir, const TableFormat& fmt, const std::string& key);

// Newest raw value for every key in [start, end] across all tables.
TableData scanNewest(const std::string& sstableDir, const TableFormat& fmt,
                     const std::string& start, const std::string& end);

// Merges every table of `level` into one new table in `level + 1`.
// When `level + 1` is the last level, its existing tables are merged in too.
// Tombstones are kept unless no table outside the merge could hold an older
// value for the key, i.e. unless the merge covers everything at and below `level + 1`.
void compactLevel(const std::string& sstableDir, const TableFormat& fmt, int level, int maxLevels,
                  double bloomFpr);

}  // namespace tablefs
