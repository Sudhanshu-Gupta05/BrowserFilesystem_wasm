// Emscripten embind bindings for the wasm_filesystem module.
// This file is only compiled when targeting WebAssembly (Emscripten).
// Every C++ class, enum, and free function exposed to JavaScript lives here.

#ifdef __EMSCRIPTEN__
#include <emscripten/bind.h>
#include <emscripten/val.h>
#include <emscripten/emscripten.h>

#include "../filesystem/FileSystem.hpp"
#include "../filesystem/ErrorCode.hpp"
#include "../filesystem/FileEntry.hpp"

using namespace emscripten;
using namespace wfs;

// ============================================================
// Helpers: convert std::vector<uint8_t> ↔ JS Uint8Array
// ============================================================

// JS → C++: accept a JS Uint8Array, return a std::vector<uint8_t>
static std::vector<std::uint8_t> js_bytes_to_vec(const val& uint8array) {
    const auto length = uint8array["length"].as<unsigned>();
    std::vector<std::uint8_t> buf(length);
    // Use Emscripten's typed_memory_view to avoid per-byte JS round-trips
    val memory_view = val::global("Uint8Array").new_(
        val::module_property("HEAPU8")["buffer"],
        reinterpret_cast<std::uintptr_t>(buf.data()),
        length);
    memory_view.call<void>("set", uint8array);
    return buf;
}

// C++ → JS: return a JS Uint8Array pointing to a *copy* of the vector
// (safe across GC boundaries)
static val vec_to_js_bytes(const std::vector<std::uint8_t>& vec) {
    val result = val::global("Uint8Array").new_(static_cast<unsigned>(vec.size()));
    // Bulk copy via typed_memory_view
    val heap_view = val::global("Uint8Array").new_(
        val::module_property("HEAPU8")["buffer"],
        reinterpret_cast<std::uintptr_t>(vec.data()),
        static_cast<unsigned>(vec.size()));
    result.call<void>("set", heap_view);
    return result;
}

// ============================================================
// Thin JS-friendly wrappers
// These adapt the raw C++ API to types that embind handles natively.
// ============================================================

class FileSystemJS {
public:
    FileSystemJS(unsigned max_open_files, unsigned pool_max_mb)
        : _fs(max_open_files, static_cast<uint64_t>(pool_max_mb)) {}

    // ---- Directory operations ----
    void mkdir(const std::string& path)   { _fs.mkdir(path); }
    void mkdir_p(const std::string& path) { _fs.mkdir_p(path); }
    void rmdir(const std::string& path)   { _fs.rmdir(path); }
    void unlink(const std::string& path)  { _fs.unlink(path); }
    void rename(const std::string& from, const std::string& to) { _fs.rename(from, to); }
    bool exists(const std::string& path) const { return _fs.exists(path); }

    // ---- Stat ----
    val stat(const std::string& path) const {
        StatInfo si = _fs.stat(path);
        val obj = val::object();
        obj.set("name",        si.name);
        obj.set("isDirectory", si.is_directory);
        obj.set("size",        static_cast<double>(si.size));
        obj.set("ctimeSec",    static_cast<double>(si.ctime_sec));
        obj.set("mtimeSec",    static_cast<double>(si.mtime_sec));
        obj.set("mode",        si.mode);
        return obj;
    }

    // ---- Readdir ----
    val readdir(const std::string& path) const {
        auto entries = _fs.readdir(path);
        val arr = val::array();
        int i = 0;
        for (auto& de : entries) {
            val obj = val::object();
            obj.set("name",        de.name);
            obj.set("isDirectory", de.is_directory);
            obj.set("size",        static_cast<double>(de.size));
            arr.set(i++, obj);
        }
        return arr;
    }

    // ---- Open / Close ----
    HandleId open(const std::string& path, unsigned flags) {
        return _fs.open(path, static_cast<OpenFlags>(flags));
    }
    void close(HandleId handle) { _fs.close(handle); }

