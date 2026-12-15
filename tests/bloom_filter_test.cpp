#include <gtest/gtest.h>
#include "utils/bloom_filter.h"

class BloomFilterTest : public ::testing::Test {
protected:
    BloomFilter bloom{1024};
};

TEST_F(BloomFilterTest, BasicAddAndContains) {
    bloom.add("key1");
    bloom.add("key2");
    bloom.add("key3");

    EXPECT_TRUE(bloom.mightContain("key1"));
    EXPECT_TRUE(bloom.mightContain("key2"));
    EXPECT_TRUE(bloom.mightContain("key3"));
}

TEST_F(BloomFilterTest, NonExistentKeyMayReturnFalse) {
    bloom.add("existing_key");

    // This key was never added, so bloom filter should
    // either return false (correct) or true (false positive)
    // We can't assert false positives, but we can verify
    // the added key is definitely present
    EXPECT_TRUE(bloom.mightContain("existing_key"));
}

TEST_F(BloomFilterTest, EmptyBloomFilter) {
    // Empty bloom filter should return false for any key
    EXPECT_FALSE(bloom.mightContain("any_key"));
    EXPECT_FALSE(bloom.mightContain("another_key"));
}

TEST_F(BloomFilterTest, SerializeAndDeserialize) {
    bloom.add("key1");
    bloom.add("key2");
    bloom.add("key3");

    std::string serialized = bloom.serialize();

    BloomFilter bloom2{1024};
    bloom2.deserialize(serialized);

    EXPECT_TRUE(bloom2.mightContain("key1"));
    EXPECT_TRUE(bloom2.mightContain("key2"));
    EXPECT_TRUE(bloom2.mightContain("key3"));
}

TEST_F(BloomFilterTest, SerializedFormIsPackedAndRoundTrips) {
    bloom.add("test_key");
    std::string serialized = bloom.serialize();
    // 16-byte header ("BLM1", uint64 bits, uint32 hashes) + 1024 bits packed into 128 bytes.
    EXPECT_EQ(serialized.size(), 16u + 128u);

    BloomFilter restored{8};
    ASSERT_TRUE(restored.deserialize(serialized));
    EXPECT_EQ(restored.sizeInBits(), 1024u);
    EXPECT_EQ(restored.numHashes(), bloom.numHashes());
    EXPECT_TRUE(restored.mightContain("test_key"));
}

TEST_F(BloomFilterTest, DeserializeRejectsMalformedInput) {
    BloomFilter b{64};
    EXPECT_FALSE(b.deserialize(""));
    EXPECT_FALSE(b.deserialize("0101010101"));                 // old ASCII format
    EXPECT_FALSE(b.deserialize(bloom.serialize().substr(0, 20))); // truncated
    EXPECT_EQ(b.sizeInBits(), 64u);                              // unchanged on failure
}

TEST(BloomFilterSizing, SizedFromKeyCountAndTargetRate) {
    // m = -n ln p / (ln 2)^2 ~= 9.59 bits/key and k ~= 7 for p = 1%
    BloomFilter b = BloomFilter::forKeys(10000, 0.01);
    EXPECT_NEAR(static_cast<double>(b.sizeInBits()) / 10000, 9.59, 0.05);
    EXPECT_EQ(b.numHashes(), 7u);

    BloomFilter tiny = BloomFilter::forKeys(1, 0.01);
    EXPECT_GE(tiny.sizeInBits(), 64u);
}

TEST(BloomFilterSizing, MeasuredFalsePositiveRateMatchesTarget) {
    for (double target : {0.01, 0.001}) {
        BloomFilter b = BloomFilter::forKeys(20000, target);
        for (int i = 0; i < 20000; ++i) b.add("present" + std::to_string(i));
        for (int i = 0; i < 20000; ++i) ASSERT_TRUE(b.mightContain("present" + std::to_string(i)));

        int fp = 0;
        const int probes = 200000;
        for (int i = 0; i < probes; ++i) fp += b.mightContain("absent" + std::to_string(i));
        const double rate = static_cast<double>(fp) / probes;
        EXPECT_LT(rate, target * 1.5) << "target " << target;
        EXPECT_GT(rate, target * 0.5) << "target " << target;
    }
}

TEST_F(BloomFilterTest, DifferentKeysProduceDifferentPatterns) {
    BloomFilter bloom1{1024};
    BloomFilter bloom2{1024};

    bloom1.add("key1");
    bloom2.add("key2");

    // While there might be collisions, different keys
    // should generally produce different patterns
    std::string serialized1 = bloom1.serialize();
    std::string serialized2 = bloom2.serialize();

    EXPECT_NE(serialized1, serialized2);
}

TEST_F(BloomFilterTest, CustomSize) {
    BloomFilter small_bloom{512};
    small_bloom.add("key1");

    EXPECT_EQ(small_bloom.sizeInBits(), 512u);

    EXPECT_TRUE(small_bloom.mightContain("key1"));
}

TEST_F(BloomFilterTest, MultipleAddsOfSameKey) {
    bloom.add("key1");
    bloom.add("key1");
    bloom.add("key1");

    // Adding the same key multiple times should still work
    EXPECT_TRUE(bloom.mightContain("key1"));
}