/**
 * wasm-filesystem.ts  —  Public API for the wasm_filesystem module.
 *
 * Two-queue architecture
 * ──────────────────────
 *   Mantle Queue (MantleQueue — this file / main thread)
 *   ─────────────────────────────────────────────────────
 *   • User-facing async API lives here.
 *   • Submits CoreQueueRequests to the Core thread via postMessage.
 *   • Receives INSERT → START → FINISH/FAIL lifecycle status events and
 *     routes them to pending Promises and watch callbacks.
 *   • `mantleInvoke(fn)` schedules work on the main thread via queueMicrotask.
 *
 *   Core Queue (CoreQueue — filesystem.worker.ts / Worker thread)
 *   ──────────────────────────────────────────────────────────────
 *   • Owns the WASM module instance (C++ FileSystem, MemoryPool, pthread).
 *   • Serialises all C++ calls one at a time (FIFO, with priority reserved).
 *   • Emits lifecycle status messages to the Mantle after each task.
 *
 * Usage example
 * ─────────────
 *   const fs = await WasmFilesystem.create({
 *     jsUrl:   '/wasm/wasm_filesystem.js',
 *     wasmUrl: '/wasm/wasm_filesystem.wasm',
 *   });
 *
 *   await fs.mkdirP('/project/src');
 *   await fs.writeAllString('/project/src/main.c', '#include <stdio.h>\n');
 *   const data = await fs.readAll('/project/src/main.c');
 *   console.log(new TextDecoder().decode(data));
 *
 *   const watchId = await fs.watchAsync('/project', (event, path) => {
 *     console.log('changed:', path, event);
 *   }, true);
 *
 *   await fs.unwatch(watchId);
 *   fs.dispose();
 */

import type { WatchEvent, DirEntry, StatInfo, DiagnosticsInfo } from './types/filesystem';
import { FileSystemError, WasmLoadError, WorkerError }          from './types/errors';
import { MantleQueue }                                           from './queue/MantleQueue';
import type { WatchCallback }                                    from './queue/MantleQueue';
import { CoreTaskId, TaskPriority }                              from './queue/CoreTaskId';
import type { CoreTaskStatus }                                   from './queue/TaskStatus';

export type { WatchEvent, DirEntry, StatInfo, DiagnosticsInfo, WatchCallback };
export { FileSystemError, WasmLoadError, WorkerError };
export type { CoreTaskStatus };
export { CoreTaskId, TaskPriority };

// Re-export MantleQueue.mantleInvoke as a module-level helper so callers
// don't need to import MantleQueue directly.
export const mantleInvoke = MantleQueue.mantleInvoke;

// ─────────────────────────────────────────────────────────────────────────────
// Public options
// ─────────────────────────────────────────────────────────────────────────────

export interface WasmFilesystemOptions {
    /** URL of the Emscripten-generated .js glue file */
    jsUrl: string;
    /** URL of the .wasm binary */
    wasmUrl: string;
    /** Maximum simultaneously open file handles (default: 256) */
    maxOpenFiles?: number;
    /** MemGuard pool ceiling in megabytes (default: 128 MB). Ignored when the
     *  WASM module already has an active pool (e.g. multiple FileSystem instances). */
    poolMaxMb?: number;
    /** Initial WASM memory in bytes (default: 32 MB) */
    initialMemoryBytes?: number;
    /** Maximum WASM memory in bytes (default: 256 MB) */
    maximumMemoryBytes?: number;
    /**
     * Pre-built Worker instance — preferred when using Vite's `?worker` import
     * (e.g. `import FsWorker from './worker/filesystem.worker.ts?worker'`).
     * Takes precedence over workerUrl.
     */
    worker?: Worker;
    /** URL of the worker script (fallback if worker instance not provided) */
    workerUrl?: string;
    /**
     * Optional observer — called on every Core Queue lifecycle event
     * (INSERT, START, FINISH, FAIL).
     */
    onTaskStatus?: (status: CoreTaskStatus) => void;
}

