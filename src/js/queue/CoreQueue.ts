/**
 * CoreQueue.ts — The Core Queue, running inside the Web Worker.
 *
 * Responsibilities
 * ────────────────
 * • Owns the serialised execution of all WASM FileSystem operations.
 * • Emits INSERT → START → FINISH/FAIL lifecycle status messages back to
 *   the Mantle Queue (main thread) via the injected `notify` callback.
 * • Supports a `priority` field on each request (reserved for future
 *   priority-based scheduling — currently treated as FIFO).
 *
 * Design
 * ──────
 * The queue is a simple async FIFO.  One item is dequeued and awaited at
 * a time; the next item is only picked up after the current one resolves
 * or rejects.  This matches the serial guarantee the current Worker
 * achieved implicitly via a single `async` message handler.
 *
 * `CoreQueue` never calls `postMessage` directly — it calls the injected
 * `notify(status)` function so it can be unit-tested without a Worker env.
 */

import { CoreTaskId, TaskPriority, CORE_RETURNING_BYTES } from './CoreTaskId';
import { TaskLifecycle }                                   from './TaskStatus';
import type { CoreTaskStatus }                             from './TaskStatus';
import { assertCoreContext }                               from './context';

// ─────────────────────────────────────────────────────────────────────────────
// Request shape — what the main thread sends to the Worker
// ─────────────────────────────────────────────────────────────────────────────

export interface CoreQueueRequest {
    id:        number;
    taskId:    CoreTaskId;
    args:      unknown[];
    transfer?: ArrayBuffer;   // Transferable payload (write/writeAll)
    priority?: TaskPriority;  // Reserved — not yet used for ordering
}

// ─────────────────────────────────────────────────────────────────────────────
// CoreQueue
// ─────────────────────────────────────────────────────────────────────────────

export class CoreQueue {

    private readonly _dispatch: (taskId: CoreTaskId, args: unknown[]) => unknown;
    private readonly _notify:   (msg: CoreTaskStatus, transfer?: ArrayBuffer) => void;

    private _queue:   CoreQueueRequest[] = [];
    private _running  = false;

    /**
     * @param dispatch  — routes a taskId + args to the correct WASM method.
     *                    Analogous to the task executor inside _core_q.
     * @param notify    — sends a CoreTaskStatus back to the Mantle thread.
     *                    In production this wraps `postMessage`; in tests it's a spy.
     */
    constructor(
        dispatch: (taskId: CoreTaskId, args: unknown[]) => unknown,
        notify:   (msg: CoreTaskStatus, transfer?: ArrayBuffer) => void,
    ) {
        this._dispatch = dispatch;
        this._notify   = notify;
    }

    // ── Public ──────────────────────────────────────────────────────────────

    /**
     * Enqueue a request.  Posts TaskLifecycle.Inserted immediately (INSERT),
     * then drains the queue serially.
     *
     * Submits a request to the Core Queue.
     */
    enqueue(req: CoreQueueRequest): void {
        assertCoreContext('CoreQueue.enqueue');

        // INSERT — notify mantle that the task was received
        this._notify({
            type:      'task_status',
            id:        req.id,
            taskId:    req.taskId,
            lifecycle: TaskLifecycle.Inserted,
            priority:  req.priority ?? TaskPriority.Normal,
        });

        this._queue.push(req);
        if (!this._running) void this._drain();
    }

    get isIdle(): boolean { return !this._running && this._queue.length === 0; }
    get size():   number  { return this._queue.length + (this._running ? 1 : 0); }

    // ── Private ─────────────────────────────────────────────────────────────

    private async _drain(): Promise<void> {
        this._running = true;
        while (this._queue.length > 0) {
            const req = this._queue.shift()!;
            await this._execute(req);
        }
        this._running = false;
    }

    private async _execute(req: CoreQueueRequest): Promise<void> {
        const { id, taskId, args, transfer, priority = TaskPriority.Normal } = req;

        // If the request carries a Transferable buffer (write/writeAll),
        // reconstruct the Uint8Array from it before dispatching.
        let effectiveArgs = args;
        if (transfer) {
            const u8 = new Uint8Array(transfer);
            effectiveArgs = [...args.slice(0, -1), u8];
        }

        // START — notify mantle that execution has begun
        this._notify({ type: 'task_status', id, taskId, lifecycle: TaskLifecycle.Started, priority });

        try {
            const raw = this._dispatch(taskId, effectiveArgs);
            // dispatch() may return a plain value or a Promise — await either
            const result = await Promise.resolve(raw);

            if (CORE_RETURNING_BYTES.has(taskId) && result instanceof Uint8Array) {
                // Transfer the buffer zero-copy back to the Mantle thread.
                // The slice() below isolates the exact bytes (avoids sending the
                // entire backing buffer when the view is a sub-range).
                const copy = result.buffer.slice(
                    result.byteOffset,
                    result.byteOffset + result.byteLength,
                ) as ArrayBuffer;

                // FINISH with Transferable
                const status: CoreTaskStatus = {
                    type: 'task_status', id, taskId, lifecycle: TaskLifecycle.Finished, priority, buffer: copy,
                };
                this._notify(status, copy);
            } else {
                // FINISH with plain result
                this._notify({
                    type: 'task_status', id, taskId, lifecycle: TaskLifecycle.Finished, priority, result,
                });
            }
        } catch (err) {
            // FAIL — serialise the error so it crosses the postMessage boundary
            const wfsErr = err as { code?: number; message?: string };
            this._notify({
                type:      'task_status',
                id,
                taskId,
                lifecycle: TaskLifecycle.Failed,
                priority,
                error: {
                    code:    typeof wfsErr.code === 'number' ? wfsErr.code : -1,
                    message: typeof wfsErr.message === 'string' ? wfsErr.message : String(err),
                },
            });
        }
    }
}
