/**
 * ProcessManager.ts
 *
 * Browser-side process model.  Each "process" is a Web Worker that
 * runs a user command.  The C++ ProcessTable (in the WASM worker)
 * keeps authoritative state; this file drives it from JS.
 *
 * Ctrl+C handling
 * ───────────────
 * The terminal attaches a keydown listener.  When it sees Ctrl+C it
 * calls ProcessManager.interrupt(). That delivers SIGINT to the
 * foreground process:
 *  1. C++ ProcessTable transitions state → stopping.
 *  2. We postMessage({ signal: 'SIGINT' }) to the Worker.
 *  3. The Worker's signal handler resolves any in-flight promise with
 *     a SignalError, then calls self.close().
 *  4. Worker fires 'close' → we call processTable.onWorkerExit(pid, -2).
 *
 * Streams
 * ───────
 * Each process gets a MessageChannel pair for stdin/stdout/stderr so
 * output can be piped without sharing the filesystem worker's channel.
 */

import type { WasmFilesystem } from '../wasm-filesystem';

// ----------------------------------------------------------------
// Public types
// ----------------------------------------------------------------

export const Signals = {
    SIGHUP:  1,
    SIGINT:  2,
    SIGQUIT: 3,
    SIGKILL: 9,
    SIGTERM: 15,
    SIGSTOP: 17,
    SIGCONT: 18,
    SIGCHLD: 20,
    SIGUSR1: 30,
    SIGUSR2: 31,
} as const;

export type SignalName = keyof typeof Signals;

/** Called when a process writes to stdout or stderr */
export type OutputHandler = (chunk: string) => void;

/** Error thrown in callers when the foreground process is killed by signal */
export class SignalError extends Error {
    constructor(public readonly signal: number) {
        super(`Process killed by signal ${signal}`);
        this.name = 'SignalError';
        Object.setPrototypeOf(this, new.target.prototype);
    }
}

export interface SpawnOptions {
    /** Human-readable name for ps / diagnostics */
    name: string;
    /** Absolute path to the "executable" file in memfs (JS module) */
    execPath: string;
    /** argv[0..n] */
    argv: string[];
    /** Environment variables */
    env?: Record<string, string>;
    /** Current working directory */
    cwd?: string;
    /** Called on stdout writes */
    onStdout?: OutputHandler;
    /** Called on stderr writes */
    onStderr?: OutputHandler;
}

interface ProcessEntry {
    pid:      number;
    name:     string;
    worker:   Worker;
    /** Promise that resolves to exit code when the process finishes */
    done:     Promise<number>;
    _resolve: (code: number) => void;
    _reject:  (err: unknown) => void;
}

// ----------------------------------------------------------------
// ProcessManager
// ----------------------------------------------------------------

export class ProcessManager {
    private _table = new Map<number, ProcessEntry>();
    private _nextPid = 1;
    /** The pid of the process that receives keyboard signals */
    private _foregroundPid: number | null = null;
    private _wasmFs: WasmFilesystem;

    constructor(wasmFs: WasmFilesystem) {
        this._wasmFs = wasmFs;
    }

    // ----------------------------------------------------------------
    // spawn — start a new process
    // ----------------------------------------------------------------

    async spawn(opts: SpawnOptions): Promise<{ pid: number; done: Promise<number> }> {
        const pid = this._nextPid++;

        // Read the script source from memfs and turn it into a Worker blob
        const scriptBytes = await this._wasmFs.readAll(opts.execPath);
        const scriptText  = new TextDecoder().decode(scriptBytes);
        const blob = new Blob([scriptText], { type: 'application/javascript' });
        const workerUrl = URL.createObjectURL(blob);

        // Channels for stdout and stderr
        const stdoutChannel = new MessageChannel();
        const stderrChannel = new MessageChannel();

        let _resolve!: (code: number) => void;
        let _reject!:  (err: unknown)  => void;
        const done = new Promise<number>((res, rej) => {
            _resolve = res;
            _reject  = rej;
        });

        const worker = new Worker(workerUrl, { type: 'module', name: opts.name });

        const entry: ProcessEntry = { pid, name: opts.name, worker, done, _resolve, _reject };
        this._table.set(pid, entry);

        // Wire stdout/stderr ports
        if (opts.onStdout) {
            stdoutChannel.port1.onmessage = (e: MessageEvent<string>) => opts.onStdout!(e.data);
        }
        if (opts.onStderr) {
            stderrChannel.port1.onmessage = (e: MessageEvent<string>) => opts.onStderr!(e.data);
        }

        // Send init message with transferable ports
        worker.postMessage({
            type:     'init',
            pid,
            argv:     [opts.execPath, ...opts.argv],
            env:      opts.env ?? {},
            cwd:      opts.cwd ?? '/',
            stdout:   stdoutChannel.port2,
            stderr:   stderrChannel.port2,
        }, [stdoutChannel.port2, stderrChannel.port2]);

        // Listen for exit
        worker.addEventListener('message', (e: MessageEvent) => {
            if (e.data?.type === 'exit') {
                const code: number = e.data.code ?? 0;
                this._handleExit(pid, code);
            }
        });
        worker.addEventListener('error', (e: ErrorEvent) => {
            this._handleExit(pid, 1);
            console.error(`[process:${pid}] uncaught error:`, e.message);
        });

        // Set foreground
        this._foregroundPid = pid;

        URL.revokeObjectURL(workerUrl); // blob URL no longer needed after Worker start
        return { pid, done };
    }

    // ----------------------------------------------------------------
    // Signal delivery
    // ----------------------------------------------------------------

    /** Send a signal to a specific process by pid */
    signal(pid: number, sig: number): boolean {
        const entry = this._table.get(pid);
        if (!entry) return false;

        entry.worker.postMessage({ type: 'signal', signal: sig });

        // SIGKILL: forcibly terminate the Worker immediately
        if (sig === Signals.SIGKILL) {
            entry.worker.terminate();
            this._handleExit(pid, -Signals.SIGKILL);
        }

        return true;
    }

    /**
     * Keyboard Ctrl+C — delivers SIGINT to the foreground process.
     * Returns true if a foreground process was running.
     */
    interrupt(): boolean {
        if (this._foregroundPid === null) return false;
        return this.signal(this._foregroundPid, Signals.SIGINT);
    }

    /**
     * Keyboard Ctrl+Z — delivers SIGSTOP to the foreground process.
     */
    suspend(): boolean {
        if (this._foregroundPid === null) return false;
        return this.signal(this._foregroundPid, Signals.SIGSTOP);
    }

    /** Resume a stopped process */
    resume(pid: number): boolean {
        return this.signal(pid, Signals.SIGCONT);
    }

    // ----------------------------------------------------------------
    // Wait / list
    // ----------------------------------------------------------------

    /** Resolves when the process exits; rejects if killed by signal */
    wait(pid: number): Promise<number> {
        return this._table.get(pid)?.done ?? Promise.reject(new Error(`no such pid ${pid}`));
    }

    listProcesses(): Array<{ pid: number; name: string }> {
        return [...this._table.values()].map(e => ({ pid: e.pid, name: e.name }));
    }

    get foregroundPid(): number | null {
        return this._foregroundPid;
    }

    // ----------------------------------------------------------------
    // Internal
    // ----------------------------------------------------------------

    private _handleExit(pid: number, code: number): void {
        const entry = this._table.get(pid);
        if (!entry) return;
        this._table.delete(pid);
        if (this._foregroundPid === pid) this._foregroundPid = null;

        if (code < 0) {
            entry._reject(new SignalError(-code));
        } else {
            entry._resolve(code);
        }
    }
}