// ─────────────────────────────────────────────────────────────────────────────
// WasmFilesystem — Mantle-side facade over MantleQueue
// ─────────────────────────────────────────────────────────────────────────────

export class WasmFilesystem {

    private readonly _mantle: MantleQueue;
    private _nextWatchId = 1;

    private constructor(mantle: MantleQueue) {
        this._mantle = mantle;
    }

    // ── Factory ──────────────────────────────────────────────────────────────

    static async create(opts: WasmFilesystemOptions): Promise<WasmFilesystem> {
        const {
            jsUrl,
            wasmUrl,
            maxOpenFiles       = 256,
            poolMaxMb          = 128,
            initialMemoryBytes = 32  * 1024 * 1024,
            maximumMemoryBytes = 256 * 1024 * 1024,
            onTaskStatus,
        } = opts;

        // Create SharedArrayBuffer-backed WASM memory for the two-thread setup.
        let wasmMemory: WebAssembly.Memory;
        try {
            wasmMemory = new WebAssembly.Memory({
                initial: Math.ceil(initialMemoryBytes / 65536),
                maximum: Math.ceil(maximumMemoryBytes / 65536),
                shared:  true,
            });
        } catch (err) {
            throw new WasmLoadError(err);
        }

        // Prefer a pre-built Worker instance (from Vite's `?worker` import).
        // Fall back to constructing one from a URL (workerUrl option or import.meta).
        // NOTE: new URL('./worker/filesystem.worker.ts', import.meta.url) only works
        // correctly when this file is within Vite's configured root. When it is not
        // (e.g. root:'demo' and this file is in src/), Vite emits the .ts source
        // verbatim as an asset instead of bundling it. Pass `worker:` from demo/main.ts
        // using `?worker` to avoid this.
        let worker: Worker;
        if (opts.worker) {
            worker = opts.worker;
        } else {
            const workerUrl = opts.workerUrl
                ?? new URL('./worker/filesystem.worker.ts', import.meta.url).href;
            try {
                worker = new Worker(workerUrl, { type: 'module', name: 'wfs-core-queue' });
            } catch (err) {
                throw new WasmLoadError(`Cannot create Core Queue worker from ${workerUrl}: ${err}`);
            }
        }

        const mantleOpts = onTaskStatus
            ? { worker, onTaskStatus }
            : { worker };
        const mantle = new MantleQueue(mantleOpts);
        const client = new WasmFilesystem(mantle);

        // Initialise the WASM module on the Core thread.
        // coreInvoke equivalent: submit Init task and await it on the Mantle.
        await mantle.submit(
            CoreTaskId.Init,
            [jsUrl, wasmUrl, wasmMemory, maxOpenFiles, poolMaxMb],
        );

        return client;
    }

    // ── Directory operations ─────────────────────────────────────────────────

    mkdir(path: string):              Promise<void>      { return this._core(CoreTaskId.Mkdir,   [path]); }
    mkdirP(path: string):             Promise<void>      { return this._core(CoreTaskId.MkdirP,  [path]); }
    rmdir(path: string):              Promise<void>      { return this._core(CoreTaskId.Rmdir,   [path]); }
    unlink(path: string):             Promise<void>      { return this._core(CoreTaskId.Unlink,  [path]); }
    rename(from: string, to: string): Promise<void>      { return this._core(CoreTaskId.Rename,  [from, to]); }
    exists(path: string):             Promise<boolean>   { return this._core(CoreTaskId.Exists,  [path]); }
    stat(path: string):               Promise<StatInfo>  { return this._core(CoreTaskId.Stat,    [path]); }
    readdir(path: string):            Promise<DirEntry[]>{ return this._core(CoreTaskId.Readdir, [path]); }

    // ── Handle-based I/O ─────────────────────────────────────────────────────

