# LSM Tree Storage Engine

A C++20 implementation of a **Log-Structured Merge-Tree (LSM Tree)** storage engine, demonstrating the core concepts behind modern databases like LevelDB, RocksDB, and Cassandra.

## Overview

This project implements a write-optimized key-value storage engine using LSM Tree architecture. It is a learning project: single-threaded, with no in-memory caching of on-disk tables, built to get the core mechanics right (read order, tombstones, crash-safe compaction, bloom filters) and to measure them honestly.

## Features

- **MemTable**: sorted in-memory writes (`std::map`)
- **Write-Ahead Log**: every write is logged before it is applied; replayed on startup, truncated after a flush
- **Block-based SSTables**: ~4 KB data blocks, a block index and a footer (a plain-text format is also available)
- **Bloom filters**: one per SSTable, sized from its key count for a target false-positive rate (1% by default)
- **Size-tiered compaction**: runs synchronously after a flush once a level holds 4 tables; tombstones are kept until the last level
- **Crash-safe table writes**: write to a temp file → fsync → rename → fsync directory; compaction deletes inputs only after its output is durable
- **Range queries** merged across the MemTable and every level
- **Benchmark with a read-correctness check**: every read is verified against what was written
- **100 Google Test tests**, run in CI with GCC, Clang and sanitizers

## Architecture

- **LSMEngine**: public API and flush/compaction scheduling
- **MemTable**: in-memory sorted map of the newest writes
- **WALWriter**: write-ahead log for crash recovery
- **table_files**: read order, lookup, scan and compaction logic shared by both table formats, plus durable file commits
- **BlockSSTable / SSTable**: the block-based and plain-text on-disk formats
- **BloomFilter**: per-table filter that lets lookups skip tables that cannot hold a key

For details (on-disk layout, recency invariant, compaction rules, durability), see [Architecture.md](Architecture.md).

## Build Requirements

- **C++20** compiler. CI builds and tests with GCC 14 and Clang 18 on Ubuntu 24.04 and Apple Clang on macOS.
- **CMake** 3.15 or higher
- **Operating system**: Linux or macOS (POSIX `fsync`/`rename`; Windows is not supported)

## Building the Project

```bash
git clone https://github.com/shizurame/lsmtree.git
cd lsmtree
cmake -S . -B build          # Release build by default
cmake --build build -j
ctest --test-dir build       # run the test suite

# Executables: build/lsm_cli, build/lsm_benchmark
```

## Usage

### Interactive CLI

Run the built executable to start the interactive command-line interface:

```bash
./lsm_cli
```

### Available Commands

```
Commands:
  put <key> <value>     # Insert or update a key-value pair
  get <key>             # Retrieve value for a given key
  delete <key>          # Mark a key for deletion (tombstone)
  scan <start> <end>    # Range query: retrieve all keys in [start, end]
  flush                 # Manually flush MemTable to disk
  compact               # Manually trigger compaction
  config                # Display current configuration
  read <filename> <key> # Read directly from an SSTable file
  exit                  # Shutdown and exit
```

### Example Session

```bash
> put name alice
> put age 25
> put city bangalore
> get name
alice

> put apple red
> put banana yellow
> put cherry red
> scan apple cherry
Found 3 results:
  apple -> red
  banana -> yellow
  cherry -> red

> delete age
> flush
> compact
> config
LSM Configuration:
  Base Directory: data
  Flush Threshold: 100
  Max Levels: 5
  Compaction Trigger: 4 tables/level
  Bloom False-Positive Rate: 0.010000
  Block-Based Format: enabled
> exit
```

## Configuration

The CLI reads a JSON file (`resources/lsm_config.json` by default). Every key is optional; a missing or invalid value keeps its default.

```json
{
  "baseDir": "data",
  "flushThreshold": 100,
  "maxLevels": 5,
  "compactionTrigger": 4,
  "bloomFalsePositiveRate": 0.01,
  "useBlockBasedFormat": true
}
```

- **baseDir**: directory for the WAL and SSTables
- **flushThreshold**: MemTable entries before it is flushed to a level-0 SSTable
- **maxLevels**: number of SSTable levels
- **compactionTrigger**: a level is merged into the next once it holds this many tables
- **bloomFalsePositiveRate**: target false-positive rate of each SSTable's bloom filter, which is sized from that table's key count
- **useBlockBasedFormat**: block-based `.blk` tables (default) or plain-text `.dat` tables