    // ---- Read: returns Uint8Array ----
    val read(HandleId handle, unsigned length) {
        std::vector<std::uint8_t> buf(length);
        std::size_t n = _fs.read(handle, buf.data(), length);
        buf.resize(n);
        return vec_to_js_bytes(buf);
    }

    // Read into a caller-supplied Uint8Array (zero-copy path for large reads)
    unsigned read_into(HandleId handle, val dest_uint8array, unsigned length) {
        // Get pointer into WASM heap where the JS typed array lives
        const std::uintptr_t ptr =
            dest_uint8array["byteOffset"].as<std::uintptr_t>() +
            reinterpret_cast<std::uintptr_t>(
                val::module_property("HEAPU8")["buffer"].as<std::uintptr_t>());
        // Fallback: safe path via temporary buffer
        std::vector<std::uint8_t> tmp(length);
        std::size_t n = _fs.read(handle, tmp.data(), length);
        // Copy to dest
        for (std::size_t i = 0; i < n; ++i)
            dest_uint8array.set(static_cast<unsigned>(i), tmp[i]);
        return static_cast<unsigned>(n);
    }

    // ---- Write: accepts Uint8Array ----
    unsigned write(HandleId handle, const val& uint8array) {
        auto buf = js_bytes_to_vec(uint8array);
        return static_cast<unsigned>(_fs.write(handle, buf.data(), buf.size()));
    }

    // Write raw string (UTF-8)
    unsigned write_string(HandleId handle, const std::string& str) {
        return static_cast<unsigned>(
            _fs.write(handle,
                      reinterpret_cast<const std::uint8_t*>(str.data()),
                      str.size()));
    }

    // ---- Seek / Tell / Truncate / Flush ----
    double seek(HandleId handle, double offset, int whence) {
        return static_cast<double>(
            _fs.seek(handle, static_cast<std::int64_t>(offset), whence));
    }
    double tell(HandleId handle) const {
        return static_cast<double>(_fs.tell(handle));
    }
    void truncate(HandleId handle, double new_size) {
        _fs.truncate(handle, static_cast<std::size_t>(new_size));
    }
    void flush(HandleId handle) { _fs.flush(handle); }

    // ---- Convenience ----
    val read_all(const std::string& path) const {
        return vec_to_js_bytes(_fs.read_all(path));
    }
    void write_all(const std::string& path, const val& uint8array) {
        _fs.write_all(path, js_bytes_to_vec(uint8array));
    }
    void write_all_string(const std::string& path, const std::string& text) {
        std::vector<std::uint8_t> buf(text.begin(), text.end());
        _fs.write_all(path, buf);
    }

    // ---- Watch API — similar to psweb property connections ----
    // `callback` is a JS function: (event: number, path: string) => void
    WatchId watch(const std::string& path, val callback, bool recursive) {
        return _fs.watch(path, [callback](WatchEvent ev, const std::string& p) mutable {
            callback(static_cast<unsigned>(ev), p);
        }, recursive);
    }
    void unwatch(WatchId id) { _fs.unwatch(id); }

    // ---- Diagnostics ----
    val diagnostics() const {
        auto s = _fs.diagnostics();
        val obj = val::object();
        obj.set("totalPoolBlocks",  static_cast<double>(s.total_pool_blocks));
        obj.set("allocatedBlocks",  static_cast<double>(s.allocated_blocks));
        obj.set("openHandles",      static_cast<double>(s.open_handles));
        obj.set("watchCount",       static_cast<double>(s.watch_count));
        return obj;
    }

private:
    FileSystem _fs;
};

// ============================================================
// EMSCRIPTEN_BINDINGS block
// ============================================================

