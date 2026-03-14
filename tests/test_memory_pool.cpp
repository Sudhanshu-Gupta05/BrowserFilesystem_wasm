#include <gtest/gtest.h>
#include "../src/cpp/filesystem/MemoryPool.hpp"

using namespace wfs;

// ----------------------------------------------------------------
// MemoryPool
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
    MemoryPool pool(2);   // only 2 initial blocks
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
// BlockBuffer
// ----------------------------------------------------------------

TEST(BlockBuffer, ResizeAndReadWrite) {
    MemoryPool pool;
    BlockBuffer buf(pool);

    EXPECT_TRUE(buf.resize(100));
    EXPECT_EQ(buf.size(), 100u);

    std::vector<std::uint8_t> src(100);
    for (int i = 0; i < 100; ++i) src[i] = static_cast<std::uint8_t>(i);
    EXPECT_EQ(buf.write(0, src.data(), 100), 100u);

    std::vector<std::uint8_t> dst(100, 0);
    EXPECT_EQ(buf.read(0, dst.data(), 100), 100u);
    EXPECT_EQ(src, dst);
}

TEST(BlockBuffer, MultiBlockReadWrite) {
    MemoryPool pool;
    BlockBuffer buf(pool);

    // Write more than one 4KB block
    const std::size_t sz = MemoryPool::kBlockSize * 3 + 100;
    ASSERT_TRUE(buf.resize(sz));

    std::vector<std::uint8_t> src(sz);
    for (std::size_t i = 0; i < sz; ++i) src[i] = static_cast<std::uint8_t>(i & 0xFF);
    buf.write(0, src.data(), sz);

    std::vector<std::uint8_t> dst(sz, 0);
    buf.read(0, dst.data(), sz);
    EXPECT_EQ(src, dst);
}

TEST(BlockBuffer, PartialRead) {
    MemoryPool pool;
    BlockBuffer buf(pool);
    ASSERT_TRUE(buf.resize(10));

    std::uint8_t in[10] = {0,1,2,3,4,5,6,7,8,9};
    buf.write(0, in, 10);

    std::uint8_t out[4] = {};
    EXPECT_EQ(buf.read(3, out, 4), 4u);
    EXPECT_EQ(out[0], 3); EXPECT_EQ(out[3], 6);
}

TEST(BlockBuffer, ReadBeyondEnd) {
    MemoryPool pool;
    BlockBuffer buf(pool);
    ASSERT_TRUE(buf.resize(5));

    std::uint8_t out[10] = {};
    std::size_t n = buf.read(3, out, 10);
    EXPECT_EQ(n, 2u);  // only 2 bytes remain from offset 3
}

TEST(BlockBuffer, ShrinkReleasesBlocks) {
    MemoryPool pool(16);
    BlockBuffer buf(pool);
    ASSERT_TRUE(buf.resize(MemoryPool::kBlockSize * 4));
    EXPECT_EQ(pool.allocated(), 4u);
    ASSERT_TRUE(buf.resize(MemoryPool::kBlockSize));
    EXPECT_EQ(pool.allocated(), 1u);
}

TEST(BlockBuffer, ClearReleasesAll) {
    MemoryPool pool;
    BlockBuffer buf(pool);
    ASSERT_TRUE(buf.resize(MemoryPool::kBlockSize * 3));
    buf.clear();
    EXPECT_EQ(buf.size(), 0u);
    EXPECT_EQ(pool.allocated(), 0u);
}
