// YCSB-style benchmark for the LSM engine, with a built-in read-correctness check.
//
// Every get() issued during a workload is compared against an in-memory model of
// what was written, and after each workload every key written is read back (and
// a sample of never-written keys must read as absent). Any mismatch fails the run
// with a non-zero exit code, so a throughput number is only printed for an engine
// that returned the right answers.
//
// Timing: single thread. Each operation is timed individually around the engine
// call only; throughput = operations / total time inside engine calls, so the
// benchmark's own key generation and verification are excluded.
#include "../engine/lsm_engine.h"
#include "../engine/table_files.h"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

struct BenchmarkConfig {
    int numOperations = 10000;
    int valueSize = 100;  // bytes
    int flushThreshold = 100;
    int maxLevels = 5;
    int compactionTrigger = 4;
    double bloomFpr = 0.01;
    bool blockFormat = true;
    std::string workload = "all";  // all, A, B, C, D, M
    std::string baseDir = (fs::temp_directory_path() / "lsm_bench").string();
};

struct Metrics {
    std::vector<double> latencies_us;
    double engineSeconds = 0;

    void record(Clock::duration d) {
        const double us = std::chrono::duration<double, std::micro>(d).count();
        latencies_us.push_back(us);
        engineSeconds += us / 1e6;
    }
    double throughput() const { return engineSeconds > 0 ? latencies_us.size() / engineSeconds : 0; }
    double percentile(double p) const {
        if (latencies_us.empty()) return 0;
        std::vector<double> s = latencies_us;
        std::sort(s.begin(), s.end());
        size_t i = static_cast<size_t>(s.size() * p / 100.0);
        return s[std::min(i, s.size() - 1)];
    }
    double max() const {
        return latencies_us.empty() ? 0 : *std::max_element(latencies_us.begin(), latencies_us.end());
    }
};

// Tracks what the engine should return and counts disagreements.
struct Model {
    std::unordered_map<std::string, std::string> expected;
    long checkedReads = 0;
    long wrongReads = 0;

    void check(const std::string& key, const std::string& actual) {
        static const std::string absent;
        ++checkedReads;
        auto it = expected.find(key);
        const std::string& want = it == expected.end() ? absent : it->second;
        if (actual != want) {
            if (wrongReads < 5) {
                std::cerr << "  WRONG READ key=" << key << " got " << actual.size()
                          << " bytes, expected " << want.size() << " bytes\n";
            }
            ++wrongReads;
        }
    }
};

std::string makeKey(int id) {
    std::ostringstream oss;
    oss << "user" << std::setfill('0') << std::setw(9) << id;
    return oss.str();
}

