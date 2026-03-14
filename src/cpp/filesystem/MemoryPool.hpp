#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>
#include <cassert>

namespace wfs {

// Fixed-block slab allocator.
// All file content is stored in kBlockSize chunks; large files chain multiple blocks.
// This avoids heap fragmentation from many small malloc/free calls and keeps
// buffer allocation O(1).
class MemoryPool {
public:
    static constexpr std::size_t kBlockSize = 4096; // 4 KB — matches typical OS page size

    explicit MemoryPool(std::size_t initial_blocks = 256)
        : _block_size(kBlockSize)
    {
        _expand(initial_blocks);
    }

    ~MemoryPool() = default;

    // Non-copyable, movable
    MemoryPool(const MemoryPool&) = delete;
    MemoryPool& operator=(const MemoryPool&) = delete;
    MemoryPool(MemoryPool&&) = default;
    MemoryPool& operator=(MemoryPool&&) = default;

    // Allocate one block. Returns nullptr if out of memory.
    std::uint8_t* alloc() noexcept {
        if (_free_list.empty()) {
            if (!_expand(128)) return nullptr;
        }
        auto* ptr = _free_list.back();
        _free_list.pop_back();
        ++_allocated;
        return ptr;
    }

    // Return a block to the pool.
    void free(std::uint8_t* ptr) noexcept {
        assert(ptr != nullptr);
        _free_list.push_back(ptr);
        --_allocated;
    }

    std::size_t block_size()  const noexcept { return _block_size; }
    std::size_t allocated()   const noexcept { return _allocated; }
    std::size_t pool_blocks() const noexcept {
        std::size_t total = 0;
        for (auto& slab : _slabs) total += slab.count;
        return total;
    }

private:
    struct Slab {
        std::unique_ptr<std::uint8_t[]> data;
        std::size_t count = 0;
    };

    bool _expand(std::size_t extra_blocks) noexcept {
        try {
            Slab slab;
            slab.data  = std::make_unique<std::uint8_t[]>(extra_blocks * _block_size);
            slab.count = extra_blocks;
            auto* base = slab.data.get();
            _free_list.reserve(_free_list.size() + extra_blocks);
            for (std::size_t i = 0; i < extra_blocks; ++i) {
                _free_list.push_back(base + i * _block_size);
            }
            _slabs.push_back(std::move(slab));
            return true;
        } catch (...) {
            return false;
        }
    }

    std::size_t              _block_size;
    std::size_t              _allocated = 0;
    std::vector<Slab>        _slabs;
    std::vector<std::uint8_t*> _free_list;
};

// RAII wrapper: owns a chain of pool blocks that together store file content.
// Automatically returns blocks to the pool on destruction.
class BlockBuffer {
public:
    explicit BlockBuffer(MemoryPool& pool) : _pool(pool) {}

    ~BlockBuffer() { clear(); }

    BlockBuffer(const BlockBuffer&) = delete;
    BlockBuffer& operator=(const BlockBuffer&) = delete;
    BlockBuffer(BlockBuffer&&) = default;

    // Resize content to exactly `new_size` bytes.
    // Returns false if allocation fails.
    bool resize(std::size_t new_size) noexcept {
        const std::size_t bs = _pool.block_size();
        const std::size_t needed_blocks = (new_size + bs - 1) / bs;

        // Shrink: return excess blocks
        while (_blocks.size() > needed_blocks) {
            _pool.free(_blocks.back());
            _blocks.pop_back();
        }
        // Grow: alloc more blocks
        while (_blocks.size() < needed_blocks) {
            auto* b = _pool.alloc();
            if (!b) return false;
            _blocks.push_back(b);
        }
        _size = new_size;
        return true;
    }

    // Read `length` bytes from `offset` into `dest`.
    std::size_t read(std::size_t offset, std::uint8_t* dest, std::size_t length) const noexcept {
        if (offset >= _size) return 0;
        length = std::min(length, _size - offset);
        _copy_out(offset, dest, length);
        return length;
    }

    // Write `length` bytes from `src` at `offset` (file must already be sized).
    std::size_t write(std::size_t offset, const std::uint8_t* src, std::size_t length) noexcept {
        if (offset >= _size) return 0;
        length = std::min(length, _size - offset);
        _copy_in(offset, src, length);
        return length;
    }

    void clear() noexcept {
        for (auto* b : _blocks) _pool.free(b);
        _blocks.clear();
        _size = 0;
    }

    std::size_t size() const noexcept { return _size; }

private:
    void _copy_out(std::size_t offset, std::uint8_t* dest, std::size_t len) const noexcept {
        const std::size_t bs = _pool.block_size();
        std::size_t done = 0;
        while (done < len) {
            std::size_t blk = (offset + done) / bs;
            std::size_t off = (offset + done) % bs;
            std::size_t chunk = std::min(bs - off, len - done);
            std::memcpy(dest + done, _blocks[blk] + off, chunk);
            done += chunk;
        }
    }

    void _copy_in(std::size_t offset, const std::uint8_t* src, std::size_t len) noexcept {
        const std::size_t bs = _pool.block_size();
        std::size_t done = 0;
        while (done < len) {
            std::size_t blk = (offset + done) / bs;
            std::size_t off = (offset + done) % bs;
            std::size_t chunk = std::min(bs - off, len - done);
            std::memcpy(_blocks[blk] + off, src + done, chunk);
            done += chunk;
        }
    }

    MemoryPool&              _pool;
    std::vector<std::uint8_t*> _blocks;
    std::size_t              _size = 0;
};

} // namespace wfs
