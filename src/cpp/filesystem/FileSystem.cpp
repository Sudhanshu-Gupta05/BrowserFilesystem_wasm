#include "FileSystem.hpp"

#include <algorithm>
#include <cassert>
#include <sstream>
#include <stdexcept>

#include <memguard/MemGuard.hpp>

namespace wfs {

// ============================================================
// Constructor / Destructor
// ============================================================

FileSystem::FileSystem(std::size_t max_open_files, uint64_t pool_max_mb)
    : _max_open_files(max_open_files)
{
    auto& mg = memguard::MemGuard::instance();
    if (!mg.isInitialized()) {
        memguard::MemGuardConfig cfg;
        cfg.poolMaxBytes  = pool_max_mb * 1024ULL * 1024ULL;
        cfg.poolMinBytes  = cfg.poolMaxBytes / 8;
        cfg.pageSize      = 4096;
        mg.init(cfg);
    }
    _root = FileEntry::make_dir("/");
}

FileSystem::~FileSystem() {
    // All open handles become invalid — JS should close them first.
    std::lock_guard<std::mutex> lk(_mutex);
    _open_files.clear();
    _watchers.clear();
}

// ============================================================
// Path utilities
// ============================================================

std::vector<std::string> FileSystem::_split_path(std::string_view path) {
    std::vector<std::string> parts;
    std::string seg;
    for (char c : path) {
        if (c == '/') {
            if (!seg.empty()) { parts.push_back(std::move(seg)); seg.clear(); }
        } else {
            seg += c;
        }
    }
    if (!seg.empty()) parts.push_back(std::move(seg));
    return parts;
}

std::string FileSystem::_normalize(std::string_view raw) {
    std::vector<std::string> parts = _split_path(raw);
    std::vector<std::string> out;
    for (auto& p : parts) {
        if (p == ".")       continue;
        if (p == "..") {
            if (!out.empty()) out.pop_back();
        } else {
            out.push_back(p);
        }
    }
    std::string result = "/";
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (i > 0) result += '/';
        result += out[i];
    }
    return result;
}

bool FileSystem::_is_valid_name(std::string_view name) {
    if (name.empty() || name.size() > 255) return false;
    if (name == "." || name == "..") return false;
    for (char c : name) if (c == '/' || c == '\0') return false;
    return true;
}

// ============================================================
// Entry resolution
// ============================================================

EntryPtr FileSystem::_resolve(const std::vector<std::string>& parts,
                               bool throw_if_missing) const {
    EntryPtr cur = _root;
    for (auto& part : parts) {
        if (!cur->is_dir()) throw FileSystemError(ErrorCode::not_a_directory, part);
        auto it = cur->dir->children.find(part);
        if (it == cur->dir->children.end()) {
            if (throw_if_missing)
                throw FileSystemError(ErrorCode::not_found, part);
            return nullptr;
        }
        cur = it->second;
    }
    return cur;
}

EntryPtr FileSystem::_resolve_path(std::string_view path, bool throw_if_missing) const {
    return _resolve(_split_path(_normalize(path)), throw_if_missing);
}

EntryPtr FileSystem::_resolve_parent(const std::vector<std::string>& parts,
                                      std::string& out_name) const {
    if (parts.empty()) throw FileSystemError(ErrorCode::invalid_path);
    out_name = parts.back();
    auto parent_parts = std::vector<std::string>(parts.begin(), parts.end() - 1);
    auto parent = _resolve(parent_parts, true);
    if (!parent->is_dir()) throw FileSystemError(ErrorCode::not_a_directory, out_name);
    return parent;
}

// ============================================================
// Handle management
// ============================================================

HandleId FileSystem::_next_handle() noexcept {
    // Wrap around but skip kInvalidHandle (0)
    HandleId h = _next_handle_id++;
    if (_next_handle_id == kInvalidHandle) _next_handle_id = 1;
    return h;
}

OpenFile& FileSystem::_get_open_file(HandleId h) {
    auto it = _open_files.find(h);
    if (it == _open_files.end() || !it->second.valid)
        throw FileSystemError(ErrorCode::invalid_handle);
    return it->second;
}

const OpenFile& FileSystem::_get_open_file(HandleId h) const {
    auto it = _open_files.find(h);
    if (it == _open_files.end() || !it->second.valid)
        throw FileSystemError(ErrorCode::invalid_handle);
    return it->second;
}