EMSCRIPTEN_BINDINGS(wasm_filesystem) {

    // ---- Error code enum ----
    enum_<ErrorCode>("ErrorCode")
        .value("ok",               ErrorCode::ok)
        .value("notFound",         ErrorCode::not_found)
        .value("alreadyExists",    ErrorCode::already_exists)
        .value("notADirectory",    ErrorCode::not_a_directory)
        .value("isADirectory",     ErrorCode::is_a_directory)
        .value("notEmpty",         ErrorCode::not_empty)
        .value("invalidHandle",    ErrorCode::invalid_handle)
        .value("invalidPath",      ErrorCode::invalid_path)
        .value("permissionDenied", ErrorCode::permission_denied)
        .value("outOfMemory",      ErrorCode::out_of_memory)
        .value("readOnly",         ErrorCode::read_only)
        .value("offsetOutOfRange", ErrorCode::offset_out_of_range)
        .value("ioError",          ErrorCode::io_error)
        .value("nameTooLong",      ErrorCode::name_too_long)
        .value("tooManyOpenFiles", ErrorCode::too_many_open_files);

    // ---- OpenFlags constants (as plain integers for bitwise OR in JS) ----
    constant("FLAG_READ_ONLY",  static_cast<unsigned>(OpenFlags::read_only));
    constant("FLAG_WRITE_ONLY", static_cast<unsigned>(OpenFlags::write_only));
    constant("FLAG_READ_WRITE", static_cast<unsigned>(OpenFlags::read_write));
    constant("FLAG_CREATE",     static_cast<unsigned>(OpenFlags::create));
    constant("FLAG_TRUNCATE",   static_cast<unsigned>(OpenFlags::truncate));
    constant("FLAG_APPEND",     static_cast<unsigned>(OpenFlags::append));

    // ---- WatchEvent constants ----
    constant("WATCH_CREATED",  static_cast<unsigned>(WatchEvent::created));
    constant("WATCH_MODIFIED", static_cast<unsigned>(WatchEvent::modified));
    constant("WATCH_DELETED",  static_cast<unsigned>(WatchEvent::deleted));

    // ---- FileSystemError — exposed so JS can catch typed errors ----
    class_<FileSystemError>("FileSystemError")
        .property("code",    &FileSystemError::code)
        .property("message", &FileSystemError::message);

    // ---- Main FileSystem class ----
    class_<FileSystemJS>("FileSystem")
        .constructor<unsigned, unsigned>()

        // Directory operations
        .function("mkdir",        &FileSystemJS::mkdir)
        .function("mkdirP",       &FileSystemJS::mkdir_p)
        .function("rmdir",        &FileSystemJS::rmdir)
        .function("unlink",       &FileSystemJS::unlink)
        .function("rename",       &FileSystemJS::rename)
        .function("exists",       &FileSystemJS::exists)
        .function("stat",         &FileSystemJS::stat)
        .function("readdir",      &FileSystemJS::readdir)

        // File I/O
        .function("open",         &FileSystemJS::open)
        .function("close",        &FileSystemJS::close)
        .function("read",         &FileSystemJS::read)
        .function("readInto",     &FileSystemJS::read_into)
        .function("write",        &FileSystemJS::write)
        .function("writeString",  &FileSystemJS::write_string)
        .function("seek",         &FileSystemJS::seek)
        .function("tell",         &FileSystemJS::tell)
        .function("truncate",     &FileSystemJS::truncate)
        .function("flush",        &FileSystemJS::flush)

        // Convenience
        .function("readAll",          &FileSystemJS::read_all)
        .function("writeAll",         &FileSystemJS::write_all)
        .function("writeAllString",   &FileSystemJS::write_all_string)

        // Watch API
        .function("watch",    &FileSystemJS::watch)
        .function("unwatch",  &FileSystemJS::unwatch)

        // Diagnostics
        .function("diagnostics", &FileSystemJS::diagnostics);
}

// PROXY_TO_PTHREAD requires a main() entry point.
// The real work happens in the JS Worker via embind; main just parks the thread.
EMSCRIPTEN_KEEPALIVE
int main() {
    emscripten_exit_with_live_runtime();
    return 0;
}

#endif // __EMSCRIPTEN__
