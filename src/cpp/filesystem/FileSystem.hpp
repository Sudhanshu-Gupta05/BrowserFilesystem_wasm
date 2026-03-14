#pragma once

#include "ErrorCode.hpp"
#include "FileEntry.hpp"
#include "MemoryPool.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace wfs {

// ------------------------------------------------------------------
// Open-file flags (matches POSIX O_* semantics, simplified)
// ------------------------------------------------------------------
enum class OpenFlags : std::uint32_t {
    read_only  = 0,      // O_RDONLY
    write_only = 1,      // O_WRONLY
    read_write = 2,      // O_RDWR
    create     = 4,      // O_CREAT — create if not exists
    truncate   = 8,      // O_TRUNC — truncate to zero on open
    append     = 16,     // O_APPEND — writes always go to end
};

inline OpenFlags operator|(OpenFlags a, OpenFlags b) {
    return static_cast<OpenFlags>(
        static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}
inline bool has_flag(OpenFlags flags, OpenFlags f) {
    return (static_cast<std::uint32_t>(flags) & static_cast<std::uint32_t>(f)) != 0;
}

// ------------------------------------------------------------------
// An open file descriptor. Returned to JS as an integer handle id.
// Internal struct; not directly exposed.
// ------------------------------------------------------------------
struct OpenFile {
    EntryPtr            entry;
    OpenFlags           flags;
    std::size_t         cursor = 0;   // current read/write position
    bool                valid  = true;
};

using HandleId = std::uint32_t;
static constexpr HandleId kInvalidHandle = 0;

// ------------------------------------------------------------------
// Watch callback types — like psweb's property signals
// ------------------------------------------------------------------
enum class WatchEvent : std::uint8_t {
    created  = 0,
    modified = 1,
    deleted  = 2,
};

using WatchCallback = std::function<void(WatchEvent, const std::string& path)>;
using WatchId       = std::uint32_t;

// ------------------------------------------------------------------
// FileSystem — main façade exposed to JavaScript
// ------------------------------------------------------------------
class FileSystem {
public:
    // max_open_files: upper bound on simultaneously open handles
    explicit FileSystem(std::size_t max_open_files = 256,
                        std::size_t pool_initial_blocks = 512);

    ~FileSystem();

    // Non-copyable
    FileSystem(const FileSystem&) = delete;
    FileSystem& operator=(const FileSystem&) = delete;

    // ---- Path operations ----

    // Create directory (all components must exist except the last).
    // Throws FileSystemError on failure.
    void mkdir(const std::string& path);

    // Create directory and all missing parent components.
    void mkdir_p(const std::string& path);

    // Remove empty directory.
    void rmdir(const std::string& path);

    // Delete a file.
    void unlink(const std::string& path);

    // Rename / move an entry.
    void rename(const std::string& from, const std::string& to);

    // Check existence.
    bool exists(const std::string& path) const;

    // Return stat information.
    StatInfo stat(const std::string& path) const;

    // List directory contents.
    std::vector<DirEntry> readdir(const std::string& path) const;

    // ---- File I/O ----

    // Open a file; returns a handle id.
    HandleId open(const std::string& path, OpenFlags flags);

    // Close a handle. Throws FileSystemError(invalid_handle) if unknown.
    void close(HandleId handle);

    // Read up to `length` bytes into `dest` from handle's current position.
    // Returns bytes actually read (0 = EOF).
    std::size_t read(HandleId handle, std::uint8_t* dest, std::size_t length);

    // Write `length` bytes from `src` at handle's current position.
    // Returns bytes actually written.
    std::size_t write(HandleId handle, const std::uint8_t* src, std::size_t length);

    // Seek. `whence`: 0=SET, 1=CUR, 2=END.
    std::size_t seek(HandleId handle, std::int64_t offset, int whence);

    // Return current cursor position.
    std::size_t tell(HandleId handle) const;

    // Truncate open file to `new_size`.
    void truncate(HandleId handle, std::size_t new_size);

    // Flush (no-op for in-memory, but available for override hooks).
    void flush(HandleId handle);

    // ---- Convenience helpers ----

    // Read entire file into a byte vector.
    std::vector<std::uint8_t> read_all(const std::string& path) const;

    // Write entire byte vector as file content (creates or truncates).
    void write_all(const std::string& path, const std::vector<std::uint8_t>& data);

    // ---- Watch API — like psweb's property connections ----

    // Register a callback for events under `path` (recursive if `recursive`).
    // Returns a WatchId; call unwatch() to cancel.
    WatchId watch(const std::string& path, WatchCallback cb, bool recursive = false);

    // Cancel a watch registration.
    void unwatch(WatchId id);

    // ---- Diagnostics ----

    struct Stats {
        std::size_t total_pool_blocks  = 0;
        std::size_t allocated_blocks   = 0;
        std::size_t open_handles       = 0;
        std::size_t watch_count        = 0;
    };
    Stats diagnostics() const noexcept;

private:
    // Path utilities
    static std::vector<std::string> _split_path(std::string_view path);
    static std::string _normalize(std::string_view path);
    static bool        _is_valid_name(std::string_view name);

    // Entry resolution
    EntryPtr _resolve(const std::vector<std::string>& parts, bool throw_if_missing = true) const;
    EntryPtr _resolve_path(std::string_view path, bool throw_if_missing = true) const;
    EntryPtr _resolve_parent(const std::vector<std::string>& parts,
                              std::string& out_name) const;

    // Handle management
    HandleId   _next_handle() noexcept;
    OpenFile&  _get_open_file(HandleId h);
    const OpenFile& _get_open_file(HandleId h) const;

    // Watch notification
    void _notify(WatchEvent event, const std::string& path);

    // ---- State ----
    // IMPORTANT: _pool MUST be declared first so it is constructed first and
    // destroyed LAST.  All FileEntry::BlockBuffer objects hold a reference to
    // _pool and call _pool.free() in their destructors.  If _pool were destroyed
    // before _root (and its tree of FileEntry objects), those free() calls would
    // be use-after-destroy undefined behaviour.
    MemoryPool                                      _pool;

    mutable std::mutex                              _mutex;
    EntryPtr                                        _root;
    std::unordered_map<HandleId, OpenFile>          _open_files;
    HandleId                                        _next_handle_id = 1;
    std::size_t                                     _max_open_files;

    struct WatchRecord {
        std::string    path;
        WatchCallback  cb;
        bool           recursive = false;
    };
    std::unordered_map<WatchId, WatchRecord>        _watchers;
    WatchId                                         _next_watch_id = 1;
};

} // namespace wfs
