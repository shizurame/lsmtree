# LSM Tree Tests

This directory contains unit and integration tests for the LSM Tree storage engine.

## Test Coverage

| File | Tests | What it covers |
|------|------:|----------------|
| `memtable_test.cpp` | 10 | put/get/update, tombstones, size, clear, ordering; `size()` returns by value |
| `bloom_filter_test.cpp` | 11 | add/contains, packed serialisation round-trip, malformed input, sizing from key count, measured false-positive rate at 1% and 0.1% |
| `wal_test.cpp` | 8 | logging puts/deletes, replay, missing/malformed files, values with spaces |
| `block_test.cpp` | 8 | block serialisation, size limits, oversized single entries, empty blocks |
| `integration_test.cpp` | 10 | engine put/get/delete, auto and manual flush, recovery from the WAL |
| `range_query_test.cpp` | 11 | MemTable and engine range scans, newest-value precedence, deleted keys |
| `config_test.cpp` | 8 | JSON loading, defaults, whitespace/comments, invalid and legacy keys |
| `storage_test.cpp` | 34 | 17 cases, each run against the block and plain table formats: read-back after flush, restart and compaction; read order by level and file id (not mtime); deletes across levels, within a level and in the MemTable; tombstone garbage collection; failed compaction loses no data; stale temp files; fsync on flush; values larger than a block; bloom false-positive rate on a 10,000-key table; bounded table count under sustained writes |

**Total: 100 tests.** CI runs them with GCC and Clang on Linux, Apple Clang on macOS, and under
AddressSanitizer + UndefinedBehaviorSanitizer (`.github/workflows/ci.yml`).

## Running Tests

### Build and Run All Tests

```bash
# From project root
cmake -S . -B build          # Release by default
cmake --build build -j

# Run all tests
ctest --test-dir build --output-on-failure

# Or run with verbose output
ctest --verbose
```

### Run Individual Test Suites

```bash
# From build directory
./memtable_test
./storage_test
./storage_test --gtest_filter='*Delete*'
./integration_test
```

### Run Specific Test Cases

```bash
# Run only tests matching a pattern
./memtable_test --gtest_filter=MemTableTest.PutAndGet
./integration_test --gtest_filter=LSMEngineTest.CrashRecovery
```

## Test Framework

Using **Google Test (gtest)** v1.14.0, automatically downloaded via CMake FetchContent.

## Adding New Tests

1. Create a new test file in `tests/` directory
2. Include necessary headers and Google Test
3. Write test cases using `TEST()` or `TEST_F()` macros
4. Update `CMakeLists.txt` to add the new test executable
5. Link against `GTest::gtest_main`
6. Register with `gtest_discover_tests()`

### Example Test Template

```cpp
#include <gtest/gtest.h>
#include "engine/component.h"

class ComponentTest : public ::testing::Test {
protected:
    void SetUp() override {
        // Setup code
    }

    void TearDown() override {
        // Cleanup code
    }
};

TEST_F(ComponentTest, BasicFunctionality) {
    // Test code
    EXPECT_EQ(actual, expected);
    ASSERT_TRUE(condition);
}
```

## Test Best Practices

1. **Isolation**: Each test should be independent
2. **Cleanup**: Use SetUp/TearDown to clean test artifacts
3. **Assertions**: Use EXPECT_* for non-fatal, ASSERT_* for fatal checks
4. **Naming**: Use descriptive test names (TestSuite.WhatIsBeingTested)
5. **Coverage**: Test both happy paths and edge cases

## Benchmarking

The benchmark checks every read it performs against what was written and exits non-zero on
any wrong answer. See the main [README](../README.md#performance) for workloads and results.

## Code Coverage

To generate code coverage reports (requires gcov/lcov):

```bash
# Build with coverage flags
cmake -DCMAKE_CXX_FLAGS="--coverage" ..
make
ctest

# Generate coverage report
lcov --capture --directory . --output-file coverage.info
lcov --remove coverage.info '/usr/*' --output-file coverage.info
genhtml coverage.info --output-directory coverage_html
```