// End-to-end correctness tests for the on-disk path: flush, read-back, read order,
// tombstones and compaction. Every test runs against both SSTable formats
// (block-based ".blk" and plain-text ".dat").
#include <gtest/gtest.h>
#include <chrono>
#include <fstream>
#include <filesystem>
#include <map>
#include <string>
#include <vector>
#include "engine/lsm_engine.h"
#include "utils/bloom_filter.h"
#include <iterator>
#include <unistd.h>

namespace fs = std::filesystem;

class StorageTest : public ::testing::TestWithParam<bool> {
protected:
    std::string dir;

    void SetUp() override {
        dir = (fs::temp_directory_path() /
               ("lsm_storage_test_" + std::string(GetParam() ? "blk" : "dat"))).string();
        fs::remove_all(dir);
        fs::create_directories(dir);
    }

    void TearDown() override {
        std::error_code ec;
        fs::permissions(dir, fs::perms::owner_all, fs::perm_options::add, ec);
        fs::remove_all(dir, ec);
    }

    bool blockFormat() const { return GetParam(); }
    std::string ext() const { return blockFormat() ? ".blk" : ".dat"; }

    static std::string key(int i) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "key%06d", i);
        return buf;
    }

    // All table files under ssTables/, any level.
    std::vector<fs::path> tableFiles() const {
        std::vector<fs::path> out;
        fs::path root = fs::path(dir) / "ssTables";
        if (!fs::exists(root)) return out;
        for (const auto& e : fs::recursive_directory_iterator(root)) {
            if (e.is_regular_file() && e.path().extension() == ext()) out.push_back(e.path());
        }
        return out;
    }

    std::vector<fs::path> tableFilesInLevel(int level) const {
        std::vector<fs::path> out;
        fs::path p = fs::path(dir) / "ssTables" / std::to_string(level);
        if (!fs::exists(p)) return out;
        for (const auto& e : fs::directory_iterator(p)) {
            if (e.path().extension() == ext()) out.push_back(e.path());
        }
        return out;
    }

    static void setMtimeInFuture(const fs::path& p) {
        fs::last_write_time(p, fs::file_time_type::clock::now() + std::chrono::hours(1));
    }
};

INSTANTIATE_TEST_SUITE_P(Formats, StorageTest, ::testing::Values(true, false),
                         [](const auto& info) { return info.param ? "Block" : "Plain"; });

// ---------------------------------------------------------------------------
// Bug 1: flushed data could not be read back (lookups ignored level directories).
// ---------------------------------------------------------------------------

TEST_P(StorageTest, EveryKeyReadableAfterFlush) {
    LSMEngine engine(dir, 100, 5, blockFormat());
    for (int i = 0; i < 1000; ++i) engine.put(key(i), "value" + std::to_string(i));
    ASSERT_FALSE(tableFiles().empty()) << "expected flushes to have produced SSTables";

    int correct = 0;
    for (int i = 0; i < 1000; ++i) {
        if (engine.get(key(i)) == "value" + std::to_string(i)) ++correct;
    }
    EXPECT_EQ(correct, 1000);
}

TEST_P(StorageTest, EveryKeyReadableAfterRestart) {
    {
        LSMEngine engine(dir, 100, 5, blockFormat());
        for (int i = 0; i < 1050; ++i) engine.put(key(i), "v" + std::to_string(i));
    }
    LSMEngine engine(dir, 100, 5, blockFormat());
    int correct = 0;
    for (int i = 0; i < 1050; ++i) {
        if (engine.get(key(i)) == "v" + std::to_string(i)) ++correct;
    }
    EXPECT_EQ(correct, 1050);
}

TEST_P(StorageTest, ScanSeesFlushedData) {
    LSMEngine engine(dir, 50, 5, blockFormat());
    for (int i = 0; i < 500; ++i) engine.put(key(i), "v" + std::to_string(i));
    auto results = engine.scan(key(0), key(499));
    ASSERT_EQ(results.size(), 500u);
    for (int i = 0; i < 500; ++i) {
        EXPECT_EQ(results[i].first, key(i));
        EXPECT_EQ(results[i].second, "v" + std::to_string(i));
    }
}

