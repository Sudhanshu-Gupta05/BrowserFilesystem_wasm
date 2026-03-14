#pragma once

#include "MemoryPool.hpp"
#include "ErrorCode.hpp"

#include <cstdint>
#include <ctime>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace wfs {

enum class EntryType : std::uint8_t {
    file      = 0,
    directory = 1,
};

// Forward declarations
struct FileEntry;
using EntryPtr = std::shared_ptr<FileEntry>;

// ------------------------------------------------------------------
// Directory content: maps child names → entries
// ------------------------------------------------------------------
struct DirContent {
    std::unordered_map<std::string, EntryPtr> children;
};

// ------------------------------------------------------------------
// A node in the virtual filesystem tree.
// Files hold a BlockBuffer; directories hold a DirContent.
// ------------------------------------------------------------------
struct FileEntry {
    std::string   name;
    EntryType     type;
    std::timespec ctime{};
    std::timespec mtime{};
    std::uint32_t mode  = 0644; // Unix-style permissions (informational only)
    bool          read_only = false;

    // File-only content
    std::unique_ptr<BlockBuffer> content;   // nullptr for directories

    // Dir-only content
    std::unique_ptr<DirContent>  dir;       // nullptr for files

    // Weak back-reference to parent (so we can walk "..")
    std::weak_ptr<FileEntry> parent;

    static EntryPtr make_file(std::string n, MemoryPool& pool,
                              const std::weak_ptr<FileEntry>& par = {}) {
        auto e = std::make_shared<FileEntry>();
        e->name    = std::move(n);
        e->type    = EntryType::file;
        e->content = std::make_unique<BlockBuffer>(pool);
        e->parent  = par;
        std::timespec_get(&e->ctime, TIME_UTC);
        e->mtime = e->ctime;
        return e;
    }

    static EntryPtr make_dir(std::string n,
                             const std::weak_ptr<FileEntry>& par = {}) {
        auto e = std::make_shared<FileEntry>();
        e->name  = std::move(n);
        e->type  = EntryType::directory;
        e->dir   = std::make_unique<DirContent>();
        e->mode  = 0755;
        e->parent = par;
        std::timespec_get(&e->ctime, TIME_UTC);
        e->mtime = e->ctime;
        return e;
    }

    bool is_file() const noexcept { return type == EntryType::file; }
    bool is_dir()  const noexcept { return type == EntryType::directory; }

    // Update mtime to now
    void touch() noexcept {
        std::timespec_get(&mtime, TIME_UTC);
    }
};

// ------------------------------------------------------------------
// Stat information returned to JS
// ------------------------------------------------------------------
struct StatInfo {
    std::string name;
    bool        is_directory = false;
    std::size_t size         = 0;    // bytes (0 for directories)
    std::int64_t ctime_sec   = 0;
    std::int64_t mtime_sec   = 0;
    std::uint32_t mode       = 0;
};

// ------------------------------------------------------------------
// Directory listing entry
// ------------------------------------------------------------------
struct DirEntry {
    std::string name;
    bool        is_directory = false;
    std::size_t size         = 0;
};

} // namespace wfs
