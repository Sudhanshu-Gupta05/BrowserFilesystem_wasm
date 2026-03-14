/**
 * MantleQueue.ts — The Mantle Queue, running on the JS main thread.
 *
 * Responsibilities
 * ────────────────
 * • Owns the Worker instance and the pending-promise map.
 * • Submits CoreQueueRequests to the Worker.
 * • Receives all lifecycle status messages from CoreQueue and:
 *     – Routes INSERT / START events to the optional `onTaskStatus` observer.
 *     – Resolves or rejects pending Promises on FINISH / FAIL.
 *     – Routes watch_event messages to registered WatchCallback functions.
 * • Provides `mantleInvoke(fn)` to schedule work on the main thread via
 *   queueMicrotask.
 *
 * All task lifecycle status events flow back to this queue for observability.
 * Callers can attach an `onTaskStatus` observer to monitor core queue health.
 */

import type { CoreQueueRequest }   from './CoreQueue';
import { CoreTaskId, TaskPriority } from './CoreTaskId';
import { TaskLifecycle }            from './TaskStatus';
import type {
    CoreTaskStatus,
    WatchEventMessage,
    WorkerToMainMessage,
}                                   from './TaskStatus';
import { assertMantleContext }      from './context';
import type { WatchEvent }          from '../types/filesystem';
import { FileSystemError, WorkerError } from '../types/errors';

// ─────────────────────────────────────────────────────────────────────────────
// Types
// ─────────────────────────────────────────────────────────────────────────────

export type WatchCallback = (event: WatchEvent, path: string) => void;

interface Pending {
    resolve: (value: unknown) => void;
    reject:  (reason: unknown) => void;
}

export interface MantleQueueOptions {
    worker:         Worker;
    /** Optional observer — called (via queueMicrotask) on every lifecycle event. */
    onTaskStatus?:  ((status: CoreTaskStatus) => void) | undefined;
}

// ─────────────────────────────────────────────────────────────────────────────
// MantleQueue
// ─────────────────────────────────────────────────────────────────────────────

export class MantleQueue {

    private readonly _worker:       Worker;
    private readonly _onTaskStatus: ((status: CoreTaskStatus) => void) | undefined;

    private _pending        = new Map<number, Pending>();
    private _nextId         = 1;
    private _disposed       = false;
    private _watchCallbacks = new Map<number, WatchCallback>();

    // Stable references for addEventListener / removeEventListener
    private readonly _onMessageBound: (e: MessageEvent) => void;
    private readonly _onErrorBound:   (e: ErrorEvent)   => void;

    constructor(opts: MantleQueueOptions) {
        assertMantleContext('MantleQueue constructor');
        this._worker       = opts.worker;
        this._onTaskStatus = opts.onTaskStatus;
        this._onMessageBound = (e: MessageEvent) => this._onMessage(e as MessageEvent<WorkerToMainMessage>);
        this._onErrorBound   = (e: ErrorEvent)   => this._onError(e);
        this._worker.addEventListener('message', this._onMessageBound);
        this._worker.addEventListener('error',   this._onErrorBound);
    }

    // ── Core invocation ─────────────────────────────────────────────────────

    /**
     * Submit a task to the Core Queue and return a Promise for its result.
     */
    submit<T>(
        taskId:    CoreTaskId,
        args:      unknown[],
        transfer?: ArrayBuffer,
        priority?: TaskPriority,
    ): Promise<T> {
        assertMantleContext('MantleQueue.submit');
        if (this._disposed) {
            return Promise.reject(new WorkerError('MantleQueue has been disposed'));
        }

        const id = this._nextId++;
        return new Promise<T>((resolve, reject) => {
            this._pending.set(id, { resolve: resolve as (v: unknown) => void, reject });
            const req: CoreQueueRequest = priority !== undefined
                ? { id, taskId, args, priority }
                : { id, taskId, args };
            if (transfer) {
                this._worker.postMessage({ ...req, transfer }, [transfer]);
            } else {
                this._worker.postMessage(req);
            }
        });
    }

    // ── Mantle invocation ────────────────────────────────────────────────────

    /**
     * Schedule `fn` on the Mantle (main) thread via queueMicrotask.
     * Runs after the current synchronous callstack unwinds, preventing
     * re-entrant calls into MantleQueue itself.
     */
    static mantleInvoke(fn: () => void): void {
        queueMicrotask(fn);
    }

    // ── Watch registration ───────────────────────────────────────────────────

    registerWatch(watchId: number, callback: WatchCallback): void {
        this._watchCallbacks.set(watchId, callback);
    }

    unregisterWatch(watchId: number): void {
        this._watchCallbacks.delete(watchId);
    }

    // ── Lifecycle ────────────────────────────────────────────────────────────

    dispose(reason = 'MantleQueue disposed'): void {
        if (this._disposed) return;
        this._disposed = true;
        this._worker.removeEventListener('message', this._onMessageBound);
        this._worker.removeEventListener('error',   this._onErrorBound);
        this._worker.terminate();
        const err = new WorkerError(reason);
        for (const [, p] of this._pending) p.reject(err);
        this._pending.clear();
        this._watchCallbacks.clear();
    }

    get pendingCount(): number { return this._pending.size; }

    // ── Private: message routing ─────────────────────────────────────────────

    private _onMessage(event: MessageEvent<WorkerToMainMessage>): void {
        const msg = event.data;

        if (msg.type === 'watch_event') {
            this._routeWatchEvent(msg);
            return;
        }

        if (msg.type === 'task_status') {
            this._routeTaskStatus(msg);
            return;
        }
    }

    private _routeTaskStatus(status: CoreTaskStatus): void {
        const { id, lifecycle } = status;

        // Notify the optional observer via queueMicrotask so that observer
        // code does not block promise resolution and cannot re-enter
        // MantleQueue synchronously.
        if (this._onTaskStatus) {
            queueMicrotask(() => this._onTaskStatus!(status));
        }

        if (lifecycle === TaskLifecycle.Finished || lifecycle === TaskLifecycle.Failed) {
            const pending = this._pending.get(id);
            if (!pending) return;
            this._pending.delete(id);

            if (lifecycle === TaskLifecycle.Failed) {
                const e = status.error!;
                pending.reject(new FileSystemError(e.code as never, e.message));
            } else if (status.buffer) {
                pending.resolve(new Uint8Array(status.buffer));
            } else {
                pending.resolve(status.result);
            }
        }
        // INSERT and STARTED are informational only — promise stays pending.
    }

    private _routeWatchEvent(msg: WatchEventMessage): void {
        this._watchCallbacks.get(msg.watchId)?.(msg.event, msg.path);
    }

    private _onError(event: ErrorEvent): void {
        const err = new WorkerError(event.message ?? 'Worker error');
        for (const [, p] of this._pending) p.reject(err);
        this._pending.clear();
    }
}
