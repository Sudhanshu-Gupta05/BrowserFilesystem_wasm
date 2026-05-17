#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>
#include <cassert>

#include <memguard/MemGuard.hpp>

namespace wfs {

// Fixed-block slab allocator — kept for standalone unit tests.
// Production file content is now managed by MemGuard (see BlockBuffer below).
class MemoryPool {
public:
    static constexpr std::size_t kBlockSize = 4096;

    explicit MemoryPool(std::size_t initial_blocks = 256)
        : _block_size(kBlockSize)
    {
        _expand(initial_blocks);
    }

    ~MemoryPool() = default;

    MemoryPool(const MemoryPool&) = delete;
    MemoryPool& operator=(const MemoryPool&) = delete;
    MemoryPool(MemoryPool&&) = default;
    MemoryPool& operator=(MemoryPool&&) = default;

    std::uint8_t* alloc() noexcept {
        if (_free_list.empty()) {
            if (!_expand(128)) return nullptr;
        }
        auto* ptr = _free_list.back();
        _free_list.pop_back();
        ++_allocated;
        return ptr;
    }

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

    std::size_t                _block_size;
    std::size_t                _allocated = 0;
    std::vector<Slab>          _slabs;
    std::vector<std::uint8_t*> _free_list;
};

// ─── BlockBuffer — MemGuard-backed file content store ─────────────────────────
// Each logical 4 KB chunk is a managed page in the MemGuard pool. Pages can be
// evicted under memory pressure and transparently reloaded via the evict/reload
// callbacks configured on MemGuard at startup.
// Requires memguard::MemGuard::instance().init() before first use.
class BlockBuffer {
public:
    static constexpr std::size_t kBlockSize = 4096;

    BlockBuffer() = default;
    ~BlockBuffer() { clear(); }

    BlockBuffer(const BlockBuffer&) = delete;
    BlockBuffer& operator=(const BlockBuffer&) = delete;
    BlockBuffer(BlockBuffer&&) = default;

    bool resize(std::size_t new_size) noexcept {
        const std::size_t needed = (new_size + kBlockSize - 1) / kBlockSize;
        auto& mg = memguard::MemGuard::instance();

        while (_blocks.size() > needed) {
            mg.free(_blocks.back());
            _blocks.pop_back();
        }
        while (_blocks.size() < needed) {
            auto id = mg.allocate(kBlockSize);
            if (id == memguard::kInvalidBlockID) return false;
            _blocks.push_back(id);
        }
        _size = new_size;
        return true;
    }

    std::size_t read(std::size_t offset, std::uint8_t* dest, std::size_t length) const noexcept {
        if (offset >= _size) return 0;
        length = std::min(length, _size - offset);
        _copy_out(offset, dest, length);
        return length;
    }

    std::size_t write(std::size_t offset, const std::uint8_t* src, std::size_t length) noexcept {
        if (offset >= _size) return 0;
        length = std::min(length, _size - offset);
        _copy_in(offset, src, length);
        return length;
    }

    void clear() noexcept {
        auto& mg = memguard::MemGuard::instance();
        for (auto id : _blocks) mg.free(id);
        _blocks.clear();
        _size = 0;
    }

    std::size_t size() const noexcept { return _size; }

private:
    void _copy_out(std::size_t offset, std::uint8_t* dest, std::size_t len) const noexcept {
        auto& mg = memguard::MemGuard::instance();
        std::size_t done = 0;
        while (done < len) {
            std::size_t blk_idx = (offset + done) / kBlockSize;
            std::size_t off     = (offset + done) % kBlockSize;
            std::size_t chunk   = std::min(kBlockSize - off, len - done);
            const auto* ptr = static_cast<const std::uint8_t*>(mg.acquireRead(_blocks[blk_idx]));
            std::memcpy(dest + done, ptr + off, chunk);
            mg.releaseRead(_blocks[blk_idx]);
            done += chunk;
        }
    }

    void _copy_in(std::size_t offset, const std::uint8_t* src, std::size_t len) noexcept {
        auto& mg = memguard::MemGuard::instance();
        std::size_t done = 0;
        while (done < len) {
            std::size_t blk_idx = (offset + done) / kBlockSize;
            std::size_t off     = (offset + done) % kBlockSize;
            std::size_t chunk   = std::min(kBlockSize - off, len - done);
            auto* ptr = static_cast<std::uint8_t*>(mg.acquireWrite(_blocks[blk_idx]));
            std::memcpy(ptr + off, src + done, chunk);
            mg.releaseWrite(_blocks[blk_idx]);
            done += chunk;
        }
    }

    std::vector<memguard::BlockID> _blocks;
    std::size_t                    _size = 0;
};

} // namespace wfs