```bash
./lsm_cli                              # uses ./resources/lsm_config.json
./lsm_cli /path/to/custom_config.json
```

## How It Works

### Write path
1. The operation is appended to the WAL, then applied to the MemTable.
2. When the MemTable reaches `flushThreshold` entries it is written as a new level-0 SSTable with its bloom filter (temp file → fsync → rename → fsync directory), then the WAL is truncated.
3. Any level holding `compactionTrigger` tables is merged into the next level.

### Read path
1. MemTable first.
2. Then SSTables in recency order: level 0 to the deepest level, and within a level the highest file id first.
3. Each table's bloom filter is checked before the table is read.
4. The first version found decides. A tombstone means "deleted" and ends the search.

### Delete path
1. A tombstone is logged and written like any other value.
2. Compaction keeps tombstones until data reaches the last level, where the tombstone and the values it hides are dropped together.

### Crash recovery
1. On startup, leftover `*.tmp` files from an interrupted write are removed.
2. The WAL is replayed into the MemTable.
3. Tables are always complete: they only appear under their real name after being fsynced.

The WAL is flushed to the OS on every write but not fsynced, so writes survive a process crash but recent ones can be lost on power failure. See [Limitations](#limitations).

## Project Structure

```
lsmtree/
├── src/
│   ├── engine/
│   │   ├── lsm_engine.h/cpp       # Public API, flush and compaction scheduling
│   │   ├── memtable.h/cpp         # In-memory table
│   │   ├── wal_writer.h/cpp       # Write-ahead log
│   │   ├── table_files.h/cpp      # Read order, lookup/scan/compaction, durable commits
│   │   ├── block_sstable.h/cpp    # Block-based SSTable format
│   │   ├── block.h/cpp            # 4 KB data block
│   │   ├── sstable.h/cpp          # Plain-text SSTable format
│   │   └── sstableiterator.h/cpp  # Line iterator for plain-text tables
│   ├── utils/bloom_filter.h       # Per-table bloom filter
│   ├── config/lsm_config.h        # JSON configuration
│   ├── benchmark/benchmark.cpp    # Workloads with read-correctness check
│   └── cli/main.cpp               # Interactive CLI
├── tests/                         # Google Test suites (see tests/README.md)
├── bench/
│   ├── run.sh                     # Repeats the benchmark and prints medians
│   └── results/                   # Raw output behind the numbers below
├── resources/lsm_config.json
└── .github/workflows/ci.yml       # GCC, Clang, Apple Clang, ASan+UBSan
```

At runtime: `<baseDir>/wal.log` and `<baseDir>/ssTables/<level>/sstable_<id>.blk` (+ `.bloom`).

## Performance

### How it was measured

- **Machine:** Apple M3 (8 cores), 8 GB RAM, internal SSD, macOS 27.2.1. Not otherwise idle-controlled.
- **Build:** Apple Clang 21, CMake Release (`-O3 -DNDEBUG`), commit `297c00d` (later commits change only the order in which compaction deletes its inputs, and documentation).
- **Engine settings:** block-based tables, flush every 100 entries, compaction at 4 tables/level, 5 levels, bloom target 1%.
- **Data:** 100-byte random values, 13-byte keys. Workloads A, B, D and M first load `n/2` keys (untimed); C starts empty. Key choice is uniform (YCSB proper uses a zipfian distribution).
- **Timing:** single thread; each operation timed around the engine call only. Throughput = operations ÷ total time inside engine calls. The working set (about 1 MB at 10,000 ops, 11 MB at 100,000) stays in the OS page cache, so these are not disk-bound reads.
- **Correctness:** every read during a run is checked against what was written, then every written key plus 1,000 never-written keys are read back. Any wrong answer fails the run.
- **Repeats:** `bench/run.sh build 5 … -n 10000` and `bench/run.sh build 3 … -n 100000`; tables show medians. Raw output for every run: [`bench/results/m3-n10000.txt`](bench/results/m3-n10000.txt), [`bench/results/m3-n100000.txt`](bench/results/m3-n100000.txt).

### Results: 10,000 operations per workload (median of 5 runs)

| Workload | Mix | Throughput | p50 | p99 | Max |
|----------|-----|-----------:|----:|----:|----:|
| A | 50% read / 50% update | 4,324 ops/s | 215 µs | 484 µs | 47 ms |
| B | 95% read / 5% update | 3,430 ops/s | 301 µs | 406 µs | 20 ms |
| C | 100% insert | 7,382 ops/s | 22 µs | 4.9 ms | 56 ms |
| D | 95% read of newest 20% / 5% insert | 4,168 ops/s | 256 µs | 333 µs | 20 ms |
| M | 100% read of keys never written | 3,931 ops/s | 251 µs | 307 µs | 0.6 ms |

All 25 runs: every read correct. Across the 5 runs each workload's throughput stayed within 3% of its median.

### Results: 100,000 operations per workload (median of 3 runs)

| Workload | Throughput | p50 | p99 | Max |
|----------|-----------:|----:|----:|----:|
| A | 2,004 ops/s | 320 µs | 1.2 ms | 219 ms |
| B | 1,280 ops/s | 844 µs | 1.1 ms | 243 ms |
| C | 7,264 ops/s | 22 µs | 4.1 ms | 227 ms |
| D | 1,520 ops/s | 809 µs | 955 µs | 120 ms |
| M | 1,524 ops/s | 643 µs | 835 µs | 32 ms |

All 15 runs: every read correct. Throughput within 6% of the median across runs.

**Reading the numbers:**
- **Reads cost ~200–300 µs at 10,000 ops and ~650–850 µs at 100,000 ops** because nothing is cached in memory: each lookup lists the level directories, then for every table it checks reads the whole bloom filter file and, if needed, the table's footer, index and one block. Bloom files grow with the table (the last-level table's filter is ~60 KB at 100,000 ops), so read cost grows with data size. This is the engine's main weakness. A table cache that keeps filters and indexes in memory is the next improvement to make.
- **Inserts do not slow down with size** (7,382 vs 7,264 ops/s), but the worst-case insert grows (56 ms → 227 ms) because merging into the last level rewrites the whole last level.
- **Inserts take ~22 µs at the median.** One insert in 100 triggers a flush, which writes and fsyncs a table (`F_FULLFSYNC` on macOS, which also flushes the drive's cache) and sometimes a compaction, all on the writing thread. That is what the p99 (4.9 ms) and max (56 ms) reflect.
- Workload M has no long tail because it never writes, so it never flushes or compacts.

### Bloom filters (measured)

Counted by the engine during the same runs (`tablefs::readStats()`), summed over the 5 runs at 10,000 ops unless noted:

| Workload | SSTable probes | Skipped by bloom filter | False positives (of tables without the key) |
|----------|---------------:|------------------------:|--------------------------------------------:|
| M (absent keys) | 250,000 | 247,365 (98.9%) | 2,635 (1.05%) |
| M at 100,000 ops (3 runs) | 2,400,000 | 2,375,502 (99.0%) | 24,498 (1.02%) |
| A | 105,335 | 79,595 (75.6%) | 835 (1.04%) |
| B | 189,415 | 140,890 (74.4%) | 1,580 (1.11%) |
| D | 120,505 | 74,535 (61.9%) | 725 (0.96%) |

A skipped probe avoids reading that table's footer, index and data block. The bloom filter
file itself is still read from disk on every probe, so this is not the same as a ~99%
reduction in total I/O. The measured false-positive rate matches the 1% target.

### Running benchmarks

```bash
./build/lsm_benchmark                      # all workloads, 10,000 ops each
./build/lsm_benchmark -w B -n 100000       # one workload
./build/lsm_benchmark -h                   # options: value size, flush threshold, compaction trigger, bloom rate, --plain
bench/run.sh build 5 bench/results/out.txt -n 10000   # repeat and take medians
```

The benchmark exits with status 2 if any read returns a wrong value.

### Complexity Analysis

| Operation | Time Complexity | Notes |
|-----------|----------------|-------|
| PUT | O(log n) | MemTable uses std::map |
| GET | O(log n + t) table probes | t = number of SSTables (bounded by compaction); each probe reads a bloom filter, and a table read only on a bloom hit |
| DELETE | O(log n) | Writes tombstone marker |
| Flush | O(n log n) | Serializing sorted MemTable |
| Compaction | O(k·n log n) | Merging k files with n entries each |

**Space Complexity**: O(total keys) with write amplification during compaction

## Testing

100 Google Test tests across 8 suites; see [tests/README.md](tests/README.md) for the breakdown.
`tests/storage_test.cpp` covers the on-disk path end to end and runs each case against both
table formats: read-back after flush, restart and compaction; read order by level and file id;
deletes across levels, within a level and in the MemTable; a compaction whose output cannot be
written; stale temp files; values larger than a block; and the bloom filter's false-positive
rate on a 10,000-key table.

```bash
ctest --test-dir build --output-on-failure
./build/storage_test --gtest_filter='*Delete*'   # one group
```

CI (`.github/workflows/ci.yml`) runs the suite with GCC 14 and Clang 18 on Ubuntu, Apple Clang
on macOS, and under AddressSanitizer + UndefinedBehaviorSanitizer.

## Design Decisions & Trade-offs

**Included:**
- Block-based binary SSTables with a sparse block index
- Size-tiered compaction (simpler than leveled), run synchronously after flushes
- Write-ahead log with truncation after each flush
- Per-table bloom filters sized for a target false-positive rate
- Crash-safe table and compaction writes (temp file, fsync, rename)
- Range queries

**Intentionally excluded:**
- Concurrency (single-threaded by design)
- Block/table caching: every lookup reads bloom filters and indexes from disk
- Compression, checksums, MVCC/snapshots
- Leveled compaction

## Limitations

- **Read cost.** Nothing is cached between reads. Each `get` lists the level directories and opens each candidate table's bloom filter, footer/index and block. With the data set in the OS page cache, a read took ~200–300 µs at 10,000 ops and ~650–850 µs at 100,000 ops (see [Performance](#performance)). A table cache holding bloom filters and indexes in memory is the obvious next step.
- **WAL durability.** The WAL is flushed to the OS on every write but not fsynced. Writes survive a process crash; writes since the last flush can be lost on power failure or an OS crash. SSTables and compaction outputs are fsynced.
- **Key/value format.** The WAL is space-separated text, so keys must not contain spaces or newlines (plain-text tables also forbid tabs). `__TOMBSTONE__` is a reserved value, and an empty value reads the same as a missing key.
- **No checksums.** Corruption inside a table is not detected.
- **Platform.** POSIX only.

## Correctness Fixes (December 2026)

A review of the original version found that it could not be trusted with data. Each item below
was fixed with a test that failed before the fix (see the commit history on `fix-correctness`):

| Problem | Effect | Fix |
|---------|--------|-----|
| Lookups and scans ignored level directories | No flushed key could be read back (0 of 1,000 in the regression test) | Search `ssTables/<level>/`, level 0 first |
| `MemTable::size()` returned a reference to a temporary | Undefined behaviour; size checks returned garbage and tests crashed in optimised builds | Return by value |
| Tombstones skipped on read and dropped by compaction | Deleted keys came back | A tombstone ends a lookup; compaction keeps tombstones until the last level |
| Compaction deleted inputs before writing output; no fsync | A failed or interrupted compaction lost data | Write → fsync → rename → fsync dir → delete inputs |
| Read order by file mtime | Stale values whenever mtimes disagreed with level order | Order by level, then file id |
| Bloom filter fixed at 1,024 bits | 100% false-positive rate on a 10,000-key table | Sized per table from key count and target rate |
| Block writer ignored "block full" | Values silently dropped (18 of 40 kept in a test with 600-byte to 5 KB values) | Start a new block; oversized values get their own block |
| Compaction only ran from the CLI loop | Level 0 grew by one table per flush | Compact after each flush at 4 tables/level |
| Config parser failed on the last key | Settings silently replaced by defaults | Per-key parsing with defaults and warnings |
| Benchmark never checked results | The old throughput figures were measured against reads that could not find flushed data | Every read is verified; old figures removed |

## Learning Resources

**Recommended Reading:**
- "The Log-Structured Merge-Tree (LSM-Tree)" - O'Neil et al. (1996)
- [LevelDB Documentation](https://github.com/google/leveldb/blob/main/doc/index.md)
- [RocksDB Wiki](https://github.com/facebook/rocksdb/wiki)

**Related Projects:**
- [LevelDB](https://github.com/google/leveldb) - Google's LSM implementation
- [RocksDB](https://github.com/facebook/rocksdb) - Facebook's high-performance fork
- [Apache Cassandra](https://cassandra.apache.org/) - Distributed database using LSM Trees

## License

This is an educational project. Feel free to use and modify as needed.

## Author

Devesh Singh - Backend Software Engineer

## Acknowledgments

Inspired by the design of LevelDB, RocksDB, and the original LSM Tree paper.