// ============================================================
// Watch notification
// ============================================================

void FileSystem::_notify(WatchEvent event, const std::string& path) {
    // Called with _mutex held.
    // Callbacks are invoked while the lock is held; they MUST NOT call back
    // into this FileSystem instance (would deadlock).
    for (auto& [id, rec] : _watchers) {
        bool match = false;
        if (rec.recursive) {
            match = path.size() >= rec.path.size() &&
                    path.substr(0, rec.path.size()) == rec.path;
        } else {
            match = (path == rec.path);
        }
        if (match) {
            try { rec.cb(event, path); } catch (...) {}
        }
    }
}

// ============================================================
// mkdir / rmdir / unlink / rename
// ============================================================

void FileSystem::mkdir(const std::string& path) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto parts = _split_path(_normalize(path));
    if (parts.empty()) throw FileSystemError(ErrorCode::invalid_path, path);
    std::string name;
    auto parent = _resolve_parent(parts, name);
    if (!_is_valid_name(name)) throw FileSystemError(ErrorCode::invalid_path, name);
    if (parent->dir->children.count(name))
        throw FileSystemError(ErrorCode::already_exists, path);
    auto entry = FileEntry::make_dir(name, parent);
    parent->dir->children[name] = entry;
    parent->touch();
    _notify(WatchEvent::created, _normalize(path));
}

void FileSystem::mkdir_p(const std::string& path) {
    auto parts = _split_path(_normalize(path));
    std::lock_guard<std::mutex> lk(_mutex);
    EntryPtr cur = _root;
    std::string built = "";
    for (auto& part : parts) {
        built += "/" + part;
        if (!_is_valid_name(part)) throw FileSystemError(ErrorCode::invalid_path, part);
        auto& children = cur->dir->children;
        auto it = children.find(part);
        if (it == children.end()) {
            auto entry = FileEntry::make_dir(part, cur);
            children[part] = entry;
            cur->touch();
            _notify(WatchEvent::created, built);
            cur = entry;
        } else {
            if (!it->second->is_dir())
                throw FileSystemError(ErrorCode::not_a_directory, part);
            cur = it->second;
        }
    }
}

void FileSystem::rmdir(const std::string& path) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto parts = _split_path(_normalize(path));
    if (parts.empty()) throw FileSystemError(ErrorCode::invalid_path, "cannot remove root");
    std::string name;
    auto parent = _resolve_parent(parts, name);
    auto it = parent->dir->children.find(name);
    if (it == parent->dir->children.end())
        throw FileSystemError(ErrorCode::not_found, path);
    auto& entry = it->second;
    if (!entry->is_dir()) throw FileSystemError(ErrorCode::not_a_directory, path);
    if (!entry->dir->children.empty()) throw FileSystemError(ErrorCode::not_empty, path);
    parent->dir->children.erase(it);
    parent->touch();
    _notify(WatchEvent::deleted, _normalize(path));
}

void FileSystem::unlink(const std::string& path) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto parts = _split_path(_normalize(path));
    if (parts.empty()) throw FileSystemError(ErrorCode::invalid_path, path);
    std::string name;
    auto parent = _resolve_parent(parts, name);
    auto it = parent->dir->children.find(name);
    if (it == parent->dir->children.end())
        throw FileSystemError(ErrorCode::not_found, path);
    if (it->second->is_dir()) throw FileSystemError(ErrorCode::is_a_directory, path);
    parent->dir->children.erase(it);
    parent->touch();
    _notify(WatchEvent::deleted, _normalize(path));
}

void FileSystem::rename(const std::string& from, const std::string& to) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto from_parts = _split_path(_normalize(from));
    auto to_parts   = _split_path(_normalize(to));
    if (from_parts.empty() || to_parts.empty())
        throw FileSystemError(ErrorCode::invalid_path);

    std::string from_name, to_name;
    auto from_parent = _resolve_parent(from_parts, from_name);
    auto to_parent   = _resolve_parent(to_parts,   to_name);
    if (!_is_valid_name(to_name)) throw FileSystemError(ErrorCode::invalid_path, to_name);

    auto it = from_parent->dir->children.find(from_name);
    if (it == from_parent->dir->children.end())
        throw FileSystemError(ErrorCode::not_found, from);

    EntryPtr entry = it->second;
    entry->name = to_name;
    to_parent->dir->children[to_name] = entry;
    from_parent->dir->children.erase(it);
    from_parent->touch();
    to_parent->touch();
    _notify(WatchEvent::deleted, _normalize(from));
    _notify(WatchEvent::created, _normalize(to));
}

