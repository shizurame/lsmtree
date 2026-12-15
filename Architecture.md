# LSM Tree Storage Engine: Architecture

## Contents
1. [Overview](#overview)
2. [Components](#components)
3. [On-disk layout and recency order](#on-disk-layout-and-recency-order)
4. [Write, read, delete and scan paths](#write-read-delete-and-scan-paths)
5. [Compaction](#compaction)
6. [Bloom filters](#bloom-filters)
7. [Durability and crash behaviour](#durability-and-crash-behaviour)
8. [Testing](#testing)
9. [Limitations](#limitations)

Measured performance, and how it was measured, is in the [README](README.md#performance).

---

## Overview

A single-threaded key-value store built as a Log-Structured Merge-Tree. Writes go to a
write-ahead log and an in-memory sorted table; full tables are flushed to immutable sorted
files (SSTables) on disk; a synchronous size-tiered compaction merges them down through
levels. Keys and values are byte strings; `get` returns `""` for a missing or deleted key.

```
put/remove ──► WAL (append) ──► MemTable (std::map)
                                   │ flushThreshold entries
                                   ▼
                     ssTables/0/  sstable_7  sstable_6  sstable_5     newest level
                                   │ compactionTrigger tables
                                   ▼
                     ssTables/1/  sstable_3  sstable_2
                                   ▼
                     ...
                     ssTables/N-1/ sstable_1                          last level: one table
```

## Components

| File | Role |
|------|------|
| `src/engine/lsm_engine.{h,cpp}` | Public API (`put`, `get`, `remove`, `scan`, `flush`, `manualCompact`); flush and compaction scheduling. |
| `src/engine/memtable.{h,cpp}` | `std::map` of the newest writes; deletes are stored as a tombstone value. |
| `src/engine/wal_writer.{h,cpp}` | Append-only text log (`PUT key value` / `DEL key`), replayed into the MemTable at startup, truncated after a flush. |
| `src/engine/table_files.{h,cpp}` | Format-independent logic: table listing and read order, `findNewest`, `scanNewest`, `compactLevel`, durable file commits, read/fsync counters. |
| `src/engine/block_sstable.{h,cpp}`, `block.{h,cpp}` | Default table format: ~4 KB data blocks, a block index and a footer. |
| `src/engine/sstable.{h,cpp}` | Alternative plain-text table format (`key<TAB>value` lines). |
| `src/utils/bloom_filter.h` | Per-table bloom filter, sized from the table's key count. |
| `src/config/lsm_config.h` | JSON configuration for the CLI. |
| `src/cli/main.cpp` | Interactive shell. |
| `src/benchmark/benchmark.cpp` | YCSB-style workloads with a read-correctness check. |

Both table formats plug into the same read and compaction code through `tablefs::TableFormat`
(per-file `lookup`, `scanRange`, `readAll`, `write`), so ordering and tombstone rules exist once.

## On-disk layout and recency order

```
<baseDir>/
├── wal.log
└── ssTables/
    ├── 0/  sstable_5.blk  sstable_5.blk.bloom  sstable_4.blk  sstable_4.blk.bloom ...
    ├── 1/  ...
    └── N-1/
```

**Recency invariant.** Everything in level *L* is newer than everything in level *L+1*, and
inside a level a higher file id is newer. Flushes always create the next id in level 0;
compaction moves a whole level into the next level as a new, highest-id table. So the search
order for the newest version of a key is: MemTable, then level 0 by descending id, then level 1
by descending id, and so on. File modification times are never consulted (they change on
copy/restore and say nothing about the age of the data inside a compaction output).

**Block format (`.blk`).** Data blocks of up to 4 KB (an entry larger than a block gets a block
of its own), then an index of `(firstKey, lastKey, offset, size)` per block, then a 20-byte
footer `(indexOffset, indexSize, numBlocks, magic 0xBEEFCAFE)`. A lookup reads the footer and
index, binary-searches the index, and reads one block. Integers are written in host byte order.

**Plain format (`.dat`).** Sorted `key<TAB>value` lines; lookups scan until the key or a larger
key is found.

## Write, read, delete and scan paths

**put / remove.** Append to the WAL, then apply to the MemTable (`remove` stores a tombstone).
When the MemTable holds `flushThreshold` entries it is flushed.

**flush.** Write the MemTable as a new level-0 table (durably, see below), clear the MemTable,
truncate the WAL, then run the compaction check.

**get.** Return the first version found, searching in recency order. For each table, its bloom
filter is checked first; only a "might contain" leads to reading the table. A tombstone is a
real answer ("deleted") and ends the search, so a delete in a newer table always hides older
values.

**scan(start, end).** Merge the MemTable range (tombstones included) with every table's entries
in the range, keeping the first version seen for each key in recency order, then drop
tombstones. Results are sorted by key.

## Compaction

Size-tiered and synchronous. After each flush, every level from 0 to N-2 that holds at least
`compactionTrigger` tables (default 4) is merged into one new table in the next level.
`manualCompact()` merges every non-empty level all the way down to the last level.

`tablefs::compactLevel(level)`:
1. Inputs are all tables of `level`, newest first. If `level + 1` is the last level, its
   existing tables are added as older inputs, so the last level stays a single table.
2. Merge, keeping the first (newest) version of each key, **tombstones included**.
3. Drop tombstones only if no table outside the inputs sits below `level`; otherwise an
   older value in such a table would reappear. In practice tombstones are dropped when merging
   into the last level.
4. Write the output table durably, and only then delete the inputs (oldest first) and fsync
   their directories.

Write amplification: a key may be rewritten once per level it passes through, and the last
level is rewritten whenever data is merged into it.

## Bloom filters

Each table has `<table>.bloom`, built by `BloomFilter::forKeys(n, p)` for its `n` keys and the
configured target false-positive rate `p` (default 1%):

- bits `m = ceil(-n ln p / (ln 2)^2)` (≈ 9.6 bits per key at 1%), hash count `k = round(m/n · ln 2)` (7 at 1%);
- probes `h1 + i·h2 mod m` from one 64-bit hash (FNV-1a + SplitMix64), which is stable across
  compilers and standard libraries;
- file format: `"BLM1"`, `uint64` bit count, `uint32` hash count, packed bits.

A missing or malformed filter is treated as "might contain", so it can cost a read but never
hide data. The benchmark reports how many table probes the filters skipped and how many false
positives occurred.

## Durability and crash behaviour

**Tables.** Every table and bloom filter is written to `<name>.tmp`, fsynced, renamed into
place (bloom filter first, table last), and the directory is fsynced. On macOS `fsync` does not
flush the drive's write cache, so `fcntl(F_FULLFSYNC)` is used there. Stale `.tmp` files are
removed at startup. A crash therefore leaves either no new table or a complete one.

**Flush.** The table is committed before the WAL is truncated: after a crash the data is in the
WAL, in the table, or in both (replaying the WAL just rewrites the same values).

**Compaction.** The output is committed before any input is deleted. A crash in between leaves
the same data in both places; reads stay correct because the inputs are in a newer position,
and the next compaction merges the duplicates away. Inputs are deleted oldest first, so if the
process dies part-way the inputs left behind are the newest ones and still win over the output
correctly. The order of unlinks within one directory is preserved across a *process* crash;
after a power loss it depends on the filesystem, as no fsync is issued between individual
deletes.

**WAL.** Each record is flushed to the OS on write (`std::unitbuf`) but **not fsynced**. Writes
survive a process crash; the writes since the last flush can be lost on power loss or an OS
crash.

## Testing

Google Test, registered with CTest. `tests/storage_test.cpp` covers the on-disk path end to
end and runs every case against both table formats: read-back after flush, restart and
compaction; read order when file mtimes disagree with level/id order; deletes across levels,
within a level and in the MemTable; tombstone garbage collection; a compaction whose output
cannot be written; stale temp files; fsync calls; values larger than a block; bloom filter
false-positive rate on a 10,000-key table; and bounded table counts under sustained writes.
CI (GitHub Actions) builds and tests with GCC and Clang on Linux, Apple Clang on macOS, and
under AddressSanitizer + UndefinedBehaviorSanitizer.

## Limitations

- Single-threaded: no internal locking; callers must serialise access.
- Nothing is cached in memory between reads: each `get` lists the level directories and opens
  each candidate table's bloom filter, footer/index and block. A table cache would remove most
  of these file operations.
- The WAL is not fsynced per write (see above).
- The WAL is a text format split on spaces: keys must not contain spaces or newlines. The plain
  table format additionally forbids tabs.
- The tombstone is stored as the reserved value `__TOMBSTONE__`; writing that value deletes the
  key. An empty value is indistinguishable from a missing key in `get`.
- No checksums: corruption inside a table is not detected (a bad footer is).
- POSIX only (uses `open`/`fsync`); not built or tested on Windows.
