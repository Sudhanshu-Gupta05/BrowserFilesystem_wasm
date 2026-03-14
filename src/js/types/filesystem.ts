// TypeScript declarations mirroring the EMSCRIPTEN_BINDINGS in bindings.cpp.
// These types represent the WASM module's public surface exactly.

// ----------------------------------------------------------------
// Enums (values match C++ ErrorCode / WatchEvent)
// ----------------------------------------------------------------

export const enum ErrorCode {
    ok               = 0,
    notFound         = 1,
    alreadyExists    = 2,
    notADirectory    = 3,
    isADirectory     = 4,
    notEmpty         = 5,
    invalidHandle    = 6,
    invalidPath      = 7,
    permissionDenied = 8,
    outOfMemory      = 9,
    readOnly         = 10,
    offsetOutOfRange = 11,
    ioError          = 12,
    nameTooLong      = 13,
    tooManyOpenFiles = 14,
}

export const enum WatchEvent {
    created  = 0,
    modified = 1,
    deleted  = 2,
}

// ----------------------------------------------------------------
// OpenFlags bit constants (read from WASM module at runtime)
// ----------------------------------------------------------------
export const enum OpenFlags {
    readOnly  = 0,
    writeOnly = 1,
    readWrite = 2,
    create    = 4,
    truncate  = 8,
    append    = 16,
}

// ----------------------------------------------------------------
// Value objects returned by the WASM module
// ----------------------------------------------------------------

/** Returned by FileSystem.stat() */
export interface StatInfo {
    readonly name:        string;
    readonly isDirectory: boolean;
    readonly size:        number;
    readonly ctimeSec:    number;
    readonly mtimeSec:    number;
    readonly mode:        number;
}

/** One entry in a directory listing */
export interface DirEntry {
    readonly name:        string;
    readonly isDirectory: boolean;
    readonly size:        number;
}

/** Live memory usage from FileSystem.diagnostics() */
export interface DiagnosticsInfo {
    readonly totalPoolBlocks: number;
    readonly allocatedBlocks: number;
    readonly openHandles:     number;
    readonly watchCount:      number;
}

/** Error object thrown across the WASM boundary */
export interface FileSystemError {
    readonly code:    ErrorCode;
    readonly message: string;
}

// ----------------------------------------------------------------
// WASM FileSystem class (mirrors FileSystemJS in bindings.cpp)
// ----------------------------------------------------------------

export interface WasmFileSystem {
    // Directory operations
    mkdir(path: string): void;
    mkdirP(path: string): void;
    rmdir(path: string): void;
    unlink(path: string): void;
    rename(from: string, to: string): void;
    exists(path: string): boolean;
    stat(path: string): StatInfo;
    readdir(path: string): DirEntry[];

    // File I/O — handle-based
    open(path: string, flags: number): number;
    close(handle: number): void;
    read(handle: number, length: number): Uint8Array;
    readInto(handle: number, dest: Uint8Array, length: number): number;
    write(handle: number, data: Uint8Array): number;
    writeString(handle: number, text: string): number;
    seek(handle: number, offset: number, whence: SeekWhence): number;
    tell(handle: number): number;
    truncate(handle: number, newSize: number): void;
    flush(handle: number): void;

    // Convenience
    readAll(path: string): Uint8Array;
    writeAll(path: string, data: Uint8Array): void;
    writeAllString(path: string, text: string): void;

    // Watch API — like psweb property connections
    watch(path: string, callback: (event: WatchEvent, path: string) => void, recursive: boolean): number;
    unwatch(watchId: number): void;

    // Diagnostics
    diagnostics(): DiagnosticsInfo;
}

/** Minimal Emscripten module base — avoids requiring @types/emscripten at runtime. */
interface EmscriptenModule {
    HEAPU8:      Uint8Array;
    HEAP32:      Int32Array;
    wasmMemory?: WebAssembly.Memory;
}

/** Emscripten module with the FileSystem constructor and constants. */
export interface WasmFilesystemModule extends EmscriptenModule {
    FileSystem: new (maxOpenFiles: number, poolInitialBlocks: number) => WasmFileSystem;

    // Constants mirrored from C++
    FLAG_READ_ONLY:  number;
    FLAG_WRITE_ONLY: number;
    FLAG_READ_WRITE: number;
    FLAG_CREATE:     number;
    FLAG_TRUNCATE:   number;
    FLAG_APPEND:     number;

    WATCH_CREATED:   number;
    WATCH_MODIFIED:  number;
    WATCH_DELETED:   number;

    ErrorCode: Record<keyof typeof ErrorCode, number>;
}

export const enum SeekWhence {
    set = 0, // SEEK_SET
    cur = 1, // SEEK_CUR
    end = 2, // SEEK_END
}
