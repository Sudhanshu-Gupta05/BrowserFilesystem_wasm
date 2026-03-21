/**
 * filesystem.worker.ts  —  Core thread (Web Worker).
 *
 * Two-queue architecture
 * ──────────────────────
 * This Worker IS the Core Queue — it owns the WASM module instance and
 * serialises all FileSystem calls through a CoreQueue, which emits
 * INSERT → START → FINISH/FAIL lifecycle status messages back to the
 * Mantle Queue (main thread) after every operation.
 *
 * The CoreQueue serialises all WASM calls and emits lifecycle events
 * back to the Mantle Queue after each task.
 *
 * Message protocol (Worker ↔ main thread)
 * ────────────────────────────────────────
 * Incoming: CoreQueueRequest  { id, taskId, args, transfer?, priority? }
 * Outgoing: WorkerToMainMessage — discriminated union:
 *   { type: 'task_status', id, taskId, lifecycle, priority, result?, buffer?, error? }
 *   { type: 'watch_event', watchId, event, path }
 */

import type { WasmFilesystemModule, WasmFileSystem } from '../types/filesystem';
import { translateWasmError }                         from '../types/errors';
import { CoreQueue }                                  from '../queue/CoreQueue';
import { CoreTaskId }                                 from '../queue/CoreTaskId';
import type { CoreQueueRequest }                      from '../queue/CoreQueue';
import type { CoreTaskStatus, WatchEventMessage }     from '../queue/TaskStatus';

// ─────────────────────────────────────────────────────────────────────────────
// Worker state
// ─────────────────────────────────────────────────────────────────────────────

let _module:    WasmFilesystemModule | null = null;
let _fs:        WasmFileSystem | null       = null;
let _coreQueue: CoreQueue | null            = null;

// ─────────────────────────────────────────────────────────────────────────────
// Notify helper — posts CoreTaskStatus back to the Mantle thread.
// Handles Transferable ArrayBuffers (zero-copy read/readAll results).
// ─────────────────────────────────────────────────────────────────────────────

