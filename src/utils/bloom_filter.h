#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// Bloom filter with k hash functions derived from one 64-bit hash
// (Kirsch-Mitzenmacher double hashing). SSTables size it per table with
// BloomFilter::forKeys(n, p), which picks the bit count and k for a target
// false-positive rate p given n keys:
//     m = -n * ln(p) / (ln 2)^2        k = (m / n) * ln 2
//
// The hash is FNV-1a 64 plus a SplitMix64 finaliser: stable across compilers
// and standard libraries (std::hash is not), so filter files stay valid when
// the engine is rebuilt with a different toolchain.
class BloomFilter {
    public:
        static constexpr double kDefaultFalsePositiveRate = 0.01;

        explicit BloomFilter(const size_t numBits = 1024, const size_t numHashes = 2)
            : bits(std::max<size_t>(numBits, 1)),
              hashes(static_cast<uint32_t>(std::clamp<size_t>(numHashes, 1, 30))),
              filter((bits + 7) / 8, 0) {}

        // Sized for `expectedKeys` keys at the given false-positive rate.
        static BloomFilter forKeys(size_t expectedKeys, double falsePositiveRate = kDefaultFalsePositiveRate) {
            const double n = static_cast<double>(std::max<size_t>(expectedKeys, 1));
            const double p = std::clamp(falsePositiveRate, 1e-9, 0.5);
            const double ln2 = std::log(2.0);
            const double m = std::ceil(-n * std::log(p) / (ln2 * ln2));
            const size_t numBits = std::max<size_t>(static_cast<size_t>(m), 64);
            const size_t k = static_cast<size_t>(std::lround(static_cast<double>(numBits) / n * ln2));
            return BloomFilter(numBits, std::max<size_t>(k, 1));
        }

        void add(const std::string& key){
            const uint64_t h1 = hash(key);
            const uint64_t h2 = mix(h1) | 1;  // odd, so successive probes differ
            for (uint32_t i = 0; i < hashes; ++i) {
                const uint64_t bit = (h1 + i * h2) % bits;
                filter[bit / 8] |= static_cast<uint8_t>(1u << (bit % 8));
            }
        }

        bool mightContain(const std::string& key) const {
            const uint64_t h1 = hash(key);
            const uint64_t h2 = mix(h1) | 1;
            for (uint32_t i = 0; i < hashes; ++i) {
                const uint64_t bit = (h1 + i * h2) % bits;
                if (!(filter[bit / 8] & (1u << (bit % 8)))) return false;
            }
            return true;
        }

        size_t sizeInBits() const { return bits; }
        size_t numHashes() const { return hashes; }

        // Binary format: "BLM1" | uint64 numBits | uint32 numHashes | packed bits (LSB first).
        std::string serialize() const {
            std::string out(kMagic, 4);
            const uint64_t m = bits;
            out.append(reinterpret_cast<const char*>(&m), sizeof(m));
            out.append(reinterpret_cast<const char*>(&hashes), sizeof(hashes));
            out.append(reinterpret_cast<const char*>(filter.data()), filter.size());
            return out;
        }

        // Returns false (and leaves the filter unchanged) if `data` is not a valid filter.
        bool deserialize(const std::string& data) {
            constexpr size_t header = 4 + sizeof(uint64_t) + sizeof(uint32_t);
            if (data.size() < header || std::memcmp(data.data(), kMagic, 4) != 0) return false;
            uint64_t m = 0;
            uint32_t k = 0;
            std::memcpy(&m, data.data() + 4, sizeof(m));
            std::memcpy(&k, data.data() + 4 + sizeof(m), sizeof(k));
            if (m == 0 || k == 0 || k > 30 || data.size() != header + (m + 7) / 8) return false;
            bits = static_cast<size_t>(m);
            hashes = k;
            filter.assign(data.begin() + header, data.end());
            return true;
        }

    private:
        static constexpr char kMagic[5] = "BLM1";

        size_t bits;
        uint32_t hashes;
        std::vector<uint8_t> filter;

        // FNV-1a, 64-bit.
        static uint64_t hash(const std::string& key){
            uint64_t h = 1469598103934665603ULL;
            for (const unsigned char c : key) {
                h ^= c;
                h *= 1099511628211ULL;
            }
            return mix(h);
        }

        // SplitMix64 finaliser: spreads FNV's weak low bits.
        static uint64_t mix(uint64_t x){
            x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ULL;
            x ^= x >> 27; x *= 0x94d049bb133111ebULL;
            x ^= x >> 31;
            return x;
        }
};
