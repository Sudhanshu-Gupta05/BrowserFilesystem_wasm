/**
 * TaskStatus.ts — Task lifecycle message types for the Core ↔ Mantle protocol.
 *
 * Every task that runs on the Core Queue emits four lifecycle events back to
 * the Mantle Queue:
 *
 *   INSERT  — task was enqueued
 *   START   — task began executing
 *   FINISH  — task completed successfully  (carries the result)
 *   FAIL    — task threw an exception      (carries the error)
 *
 * All messages carry a `type` discriminant so that the main-thread handler
 * is a clean switch/if-chain with no fragile `id === 'watch_event'` hacks.
 */

import type { CoreTaskId, TaskPriority } from './CoreTaskId';
import type { WatchEvent }               from '../types/filesystem';

// ─────────────────────────────────────────────────────────────────────────────
// Task lifecycle enum
// ─────────────────────────────────────────────────────────────────────────────

export const enum TaskLifecycle {
    Inserted = 'inserted',  // task enqueued on core              (INSERT)
    Started  = 'started',   // task dequeued and executing        (START)
    Finished = 'finished',  // task completed normally            (FINISH)
    Failed   = 'failed',    // task threw an exception            (FAIL)
}

// ─────────────────────────────────────────────────────────────────────────────
// CoreTaskStatus — the primary lifecycle message
//
// Sent by the Worker to the main thread on every lifecycle transition.
// When lifecycle === Finished the message also carries the task result so that
// the main thread does NOT need a separate WorkerResponse message.
// When lifecycle === Failed the message carries a serialisable error object.
// ─────────────────────────────────────────────────────────────────────────────

export interface CoreTaskStatus {
    readonly type:      'task_status';
    readonly id:        number;           // request id — ties back to Pending map
    readonly taskId:    CoreTaskId;
    readonly lifecycle: TaskLifecycle;
    readonly priority:  TaskPriority;

    // Present only when lifecycle === Finished
    readonly result?:   unknown;
    readonly buffer?:   ArrayBuffer;      // Transferable — set for read/readAll

    // Present only when lifecycle === Failed
    readonly error?: {
        readonly code:    number;
        readonly message: string;
    };
}

// ─────────────────────────────────────────────────────────────────────────────
// WatchEventMessage — watch callback notification
//
// Replaces the former `{ id: 'watch_event', result: [...] }` hack.
// ─────────────────────────────────────────────────────────────────────────────

export interface WatchEventMessage {
    readonly type:    'watch_event';
    readonly watchId: number;
    readonly event:   WatchEvent;
    readonly path:    string;
}

// ─────────────────────────────────────────────────────────────────────────────
// WorkerToMainMessage — discriminated union of everything the Worker can send
// ─────────────────────────────────────────────────────────────────────────────

export type WorkerToMainMessage = CoreTaskStatus | WatchEventMessage;