function notify(status: CoreTaskStatus, transfer?: ArrayBuffer): void {
    if (transfer) {
        postMessage(status, [transfer]);
    } else {
        postMessage(status);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Init — load WASM module, create FileSystem, wire CoreQueue
// ─────────────────────────────────────────────────────────────────────────────

async function initModule(
    jsUrl:             string,
    wasmUrl:           string,
    wasmMemory:        WebAssembly.Memory,
    maxOpenFiles:      number,
    poolInitialBlocks: number,
): Promise<void> {
    // Load the Emscripten JS glue via fetch + indirect eval.
    //
    // Why not import():
    //   Vite transforms module workers in dev mode in a way that makes
    //   dynamic import() treat blob: URLs as classic scripts, not ES modules.
    //   This causes "Unexpected token 'export'" if we append an export, and
    //   leaves WasmFilesystem inaccessible if we don't.
    //
    // How eval works here:
    //   `(0, eval)(jsText)` is indirect eval — it runs in the global (self)
    //   scope. Emscripten outputs `var WasmFilesystem = (()=>{...})()` which
    //   in an indirect eval sets self.WasmFilesystem (globalThis.WasmFilesystem).
    //
    // pthread workers:
    //   Emscripten's dc() spawns pthreads by creating new Worker(mainScriptUrlOrBlob).
    //   We supply a classic-script blob (no export line) so that the pthread
    //   workers load the same Emscripten code without ES-module syntax issues.
    //   The blob is revoked only AFTER factory() resolves (all pthreads spawned).
    const jsText = await fetch(jsUrl).then((r) => r.text());

    // Execute Emscripten script in the global scope → sets globalThis.WasmFilesystem
    // eslint-disable-next-line no-new-func
    (0, eval)(jsText);

    const factory = (globalThis as unknown as Record<string, unknown>)['WasmFilesystem'] as
        ((opts: object) => Promise<WasmFilesystemModule>) | undefined;
    if (typeof factory !== 'function') {
        throw new Error('WasmFilesystem factory not found — jsUrl may not point to the Emscripten glue file');
    }

    // Classic-script blob for pthread worker spawning (no ES export line)
    const pthreadBlob    = new Blob([jsText], { type: 'application/javascript' });
    const pthreadBlobUrl = URL.createObjectURL(pthreadBlob);

    _module = await factory({
        wasmMemory,
        locateFile:          (p: string) => p.endsWith('.wasm') ? wasmUrl : p,
        mainScriptUrlOrBlob: pthreadBlobUrl,
    });

    // All pthreads spawned during init — safe to revoke now
    URL.revokeObjectURL(pthreadBlobUrl);

    _fs = new _module.FileSystem(maxOpenFiles, poolInitialBlocks);

    // Wire the CoreQueue: dispatch routes taskId → WASM method;
    // notify posts lifecycle status messages to the Mantle thread.
    _coreQueue = new CoreQueue(dispatch, notify);
}

// ─────────────────────────────────────────────────────────────────────────────
// Dispatch — routes a CoreTaskId + args to the correct WasmFileSystem method.
// Called exclusively from CoreQueue._execute (inside the Worker thread).
// ─────────────────────────────────────────────────────────────────────────────

function dispatch(taskId: CoreTaskId, args: unknown[]): unknown {
    if (!_fs) throw new Error('FileSystem not initialized');

    switch (taskId) {
        // ── Directory ────────────────────────────────────────────
        case CoreTaskId.Mkdir:          return _fs.mkdir(args[0] as string);
        case CoreTaskId.MkdirP:         return _fs.mkdirP(args[0] as string);
        case CoreTaskId.Rmdir:          return _fs.rmdir(args[0] as string);
        case CoreTaskId.Unlink:         return _fs.unlink(args[0] as string);
        case CoreTaskId.Rename:         return _fs.rename(args[0] as string, args[1] as string);
        case CoreTaskId.Exists:         return _fs.exists(args[0] as string);
        case CoreTaskId.Stat:           return _fs.stat(args[0] as string);
        case CoreTaskId.Readdir:        return _fs.readdir(args[0] as string);

        // ── Handle-based I/O ─────────────────────────────────────
        case CoreTaskId.Open:           return _fs.open(args[0] as string, args[1] as number);
        case CoreTaskId.Close:          return _fs.close(args[0] as number);
        case CoreTaskId.Read:           return _fs.read(args[0] as number, args[1] as number);
        case CoreTaskId.ReadInto:       return _fs.readInto(args[0] as number, args[1] as Uint8Array, args[2] as number);
        case CoreTaskId.Write:          return _fs.write(args[0] as number, args[1] as Uint8Array);
        case CoreTaskId.WriteString:    return _fs.writeString(args[0] as number, args[1] as string);
        case CoreTaskId.Seek:           return _fs.seek(args[0] as number, args[1] as number, args[2] as 0 | 1 | 2);
        case CoreTaskId.Tell:           return _fs.tell(args[0] as number);
        case CoreTaskId.Truncate:       return _fs.truncate(args[0] as number, args[1] as number);
        case CoreTaskId.Flush:          return _fs.flush(args[0] as number);

        // ── Convenience ──────────────────────────────────────────
        case CoreTaskId.ReadAll:        return _fs.readAll(args[0] as string);
        case CoreTaskId.WriteAll:       return _fs.writeAll(args[0] as string, args[1] as Uint8Array);
        case CoreTaskId.WriteAllString: return _fs.writeAllString(args[0] as string, args[1] as string);

        // ── Watch API ────────────────────────────────────────────
        case CoreTaskId.Watch: {
            // args: [path, watchId, recursive]
            // The JS-side watchId is used to route the callback back to the
            // correct WatchCallback in MantleQueue._watchCallbacks.
            const [path, watchId, recursive] = args as [string, number, boolean];
            _fs.watch(path, (_ev: number, _p: string) => {
                const wm: WatchEventMessage = {
                    type:    'watch_event',
                    watchId: watchId,
                    event:   _ev as never,
                    path:    _p,
                };
                postMessage(wm);
            }, recursive);
            return watchId;
        }

        case CoreTaskId.Unwatch:        return _fs.unwatch(args[0] as number);

        // ── Diagnostics ──────────────────────────────────────────
        case CoreTaskId.Diagnostics:    return _fs.diagnostics();

        default:
            throw new Error(`[CoreQueue] Unknown taskId: ${taskId}`);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Message handler — entry point for all main-thread → Worker messages
// ─────────────────────────────────────────────────────────────────────────────

self.addEventListener('message', async (event: MessageEvent<CoreQueueRequest>) => {
    const req = event.data;

    // The init task is handled specially before CoreQueue exists.
    if (req.taskId === CoreTaskId.Init) {
        const [jsUrl, wasmUrl, wasmMemory, maxOpenFiles, poolInitialBlocks] = req.args as
            [string, string, WebAssembly.Memory, number, number];
        try {
            await initModule(jsUrl, wasmUrl, wasmMemory, maxOpenFiles, poolInitialBlocks);
            notify({
                type:      'task_status',
                id:        req.id,
                taskId:    CoreTaskId.Init,
                lifecycle: 'finished' as never,
                priority:  'normal' as never,
                result:    true,
            });
        } catch (err) {
            const e = translateWasmError(err);
            notify({
                type:      'task_status',
                id:        req.id,
                taskId:    CoreTaskId.Init,
                lifecycle: 'failed' as never,
                priority:  'normal' as never,
                error:     { code: -1, message: e.message },
            });
        }
        return;
    }

    // All other tasks go through CoreQueue for lifecycle tracking.
    if (!_coreQueue) {
        notify({
            type:      'task_status',
            id:        req.id,
            taskId:    req.taskId,
            lifecycle: 'failed' as never,
            priority:  req.priority ?? 'normal' as never,
            error:     { code: -1, message: 'CoreQueue not ready — call init first' },
        });
        return;
    }

    // Reconstruct the CoreQueueRequest with the transferred ArrayBuffer if present
    const enqReq: CoreQueueRequest = { id: req.id, taskId: req.taskId, args: req.args };
    if (event.data.transfer !== undefined) enqReq.transfer = event.data.transfer;
    if (req.priority        !== undefined) enqReq.priority = req.priority;
    _coreQueue.enqueue(enqReq);
});