// ============================================================
// exists / stat / readdir
// ============================================================

bool FileSystem::exists(const std::string& path) const {
    std::lock_guard<std::mutex> lk(_mutex);
    return _resolve_path(path, false) != nullptr;
}

StatInfo FileSystem::stat(const std::string& path) const {
    std::lock_guard<std::mutex> lk(_mutex);
    auto entry = _resolve_path(path, true);
    StatInfo si;
    si.name         = entry->name;
    si.is_directory = entry->is_dir();
    si.size         = entry->is_file() ? entry->content->size() : 0;
    si.ctime_sec    = static_cast<std::int64_t>(entry->ctime.tv_sec);
    si.mtime_sec    = static_cast<std::int64_t>(entry->mtime.tv_sec);
    si.mode         = entry->mode;
    return si;
}

std::vector<DirEntry> FileSystem::readdir(const std::string& path) const {
    std::lock_guard<std::mutex> lk(_mutex);
    auto entry = _resolve_path(path, true);
    if (!entry->is_dir()) throw FileSystemError(ErrorCode::not_a_directory, path);
    std::vector<DirEntry> result;
    result.reserve(entry->dir->children.size());
    for (auto& [name, child] : entry->dir->children) {
        DirEntry de;
        de.name         = name;
        de.is_directory = child->is_dir();
        de.size         = child->is_file() ? child->content->size() : 0;
        result.push_back(std::move(de));
    }
    return result;
}

// ============================================================
// open / close
// ============================================================

HandleId FileSystem::open(const std::string& path, OpenFlags flags) {
    std::lock_guard<std::mutex> lk(_mutex);

    if (_open_files.size() >= _max_open_files)
        throw FileSystemError(ErrorCode::too_many_open_files);

    auto parts = _split_path(_normalize(path));
    if (parts.empty()) throw FileSystemError(ErrorCode::invalid_path, path);

    EntryPtr entry = _resolve(parts, false);

    if (!entry) {
        if (!has_flag(flags, OpenFlags::create))
            throw FileSystemError(ErrorCode::not_found, path);
        // Create the file
        std::string name;
        auto parent = _resolve_parent(parts, name);
        if (!_is_valid_name(name)) throw FileSystemError(ErrorCode::invalid_path, name);
        entry = FileEntry::make_file(name, parent);
        parent->dir->children[name] = entry;
        parent->touch();
        _notify(WatchEvent::created, _normalize(path));
    } else {
        if (entry->is_dir()) throw FileSystemError(ErrorCode::is_a_directory, path);
        if (entry->read_only && has_flag(flags, OpenFlags::write_only))
            throw FileSystemError(ErrorCode::permission_denied, path);
    }

    if (has_flag(flags, OpenFlags::truncate)) {
        entry->content->resize(0);
        entry->touch();
    }

    HandleId h = _next_handle();
    OpenFile of;
    of.entry  = entry;
    of.flags  = flags;
    of.cursor = has_flag(flags, OpenFlags::append) ? entry->content->size() : 0;
    of.valid  = true;
    _open_files.emplace(h, std::move(of));
    return h;
}

void FileSystem::close(HandleId handle) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto it = _open_files.find(handle);
    if (it == _open_files.end())
        throw FileSystemError(ErrorCode::invalid_handle);
    _open_files.erase(it);
}

// ============================================================
// read / write / seek / tell / truncate / flush
// ============================================================

std::size_t FileSystem::read(HandleId handle, std::uint8_t* dest, std::size_t length) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto& of = _get_open_file(handle);
    if (static_cast<std::uint32_t>(of.flags) &
        static_cast<std::uint32_t>(OpenFlags::write_only) &&
        !has_flag(of.flags, OpenFlags::read_write))
        throw FileSystemError(ErrorCode::permission_denied);
    std::size_t n = of.entry->content->read(of.cursor, dest, length);
    of.cursor += n;
    return n;
}