TEST_P(StorageTest, EveryKeyReadableAfterCompaction) {
    LSMEngine engine(dir, 10, 3, blockFormat());
    for (int i = 0; i < 100; ++i) engine.put(key(i), "v" + std::to_string(i));
    engine.manualCompact();
    EXPECT_TRUE(tableFilesInLevel(0).empty()) << "manual compaction should empty level 0";

    int correct = 0;
    for (int i = 0; i < 100; ++i) {
        if (engine.get(key(i)) == "v" + std::to_string(i)) ++correct;
    }
    EXPECT_EQ(correct, 100);
}

// ---------------------------------------------------------------------------
// Bug 5: read order was by file mtime instead of level, then file id.
// mtimes are not a reliable recency signal (copies, restores, clock changes,
// and a compaction output is newer on disk than the data it holds).
// ---------------------------------------------------------------------------

TEST_P(StorageTest, NewerFileInSameLevelWinsRegardlessOfMtime) {
    LSMEngine engine(dir, 1000, 3, blockFormat());
    engine.put("k", "old");
    engine.flush();
    auto first = tableFilesInLevel(0);
    ASSERT_EQ(first.size(), 1u);
    engine.put("k", "new");
    engine.flush();
    ASSERT_EQ(tableFilesInLevel(0).size(), 2u);

    setMtimeInFuture(first[0]);  // older table now has the newer mtime

    EXPECT_EQ(engine.get("k"), "new");
    auto results = engine.scan("k", "k");
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].second, "new");
}

TEST_P(StorageTest, LowerLevelWinsOverDeeperLevelRegardlessOfMtime) {
    LSMEngine engine(dir, 2, 3, blockFormat());
    engine.put("k", "old");
    engine.put("p1", "x");  // flush
    engine.put("p2", "x");
    engine.put("p3", "x");  // flush
    engine.manualCompact(); // "k"="old" now lives below level 0
    ASSERT_TRUE(tableFilesInLevel(0).empty());

    engine.put("k", "new");
    engine.put("p4", "x");  // flush: level 0 holds "k"="new"
    ASSERT_EQ(tableFilesInLevel(0).size(), 1u);

    for (const auto& p : tableFiles()) {
        if (p.parent_path().filename() != "0") setMtimeInFuture(p);
    }

    EXPECT_EQ(engine.get("k"), "new");
    auto results = engine.scan("k", "k");
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].second, "new");
}

// ---------------------------------------------------------------------------
// Bug 3: deleted keys resurrected. Reads treated a tombstone as "not here, keep
// looking", and compaction dropped tombstones while older values still existed
// in other tables.
// ---------------------------------------------------------------------------

TEST_P(StorageTest, DeleteShadowsValueInDeeperLevel) {
    LSMEngine engine(dir, 2, 3, blockFormat());
    engine.put("k", "v1");
    engine.put("p1", "x");  // flush
    engine.put("p2", "x");
    engine.put("p3", "x");  // flush
    engine.manualCompact(); // "k"="v1" moves below level 0
    engine.remove("k");
    engine.put("p4", "x");  // flush: tombstone for "k" in level 0

    EXPECT_EQ(engine.get("k"), "");
    EXPECT_TRUE(engine.scan("k", "k").empty());
}

TEST_P(StorageTest, DeleteSurvivesFurtherCompactionAndRestart) {
    {
        LSMEngine engine(dir, 2, 3, blockFormat());
        engine.put("k", "v1");
        engine.put("p1", "x");  // flush
        engine.put("p2", "x");
        engine.put("p3", "x");  // flush
        engine.manualCompact();
        engine.remove("k");
        engine.put("p4", "x");  // flush
        engine.put("p5", "x");
        engine.put("p6", "x");  // flush
        engine.manualCompact(); // tombstone and old value are compacted again
        EXPECT_EQ(engine.get("k"), "");
        EXPECT_TRUE(engine.scan("a", "z").size() == 6u);  // p1..p6, not k
    }
    LSMEngine engine(dir, 2, 3, blockFormat());
    EXPECT_EQ(engine.get("k"), "");
    for (const auto& [k, v] : engine.scan("a", "z")) EXPECT_NE(k, "k");
}

