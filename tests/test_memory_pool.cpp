#include <gtest/gtest.h>
#include "../src/cpp/filesystem/MemoryPool.hpp"
#include <memguard/MemGuard.hpp>

using namespace wfs;

// ----------------------------------------------------------------
// MemoryPool (slab allocator — unchanged, still used by tests directly)
// ----------------------------------------------------------------

TEST(MemoryPool, AllocFree) {
    MemoryPool pool(4);
    auto* b = pool.alloc();
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(pool.allocated(), 1u);
    pool.free(b);
    EXPECT_EQ(pool.allocated(), 0u);
}

TEST(MemoryPool, ExceedsInitialExpands) {
    MemoryPool pool(2);
    std::vector<std::uint8_t*> ptrs;
    for (int i = 0; i < 10; ++i) {
        auto* b = pool.alloc();
        ASSERT_NE(b, nullptr);
        ptrs.push_back(b);
    }
    EXPECT_EQ(pool.allocated(), 10u);
    for (auto* p : ptrs) pool.free(p);
    EXPECT_EQ(pool.allocated(), 0u);
}

TEST(MemoryPool, BlockSize) {
    MemoryPool pool;
    EXPECT_EQ(pool.block_size(), MemoryPool::kBlockSize);
}

// ----------------------------------------------------------------
// BlockBuffer — backed by MemGuard; initialise the singleton once
// per suite via SetUpTestSuite.
// ----------------------------------------------------------------

class BlockBufferTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        auto& mg = memguard::MemGuard::instance();
        if (!mg.isInitialized()) {
            memguard::MemGuardConfig cfg;
            cfg.poolMaxBytes  = 16ULL * 1024 * 1024;  // 16 MB — plenty for tests
            cfg.poolMinBytes  = 2ULL  * 1024 * 1024;
            cfg.pageSize      = BlockBuffer::kBlockSize;
            mg.init(cfg);
        }
    }
};

TEST_F(BlockBufferTest, ResizeAndReadWrite) {
    BlockBuffer buf;

    EXPECT_TRUE(buf.resize(100));
    EXPECT_EQ(buf.size(), 100u);

    std::vector<std::uint8_t> src(100);
    for (int i = 0; i < 100; ++i) src[i] = static_cast<std::uint8_t>(i);
    EXPECT_EQ(buf.write(0, src.data(), 100), 100u);

    std::vector<std::uint8_t> dst(100, 0);
    EXPECT_EQ(buf.read(0, dst.data(), 100), 100u);
    EXPECT_EQ(src, dst);
}

TEST_F(BlockBufferTest, MultiBlockReadWrite) {
    BlockBuffer buf;

    const std::size_t sz = BlockBuffer::kBlockSize * 3 + 100;
    ASSERT_TRUE(buf.resize(sz));

    std::vector<std::uint8_t> src(sz);
    for (std::size_t i = 0; i < sz; ++i) src[i] = static_cast<std::uint8_t>(i & 0xFF);
    buf.write(0, src.data(), sz);

    std::vector<std::uint8_t> dst(sz, 0);
    buf.read(0, dst.data(), sz);
    EXPECT_EQ(src, dst);
}

TEST_F(BlockBufferTest, PartialRead) {
    BlockBuffer buf;
    ASSERT_TRUE(buf.resize(10));

    std::uint8_t in[10] = {0,1,2,3,4,5,6,7,8,9};
    buf.write(0, in, 10);

    std::uint8_t out[4] = {};
    EXPECT_EQ(buf.read(3, out, 4), 4u);
    EXPECT_EQ(out[0], 3); EXPECT_EQ(out[3], 6);
}

TEST_F(BlockBufferTest, ReadBeyondEnd) {
    BlockBuffer buf;
    ASSERT_TRUE(buf.resize(5));

    std::uint8_t out[10] = {};
    std::size_t n = buf.read(3, out, 10);
    EXPECT_EQ(n, 2u);
}

TEST_F(BlockBufferTest, ShrinkReleasesBlocks) {
    auto& mg = memguard::MemGuard::instance();
    BlockBuffer buf;

    ASSERT_TRUE(buf.resize(BlockBuffer::kBlockSize * 4));
    EXPECT_EQ(mg.poolAllocatedBytes(), 4u * BlockBuffer::kBlockSize);

    ASSERT_TRUE(buf.resize(BlockBuffer::kBlockSize));
    EXPECT_EQ(mg.poolAllocatedBytes(), 1u * BlockBuffer::kBlockSize);
}

TEST_F(BlockBufferTest, ClearReleasesAll) {
    auto& mg = memguard::MemGuard::instance();
    BlockBuffer buf;

    ASSERT_TRUE(buf.resize(BlockBuffer::kBlockSize * 3));
    buf.clear();
    EXPECT_EQ(buf.size(), 0u);
    EXPECT_EQ(mg.poolAllocatedBytes(), 0u);
}