std::size_t FileSystem::write(HandleId handle, const std::uint8_t* src, std::size_t length) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto& of = _get_open_file(handle);
    if (of.entry->read_only) throw FileSystemError(ErrorCode::read_only);
    if (has_flag(of.flags, OpenFlags::append))
        of.cursor = of.entry->content->size();

    // Extend file if writing past end
    if (of.cursor + length > of.entry->content->size()) {
        if (!of.entry->content->resize(of.cursor + length))
            throw FileSystemError(ErrorCode::out_of_memory);
    }
    std::size_t n = of.entry->content->write(of.cursor, src, length);
    of.cursor += n;
    of.entry->touch();
    _notify(WatchEvent::modified, "/" + of.entry->name);
    return n;
}

std::size_t FileSystem::seek(HandleId handle, std::int64_t offset, int whence) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto& of = _get_open_file(handle);
    std::int64_t new_pos = 0;
    const std::int64_t file_size = static_cast<std::int64_t>(of.entry->content->size());
    switch (whence) {
        case 0: new_pos = offset; break;               // SEEK_SET
        case 1: new_pos = static_cast<std::int64_t>(of.cursor) + offset; break; // SEEK_CUR
        case 2: new_pos = file_size + offset; break;   // SEEK_END
        default: throw FileSystemError(ErrorCode::invalid_path, "bad whence");
    }
    if (new_pos < 0) throw FileSystemError(ErrorCode::offset_out_of_range);
    of.cursor = static_cast<std::size_t>(new_pos);
    return of.cursor;
}

std::size_t FileSystem::tell(HandleId handle) const {
    std::lock_guard<std::mutex> lk(_mutex);
    return _get_open_file(handle).cursor;
}

void FileSystem::truncate(HandleId handle, std::size_t new_size) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto& of = _get_open_file(handle);
    if (of.entry->read_only) throw FileSystemError(ErrorCode::read_only);
    if (!of.entry->content->resize(new_size))
        throw FileSystemError(ErrorCode::out_of_memory);
    if (of.cursor > new_size) of.cursor = new_size;
    of.entry->touch();
}

void FileSystem::flush(HandleId /*handle*/) {
    // In-memory filesystem — no dirty buffers to flush.
    // Hook point for future persistent backends.
}

// ============================================================
// Convenience helpers
// ============================================================

std::vector<std::uint8_t> FileSystem::read_all(const std::string& path) const {
    std::lock_guard<std::mutex> lk(_mutex);
    auto entry = _resolve_path(path, true);
    if (!entry->is_file()) throw FileSystemError(ErrorCode::is_a_directory, path);
    std::size_t sz = entry->content->size();
    std::vector<std::uint8_t> buf(sz);
    entry->content->read(0, buf.data(), sz);
    return buf;
}

void FileSystem::write_all(const std::string& path,
                            const std::vector<std::uint8_t>& data) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto parts  = _split_path(_normalize(path));
    EntryPtr entry = _resolve(parts, false);
    bool created = false;
    if (!entry) {
        std::string name;
        auto parent = _resolve_parent(parts, name);
        if (!_is_valid_name(name)) throw FileSystemError(ErrorCode::invalid_path, name);
        entry = FileEntry::make_file(name, parent);
        parent->dir->children[name] = entry;
        parent->touch();
        created = true;
    } else {
        if (entry->is_dir()) throw FileSystemError(ErrorCode::is_a_directory, path);
        if (entry->read_only) throw FileSystemError(ErrorCode::read_only, path);
    }
    if (!entry->content->resize(data.size()))
        throw FileSystemError(ErrorCode::out_of_memory);
    entry->content->write(0, data.data(), data.size());
    entry->touch();
    _notify(created ? WatchEvent::created : WatchEvent::modified, _normalize(path));
}

// ============================================================
// Watch API
// ============================================================

WatchId FileSystem::watch(const std::string& path, WatchCallback cb, bool recursive) {
    std::lock_guard<std::mutex> lk(_mutex);
    WatchId id = _next_watch_id++;
    _watchers[id] = {_normalize(path), std::move(cb), recursive};
    return id;
}

void FileSystem::unwatch(WatchId id) {
    std::lock_guard<std::mutex> lk(_mutex);
    _watchers.erase(id);
}

// ============================================================
// Diagnostics
// ============================================================

FileSystem::Stats FileSystem::diagnostics() const noexcept {
    std::lock_guard<std::mutex> lk(_mutex);
    auto& mg = memguard::MemGuard::instance();
    return {
        static_cast<std::size_t>(mg.totalPages()),
        static_cast<std::size_t>(mg.poolAllocatedBytes() / BlockBuffer::kBlockSize),
        _open_files.size(),
        _watchers.size(),
    };
}

} // namespace wfs