TEST_P(StorageTest, DeleteInNewerFileOfSameLevelSurvivesCompaction) {
    LSMEngine engine(dir, 2, 3, blockFormat());
    engine.put("k", "v1");
    engine.put("p1", "x");  // flush: level 0, id 1
    engine.remove("k");
    engine.put("p2", "x");  // flush: level 0, id 2 holds the tombstone
    EXPECT_EQ(engine.get("k"), "");

    engine.manualCompact();
    EXPECT_EQ(engine.get("k"), "");
    EXPECT_TRUE(engine.scan("k", "k").empty());
}

TEST_P(StorageTest, ScanHidesKeyDeletedInMemTable) {
    LSMEngine engine(dir, 100, 3, blockFormat());
    engine.put("k", "v1");
    engine.flush();
    engine.remove("k");  // tombstone only in the MemTable

    EXPECT_EQ(engine.get("k"), "");
    EXPECT_TRUE(engine.scan("a", "z").empty());
}

TEST_P(StorageTest, TombstonesAreDroppedWhenCompactedIntoLastLevel) {
    LSMEngine engine(dir, 2, 2, blockFormat());  // level 1 is the last level
    engine.put("k", "v");
    engine.put("p1", "x");  // flush
    engine.remove("k");
    engine.remove("p1");    // flush: both keys deleted
    engine.manualCompact();

    EXPECT_EQ(engine.get("k"), "");
    EXPECT_EQ(engine.get("p1"), "");
    EXPECT_TRUE(tableFiles().empty()) << "nothing live remains, so no table should be written";
}

// ---------------------------------------------------------------------------
// Bug 4: compaction deleted its inputs before writing its output, and nothing
// was fsynced. A failure (or crash) mid-compaction lost data.
// ---------------------------------------------------------------------------

TEST_P(StorageTest, FailedCompactionLosesNoData) {
    if (::geteuid() == 0) GTEST_SKIP() << "root ignores directory permissions";
    LSMEngine engine(dir, 2, 3, blockFormat());
    for (int i = 0; i < 4; ++i) engine.put(key(i), "v" + std::to_string(i));  // 2 flushes
    ASSERT_EQ(tableFilesInLevel(0).size(), 2u);

    // Make the output level unwritable so writing the compacted table fails.
    const fs::path level1 = fs::path(dir) / "ssTables" / "1";
    fs::create_directories(level1);
    fs::permissions(level1, fs::perms::owner_read | fs::perms::owner_exec, fs::perm_options::replace);

    EXPECT_ANY_THROW(engine.manualCompact());
    fs::permissions(level1, fs::perms::owner_all, fs::perm_options::replace);

    EXPECT_EQ(tableFilesInLevel(0).size(), 2u) << "inputs must survive a failed compaction";
    for (int i = 0; i < 4; ++i) EXPECT_EQ(engine.get(key(i)), "v" + std::to_string(i));

    // And the retried compaction succeeds.
    engine.manualCompact();
    for (int i = 0; i < 4; ++i) EXPECT_EQ(engine.get(key(i)), "v" + std::to_string(i));
}

TEST_P(StorageTest, StaleTempFilesFromACrashAreIgnoredAndRemoved) {
    {
        LSMEngine engine(dir, 1000, 3, blockFormat());
        engine.put("k", "v");
        engine.flush();
    }
    // Simulate a crash mid-write: a half-written temp table next to the real one.
    const fs::path stale = fs::path(dir) / "ssTables" / "0" / ("sstable_2" + ext() + ".tmp");
    { std::ofstream(stale) << "garbage"; }

    LSMEngine engine(dir, 1000, 3, blockFormat());
    EXPECT_FALSE(fs::exists(stale));
    EXPECT_EQ(engine.get("k"), "v");
}

