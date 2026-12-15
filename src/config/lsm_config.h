#pragma once
#include <algorithm>
#include <cctype>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>

// Engine configuration, loaded from a small flat JSON object. Every key is
// optional; a missing or malformed value keeps its default.
//
//   {
//     "baseDir": "data",
//     "flushThreshold": 100,
//     "maxLevels": 5,
//     "compactionTrigger": 4,
//     "bloomFalsePositiveRate": 0.01,
//     "useBlockBasedFormat": true
//   }
struct LSMConfig {
    std::string baseDir = "data";
    int flushThreshold = 100;            // MemTable entries per flush
    int maxLevels = 5;                   // SSTable levels 0 .. maxLevels-1
    int compactionTrigger = 4;           // tables per level before it is merged down
    double bloomFalsePositiveRate = 0.01;  // per-table bloom filter target
    bool useBlockBasedFormat = true;     // .blk (block-based) vs .dat (plain text)

    static LSMConfig load(const std::string& filepath) {
        LSMConfig config;
        std::ifstream file(filepath);

        if (!file.is_open()) {
            std::cerr << "Warning: Could not open config file '" << filepath
                      << "'. Using default configuration." << std::endl;
            return config;
        }

        // Drop "//" comment lines; keep everything else (including spaces inside strings).
        std::string line, content;
        while (std::getline(file, line)) {
            const auto first = line.find_first_not_of(" \t\r");
            if (first != std::string::npos && line.compare(first, 2, "//") == 0) continue;
            content += line;
            content += '\n';
        }

        assign(content, "baseDir", config.baseDir, [](const std::string& raw) { return parseString(raw); });
        assign(content, "flushThreshold", config.flushThreshold, parsePositiveInt);
        assign(content, "maxLevels", config.maxLevels, parsePositiveInt);
        assign(content, "compactionTrigger", config.compactionTrigger, parsePositiveInt);
        assign(content, "bloomFalsePositiveRate", config.bloomFalsePositiveRate, parseRate);
        assign(content, "useBlockBasedFormat", config.useBlockBasedFormat, parseBool);

        if (rawValue(content, "bloomFilterSize")) {
            std::cerr << "Note: 'bloomFilterSize' is no longer used; bloom filters are sized per "
                         "SSTable from its key count. Set 'bloomFalsePositiveRate' instead." << std::endl;
        }
        return config;
    }

    void print() const {
        std::cout << "LSM Configuration:" << std::endl;
        std::cout << "  Base Directory: " << baseDir << std::endl;
        std::cout << "  Flush Threshold: " << flushThreshold << std::endl;
        std::cout << "  Max Levels: " << maxLevels << std::endl;
        std::cout << "  Compaction Trigger: " << compactionTrigger << " tables/level" << std::endl;
        std::cout << "  Bloom False-Positive Rate: " << bloomFalsePositiveRate << std::endl;
        std::cout << "  Block-Based Format: " << (useBlockBasedFormat ? "enabled" : "disabled") << std::endl;
    }

private:
    // The raw text of a key's value: a quoted string (quotes included) or the
    // token up to the next ',', '}' or newline. nullopt if the key is absent.
    static std::optional<std::string> rawValue(const std::string& content, const std::string& key) {
        const std::string quoted = "\"" + key + "\"";
        size_t pos = content.find(quoted);
        if (pos == std::string::npos) return std::nullopt;
        pos = content.find_first_not_of(" \t\r\n", pos + quoted.size());
        if (pos == std::string::npos || content[pos] != ':') return std::nullopt;
        pos = content.find_first_not_of(" \t\r\n", pos + 1);
        if (pos == std::string::npos) return std::string{};

        if (content[pos] == '"') {
            const size_t end = content.find('"', pos + 1);
            if (end == std::string::npos) return std::string{};
            return content.substr(pos, end - pos + 1);
        }
        const size_t end = content.find_first_of(",}\n", pos);
        std::string token = content.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back()))) token.pop_back();
        return token;
    }

    template <typename T, typename Parse>
    static void assign(const std::string& content, const std::string& key, T& target, Parse parse) {
        const auto raw = rawValue(content, key);
        if (!raw) return;  // absent: keep default
        try {
            target = parse(*raw);
        } catch (const std::exception& e) {
            std::cerr << "Warning: invalid value for '" << key << "' (" << e.what()
                      << "); using default." << std::endl;
        }
    }

    static std::string parseString(const std::string& raw) {
        if (raw.size() < 2 || raw.front() != '"' || raw.back() != '"') {
            throw std::invalid_argument("expected a quoted string");
        }
        return raw.substr(1, raw.size() - 2);
    }

    static int parsePositiveInt(const std::string& raw) {
        size_t used = 0;
        const int v = std::stoi(raw, &used);
        if (used != raw.size() || v <= 0) throw std::invalid_argument("expected a positive integer");
        return v;
    }

    static double parseRate(const std::string& raw) {
        size_t used = 0;
        const double v = std::stod(raw, &used);
        if (used != raw.size() || !(v > 0.0 && v < 1.0)) throw std::invalid_argument("expected a rate in (0, 1)");
        return v;
    }

    static bool parseBool(const std::string& raw) {
        if (raw == "true") return true;
        if (raw == "false") return false;
        throw std::invalid_argument("expected true or false");
    }
};