std::string makeValue(int size, std::mt19937& gen) {
    static const char charset[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    std::uniform_int_distribution<> dist(0, sizeof(charset) - 2);
    std::string value(size, ' ');
    for (auto& c : value) c = charset[dist(gen)];
    return value;
}

class Run {
public:
    Run(const BenchmarkConfig& cfg, const std::string& name)
        : cfg(cfg), dir((fs::path(cfg.baseDir) / name).string()) {
        fs::remove_all(dir);
        fs::create_directories(dir);
        engine = std::make_unique<LSMEngine>(dir, cfg.flushThreshold, cfg.maxLevels, cfg.blockFormat,
                                             cfg.bloomFpr, cfg.compactionTrigger);
    }
    ~Run() {
        engine.reset();
        fs::remove_all(dir);
    }

    void load(int n, std::mt19937& gen) {
        for (int i = 0; i < n; ++i) put(makeKey(i), makeValue(cfg.valueSize, gen), /*timed=*/false);
    }

    void put(const std::string& key, std::string value, bool timed = true) {
        const auto t0 = Clock::now();
        engine->put(key, value);
        const auto t1 = Clock::now();
        if (timed) metrics.record(t1 - t0);
        model.expected[key] = std::move(value);
    }

    void get(const std::string& key) {
        const auto t0 = Clock::now();
        std::string actual = engine->get(key);
        const auto t1 = Clock::now();
        metrics.record(t1 - t0);
        model.check(key, actual);  // outside the timed region
    }

    // Untimed: every key ever written must read back correctly; never-written keys must be absent.
    void verifyAll(int absentProbes) {
        for (const auto& [key, value] : model.expected) {
            ++finalChecked;
            if (engine->get(key) != value) ++finalWrong;
        }
        for (int i = 0; i < absentProbes; ++i) {
            ++finalChecked;
            if (!engine->get("absent" + std::to_string(i)).empty()) ++finalWrong;
        }
    }

    void report(const std::string& title, const tablefs::ReadStats& rs, const tablefs::DurabilityStats& ds) const {
        std::cout << "\n== " << title << " ==\n";
        std::cout << std::fixed;
        std::cout << "  ops: " << metrics.latencies_us.size() << "   throughput: " << std::setprecision(0)
                  << metrics.throughput() << " ops/s\n";
        std::cout << std::setprecision(1) << "  latency us  p50 " << metrics.percentile(50) << "  p95 "
                  << metrics.percentile(95) << "  p99 " << metrics.percentile(99) << "  p99.9 "
                  << metrics.percentile(99.9) << "  max " << metrics.max() << "\n";
        std::cout << "  reads checked during run: " << model.checkedReads - model.wrongReads << "/"
                  << model.checkedReads << " correct\n";
        std::cout << "  final read-back: " << finalChecked - finalWrong << "/" << finalChecked
                  << " correct (" << model.expected.size() << " written keys + absent-key probes)\n";

        const auto notInTable = rs.bloomSkips + rs.lookupMisses;
        std::cout << "  SSTable probes during run: " << rs.tablesConsidered << ", skipped by bloom: "
                  << rs.bloomSkips;
        if (rs.tablesConsidered) {
            std::cout << " (" << std::setprecision(1) << 100.0 * rs.bloomSkips / rs.tablesConsidered << "%)";
        }
        std::cout << ", bloom false positives: " << rs.lookupMisses;
        if (notInTable) {
            std::cout << " (" << std::setprecision(2) << 100.0 * rs.lookupMisses / notInTable
                      << "% of tables without the key)";
        }
        std::cout << "\n  fsyncs during run: " << ds.fileSyncs << " file, " << ds.dirSyncs << " dir\n";
        std::cout << "  tables at end:";
        for (int l = 0; l < cfg.maxLevels; ++l) {
            std::cout << " L" << l << "="
                      << tablefs::listLevel(dir + "/ssTables", l, cfg.blockFormat ? ".blk" : ".dat").size();
        }
        std::cout << "\n";
        std::cout << "RESULT," << title.substr(0, 1) << "," << metrics.latencies_us.size() << ","
                  << std::setprecision(0) << metrics.throughput() << "," << std::setprecision(1)
                  << metrics.percentile(50) << "," << metrics.percentile(99) << "," << metrics.max() << ","
                  << rs.tablesConsidered << "," << rs.bloomSkips << "," << rs.lookupMisses << ","
                  << (ok() ? "ok" : "WRONG") << "\n";
    }

    bool ok() const { return model.wrongReads == 0 && finalWrong == 0; }

    const BenchmarkConfig& cfg;
    std::string dir;
    std::unique_ptr<LSMEngine> engine;
    Metrics metrics;
    Model model;
    long finalChecked = 0;
    long finalWrong = 0;
};

using Body = std::function<void(Run&, std::mt19937&)>;

bool runWorkload(const BenchmarkConfig& cfg, const std::string& title, bool preload, const Body& body) {
    Run run(cfg, title.substr(0, 1));
    std::mt19937 gen(42);  // fixed seed: identical operation sequence every run
    if (preload) run.load(cfg.numOperations / 2, gen);

    tablefs::resetReadStats();
    const auto syncBefore = tablefs::durabilityStats();
    body(run, gen);
    const auto rs = tablefs::readStats();
    auto ds = tablefs::durabilityStats();
    ds.fileSyncs -= syncBefore.fileSyncs;
    ds.dirSyncs -= syncBefore.dirSyncs;

    run.verifyAll(1000);
    run.report(title, rs, ds);
    return run.ok();
}

void printUsage(const char* prog) {
    std::cout << "Usage: " << prog << " [options]\n"
              << "  -w <A|B|C|D|M|all>  workload [all]\n"
              << "  -n <ops>            operations per workload [10000]; A/B/D/M preload n/2 keys\n"
              << "  -v <bytes>          value size [100]\n"
              << "  -f <entries>        MemTable flush threshold [100]\n"
              << "  -t <tables>         compaction trigger, tables per level [4]\n"
              << "  -p <rate>           bloom filter target false-positive rate [0.01]\n"
              << "  --plain             use the plain-text SSTable format instead of block-based\n"
              << "  -d <dir>            working directory [<tmp>/lsm_bench]\n"
              << "\nWorkloads (uniform key choice; YCSB proper uses a zipfian distribution):\n"
              << "  A  50% read / 50% update of existing keys\n"
              << "  B  95% read / 5% update of existing keys\n"
              << "  C  100% insert of new keys (no preload)\n"
              << "  D  95% read of the most recent 20% of keys / 5% insert\n"
              << "  M  100% read of keys that were never written (negative lookups)\n";
}

int main(int argc, char* argv[]) {
    BenchmarkConfig cfg;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) { printUsage(argv[0]); std::exit(1); }
            return argv[++i];
        };
        if (arg == "-h" || arg == "--help") { printUsage(argv[0]); return 0; }
        else if (arg == "-w") cfg.workload = next();
        else if (arg == "-n") cfg.numOperations = std::stoi(next());
        else if (arg == "-v") cfg.valueSize = std::stoi(next());
        else if (arg == "-f") cfg.flushThreshold = std::stoi(next());
        else if (arg == "-t") cfg.compactionTrigger = std::stoi(next());
        else if (arg == "-p") cfg.bloomFpr = std::stod(next());
        else if (arg == "-d") cfg.baseDir = next();
        else if (arg == "--plain") cfg.blockFormat = false;
        else { std::cerr << "Unknown argument: " << arg << "\n"; printUsage(argv[0]); return 1; }
    }
    if (cfg.numOperations < 2) { std::cerr << "-n must be at least 2\n"; return 1; }

    std::cout << "LSM benchmark: " << cfg.numOperations << " ops/workload, " << cfg.valueSize
              << "-byte values, flush every " << cfg.flushThreshold << " entries, compaction at "
              << cfg.compactionTrigger << " tables/level, " << cfg.maxLevels << " levels, bloom target "
              << cfg.bloomFpr << ", " << (cfg.blockFormat ? "block" : "plain") << " SSTables\n"
              << "RESULT,workload,ops,ops_per_s,p50_us,p99_us,max_us,table_probes,bloom_skips,bloom_fp,check\n";

    const int preload = cfg.numOperations / 2;
    bool allOk = true;
    auto want = [&](char w) { return cfg.workload == "all" || cfg.workload == std::string(1, w); };

    if (want('A')) allOk &= runWorkload(cfg, "A: 50% read / 50% update", true, [&](Run& r, std::mt19937& g) {
        std::uniform_int_distribution<> op(0, 1), key(0, preload - 1);
        for (int i = 0; i < cfg.numOperations; ++i) {
            const std::string k = makeKey(key(g));
            if (op(g) == 0) r.get(k); else r.put(k, makeValue(cfg.valueSize, g));
        }
    });
    if (want('B')) allOk &= runWorkload(cfg, "B: 95% read / 5% update", true, [&](Run& r, std::mt19937& g) {
        std::uniform_int_distribution<> op(0, 99), key(0, preload - 1);
        for (int i = 0; i < cfg.numOperations; ++i) {
            const std::string k = makeKey(key(g));
            if (op(g) < 95) r.get(k); else r.put(k, makeValue(cfg.valueSize, g));
        }
    });
    if (want('C')) allOk &= runWorkload(cfg, "C: 100% insert", false, [&](Run& r, std::mt19937& g) {
        for (int i = 0; i < cfg.numOperations; ++i) r.put(makeKey(i), makeValue(cfg.valueSize, g));
    });
    if (want('D')) allOk &= runWorkload(cfg, "D: 95% read latest / 5% insert", true, [&](Run& r, std::mt19937& g) {
        std::uniform_int_distribution<> op(0, 99);
        int maxKey = preload;
        for (int i = 0; i < cfg.numOperations; ++i) {
            if (op(g) < 95) {
                const int window = std::max(100, maxKey / 5);
                std::uniform_int_distribution<> recent(std::max(0, maxKey - window), maxKey - 1);
                r.get(makeKey(recent(g)));
            } else {
                r.put(makeKey(maxKey++), makeValue(cfg.valueSize, g));
            }
        }
    });
    if (want('M')) allOk &= runWorkload(cfg, "M: 100% read of absent keys", true, [&](Run& r, std::mt19937&) {
        for (int i = 0; i < cfg.numOperations; ++i) r.get("missing" + std::to_string(i));
    });

    std::cout << "\n" << (allOk ? "All reads correct." : "READ CHECK FAILED: the engine returned wrong values.")
              << "\n";
    return allOk ? 0 : 2;
}