TEST_P(StorageTest, FlushIsFsynced) {
    LSMEngine engine(dir, 1000, 3, blockFormat());
    engine.put("k", "v");
    const auto before = tablefs::durabilityStats();
    engine.flush();
    const auto after = tablefs::durabilityStats();
    EXPECT_GE(after.fileSyncs - before.fileSyncs, 2u) << "table and bloom file must be fsynced";
    EXPECT_GE(after.dirSyncs - before.dirSyncs, 1u) << "directory must be fsynced after rename";
}

// ---------------------------------------------------------------------------
// Block writer silently dropped entries that did not fit the current 4 KB
// block (Block::addEntry's false return was ignored), and could never store a
// value larger than a block.
// ---------------------------------------------------------------------------

TEST_P(StorageTest, LargeValuesSurviveFlush) {
    LSMEngine engine(dir, 1000, 3, blockFormat());
    std::map<std::string, std::string> expected;
    for (int i = 0; i < 40; ++i) {
        // Mix of sizes, including ones that leave a block just under "full"
        // and ones larger than a whole 4 KB block.
        const size_t size = (i % 4 == 0) ? 600 : (i % 4 == 1) ? 5000 : (i % 4 == 2) ? 1 : 3000;
        expected[key(i)] = std::string(size, static_cast<char>('a' + i % 26));
        engine.put(key(i), expected[key(i)]);
    }
    engine.flush();

    int correct = 0;
    for (const auto& [k, v] : expected) correct += engine.get(k) == v;
    EXPECT_EQ(correct, 40);
    EXPECT_EQ(engine.scan(key(0), key(39)).size(), 40u);
}

// ---------------------------------------------------------------------------
// Bug 6: every SSTable's bloom filter was 1,024 bits with 2 hashes regardless
// of key count, so large tables had filters that were almost all ones.
// ---------------------------------------------------------------------------

TEST_P(StorageTest, BloomFilterOfLargeTableRejectsAbsentKeys) {
    LSMEngine engine(dir, 100000, 3, blockFormat());
    for (int i = 0; i < 10000; ++i) engine.put(key(i), "v");
    engine.flush();
    auto tables = tableFilesInLevel(0);
    ASSERT_EQ(tables.size(), 1u);

    std::ifstream in(tables[0].string() + ".bloom", std::ios::binary);
    ASSERT_TRUE(in.is_open());
    std::string contents((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    BloomFilter bloom;
    bloom.deserialize(contents);

    for (int i = 0; i < 10000; ++i) ASSERT_TRUE(bloom.mightContain(key(i))) << "no false negatives";
    int falsePositives = 0;
    for (int i = 0; i < 10000; ++i) falsePositives += bloom.mightContain("absent" + std::to_string(i));
    // Target rate is 1%; allow for sampling noise.
    EXPECT_LT(falsePositives, 200) << "false-positive rate " << falsePositives / 100.0 << "%";
}

// ---------------------------------------------------------------------------
// Compaction only ran when the CLI called autoCompact(), and its trigger reused
// flushThreshold as a file count, so through the engine API level 0 grew by one
// table per flush and every lookup got slower.
// ---------------------------------------------------------------------------

TEST_P(StorageTest, FlushTriggersCompactionSoTableCountStaysBounded) {
    LSMEngine engine(dir, 10, 4, blockFormat());
    for (int i = 0; i < 2000; ++i) engine.put(key(i), "v" + std::to_string(i));  // 200 flushes

    EXPECT_LT(tableFilesInLevel(0).size(), 4u) << "level 0 should be compacted at 4 tables";
    EXPECT_LE(tableFiles().size(), 10u) << "total tables should stay bounded";
    int correct = 0;
    for (int i = 0; i < 2000; ++i) correct += engine.get(key(i)) == "v" + std::to_string(i);
    EXPECT_EQ(correct, 2000);
}
