/**
 * CoreTaskId.ts — Typed identifiers for every operation that runs on the
 * Core Queue (the Web Worker / WASM thread).
 *
 * Every string that crosses the main-thread ↔ Worker boundary is expressed
 * as a member of this enum so that both sides are always in sync.
 */

// Using a regular enum (not const enum) so values are preserved at runtime
// and can be used in Sets and Maps inside the Worker.
export enum CoreTaskId {
    // ── Lifecycle ────────────────────────────────────────────────
    Init            = 'init',

    // ── Directory operations ─────────────────────────────────────
    Mkdir           = 'mkdir',
    MkdirP          = 'mkdirP',
    Rmdir           = 'rmdir',
    Unlink          = 'unlink',
    Rename          = 'rename',
    Exists          = 'exists',
    Stat            = 'stat',
    Readdir         = 'readdir',

    // ── Handle-based I/O ─────────────────────────────────────────
    Open            = 'open',
    Close           = 'close',
    Read            = 'read',
    ReadInto        = 'readInto',
    Write           = 'write',
    WriteString     = 'writeString',
    Seek            = 'seek',
    Tell            = 'tell',
    Truncate        = 'truncate',
    Flush           = 'flush',

    // ── Convenience ──────────────────────────────────────────────
    ReadAll         = 'readAll',
    WriteAll        = 'writeAll',
    WriteAllString  = 'writeAllString',

    // ── Watch API ────────────────────────────────────────────────
    Watch           = 'watch',
    Unwatch         = 'unwatch',

    // ── Diagnostics ──────────────────────────────────────────────
    Diagnostics     = 'diagnostics',
}

/**
 * Task priority — reserved for future priority-based scheduling on the
 * core queue. Currently all tasks default to Normal.
 */
export const enum TaskPriority {
    High   = 'high',
    Normal = 'normal',
    Low    = 'low',
}

/**
 * Operations whose return value is a Uint8Array — the underlying ArrayBuffer
 * is transferred (zero-copy Transferable) back to the main thread.
 * Centralised here so both CoreQueue and MantleQueue agree on the same set.
 */
export const CORE_RETURNING_BYTES = new Set<CoreTaskId>([
    CoreTaskId.Read,
    CoreTaskId.ReadAll,
]);