    open(path: string, flags: number): Promise<number> { return this._core(CoreTaskId.Open,  [path, flags]); }
    close(handle: number):             Promise<void>   { return this._core(CoreTaskId.Close, [handle]); }
    flush(handle: number):             Promise<void>   { return this._core(CoreTaskId.Flush, [handle]); }
    tell(handle: number):              Promise<number> { return this._core(CoreTaskId.Tell,  [handle]); }

    read(handle: number, length: number): Promise<Uint8Array> {
        return this._core(CoreTaskId.Read, [handle, length]);
    }

    /** Zero-copy write: transfers `data` buffer to the Core Queue (avoids a copy). */
    write(handle: number, data: Uint8Array): Promise<number> {
        const buf = data.buffer.slice(0) as ArrayBuffer;
        return this._coreTransfer(CoreTaskId.Write, [handle, data.length], buf);
    }

    writeString(handle: number, text: string): Promise<number> {
        return this._core(CoreTaskId.WriteString, [handle, text]);
    }

    seek(handle: number, offset: number, whence: 0 | 1 | 2): Promise<number> {
        return this._core(CoreTaskId.Seek, [handle, offset, whence]);
    }

    truncate(handle: number, newSize: number): Promise<void> {
        return this._core(CoreTaskId.Truncate, [handle, newSize]);
    }

    // ── Convenience ──────────────────────────────────────────────────────────

    readAll(path: string): Promise<Uint8Array> {
        return this._core(CoreTaskId.ReadAll, [path]);
    }

    writeAll(path: string, data: Uint8Array): Promise<void> {
        const buf = data.buffer.slice(0) as ArrayBuffer;
        return this._coreTransfer(CoreTaskId.WriteAll, [path], buf);
    }

    writeAllString(path: string, text: string): Promise<void> {
        return this._core(CoreTaskId.WriteAllString, [path, text]);
    }

    diagnostics(): Promise<DiagnosticsInfo> {
        return this._core(CoreTaskId.Diagnostics, []);
    }

    // ── Watch API ────────────────────────────────────────────────────────────

    /**
     * Register a watch callback on `path`.
     * The C++ watch fires on the Core thread; the Worker posts a watch_event
     * message which MantleQueue routes to this callback on the main thread.
     * Analogous to psweb's property connection pattern.
     */
    watchAsync(path: string, callback: WatchCallback, recursive = false): Promise<number> {
        const watchId = this._nextWatchId++;
        this._mantle.registerWatch(watchId, callback);
        return this._core<number>(CoreTaskId.Watch, [path, watchId, recursive])
            .then(() => watchId);
    }

    async unwatch(watchId: number): Promise<void> {
        this._mantle.unregisterWatch(watchId);
        await this._core(CoreTaskId.Unwatch, [watchId]);
    }

    // ── Lifecycle ────────────────────────────────────────────────────────────

    dispose(): void {
        this._mantle.dispose('WasmFilesystem disposed');
    }

    get pendingCount(): number { return this._mantle.pendingCount; }

    // ── Private helpers ──────────────────────────────────────────────────────

    /** Submit a task to the Core Queue (coreInvoke equivalent). */
    private _core<T>(taskId: CoreTaskId, args: unknown[], priority?: TaskPriority): Promise<T> {
        return this._mantle.submit<T>(taskId, args, undefined, priority);
    }

    /** Submit a task with a Transferable ArrayBuffer (zero-copy path). */
    private _coreTransfer<T>(taskId: CoreTaskId, args: unknown[], transfer: ArrayBuffer): Promise<T> {
        return this._mantle.submit<T>(taskId, args, transfer);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// OpenFlags helper — ergonomic bitwise builder
// ─────────────────────────────────────────────────────────────────────────────

export const Flags = {
    get ReadOnly()           { return 0;       },
    get WriteOnly()          { return 1;       },
    get ReadWrite()          { return 2;       },
    get Create()             { return 4;       },
    get Truncate()           { return 8;       },
    get Append()             { return 16;      },
    get WriteCreate()        { return 1 | 4;   },
    get WriteCreateTruncate(){ return 1 | 4 | 8; },
    get ReadWriteCreate()    { return 2 | 4;   },
};
