#pragma once

#include <filesystem>
#include <string>
#include <vector>

// Layout and ordering of SSTable files on disk, shared by both table formats.
//
//   <baseDir>/ssTables/<level>/sstable_<id><ext>      (+ "<file>.bloom")
//
// Recency invariant: everything in level L is newer than everything in level
// L+1, and within a level a higher id is newer. Reads therefore search
// L0 -> Ln and, inside a level, highest id first. File mtimes are never used.
namespace tablefs {

struct TableFile {
    int level = 0;
    int id = 0;
    std::filesystem::path path;
};

// Parses "sstable_<id><ext>"; returns -1 if the name does not match.
int parseTableId(const std::filesystem::path& file, const std::string& ext);

// Tables of one level, newest first (highest id first).
std::vector<TableFile> listLevel(const std::string& sstableDir, int level, const std::string& ext);

// Every table, in read order: level 0 first, then deeper levels; newest first within a level.
std::vector<TableFile> listAllNewestFirst(const std::string& sstableDir, const std::string& ext);

// Next unused id in a level directory (max existing id + 1).
int nextTableId(const std::filesystem::path& levelDir, const std::string& ext);

}  // namespace tablefs
