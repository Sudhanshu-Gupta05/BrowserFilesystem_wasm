#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace wfs {

// All error codes surfaced to JS via bindings
enum class ErrorCode : std::uint32_t {
    ok               = 0,
    not_found        = 1,
    already_exists   = 2,
    not_a_directory  = 3,
    is_a_directory   = 4,
    not_empty        = 5,
    invalid_handle   = 6,
    invalid_path     = 7,
    permission_denied= 8,
    out_of_memory    = 9,
    read_only        = 10,
    offset_out_of_range = 11,
    io_error         = 12,
    name_too_long    = 13,
    too_many_open_files = 14,
};

constexpr std::string_view error_message(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::ok:                  return "ok";
        case ErrorCode::not_found:           return "not found";
        case ErrorCode::already_exists:      return "already exists";
        case ErrorCode::not_a_directory:     return "not a directory";
        case ErrorCode::is_a_directory:      return "is a directory";
        case ErrorCode::not_empty:           return "directory not empty";
        case ErrorCode::invalid_handle:      return "invalid file handle";
        case ErrorCode::invalid_path:        return "invalid path";
        case ErrorCode::permission_denied:   return "permission denied";
        case ErrorCode::out_of_memory:       return "out of memory";
        case ErrorCode::read_only:           return "file opened read-only";
        case ErrorCode::offset_out_of_range: return "offset out of range";
        case ErrorCode::io_error:            return "i/o error";
        case ErrorCode::name_too_long:       return "name too long";
        case ErrorCode::too_many_open_files: return "too many open files";
    }
    return "unknown error";
}

// Thrown through the WASM boundary — embind translates to JS Error
struct FileSystemError {
    ErrorCode code;
    std::string message;

    explicit FileSystemError(ErrorCode c)
        : code(c), message(std::string(error_message(c))) {}

    FileSystemError(ErrorCode c, std::string extra)
        : code(c), message(std::string(error_message(c)) + ": " + std::move(extra)) {}
};

} // namespace wfs
