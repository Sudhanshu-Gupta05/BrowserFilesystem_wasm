/**
 * context.ts — Thread context assertion helpers.
 *
 * No-ops in production builds. In development mode they throw a descriptive
 * error if code runs on the wrong thread, surfacing cross-thread mistakes
 * immediately.
 *
 * Usage:
 *   // Inside CoreQueue (Worker thread):
 *   assertCoreContext('CoreQueue.enqueue');
 *
 *   // Inside MantleQueue (main thread):
 *   assertMantleContext('MantleQueue.submit');
 */

// ─────────────────────────────────────────────────────────────────────────────
// Runtime environment detection
// ─────────────────────────────────────────────────────────────────────────────

/** Returns true when executing inside a Web Worker (DedicatedWorkerGlobalScope). */
export function isWorkerContext(): boolean {
    return (
        typeof WorkerGlobalScope !== 'undefined' &&
        // eslint-disable-next-line no-restricted-globals
        self instanceof WorkerGlobalScope
    );
}

// ─────────────────────────────────────────────────────────────────────────────
// Context assertions — only active in development mode
// ─────────────────────────────────────────────────────────────────────────────

const IS_DEV = typeof import.meta !== 'undefined'
    ? (import.meta as { env?: { DEV?: boolean } }).env?.DEV ?? false
    : false;

/**
 * Assert we are running on the Core thread (Web Worker).
 * Throws in DEV if called from the main thread.
 */
export function assertCoreContext(caller = 'unknown'): void {
    if (!IS_DEV) return;
    if (!isWorkerContext()) {
        throw new Error(
            `[wfs] assertCoreContext failed in "${caller}": ` +
            `must run on the Core Worker thread, but called from the main (Mantle) thread.`
        );
    }
}

/**
 * Assert we are running on the Mantle thread (JS main thread).
 * Throws in DEV if called from a Worker.
 */
export function assertMantleContext(caller = 'unknown'): void {
    if (!IS_DEV) return;
    if (isWorkerContext()) {
        throw new Error(
            `[wfs] assertMantleContext failed in "${caller}": ` +
            `must run on the Mantle (main) thread, but called from the Core Worker thread.`
        );
    }
}
