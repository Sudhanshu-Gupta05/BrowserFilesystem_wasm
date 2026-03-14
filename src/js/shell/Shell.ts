/**
 * Shell.ts — Command-line interpreter operating on the memfs.
 *
 * Parsing model
 * ─────────────
 * Supports a minimal POSIX-like syntax:
 *   cmd arg1 arg2            — simple command
 *   cmd1 | cmd2              — pipe (stdout of cmd1 → stdin of cmd2)
 *   cmd > file               — stdout redirect to file
 *   cmd >> file              — stdout append to file
 *   cmd1 ; cmd2              — sequential execution
 *   cmd1 && cmd2             — run cmd2 only if cmd1 exits 0
 *   "double quoted strings"  — space-preserving
 *
 * Ctrl+C handling
 * ───────────────
 * The host terminal calls shell.interrupt() when it sees Ctrl+C.
 * This calls processManager.interrupt() which delivers SIGINT to the
 * foreground process.  If the shell itself is executing a builtin it
 * resolves the current command with exit code 130 (128 + SIGINT).
 *
 * For external commands the Worker receives a `signal:SIGINT` message
 * and calls self.close() → ProcessManager._handleExit(pid, -2).
 */

import { BUILTINS, type ShellContext } from './builtins';
import { ProcessManager, SignalError } from '../process/ProcessManager';
import type { WasmFilesystem } from '../wasm-filesystem';

// ----------------------------------------------------------------
// Public types
// ----------------------------------------------------------------

export interface ShellOptions {
    fs:          WasmFilesystem;
    processManager: ProcessManager;
    initialCwd?: string;
    env?:        Record<string, string>;
    onStdout?:   (text: string) => void;
    onStderr?:   (text: string) => void;
    onPrompt?:   (cwd: string) => void;
}

// ----------------------------------------------------------------
// Tokenizer
// ----------------------------------------------------------------

type Token =
    | { kind: 'word';     value: string }
    | { kind: 'pipe' }
    | { kind: 'redir';    append: boolean; file: string }
    | { kind: 'seq' }
    | { kind: 'and' };

function tokenize(line: string): Token[] {
    const tokens: Token[] = [];
    let i = 0;
    const len = line.length;

    while (i < len) {
        // Skip whitespace
        while (i < len && /\s/.test(line[i]!)) i++;
        if (i >= len) break;

        const ch = line[i]!;

        // Pipe |
        if (ch === '|') { tokens.push({ kind: 'pipe' }); i++; continue; }

        // && (must check before single &)
        if (ch === '&' && line[i + 1] === '&') {
            tokens.push({ kind: 'and' });
            i += 2;
            continue;
        }

        // ; sequential
        if (ch === ';') { tokens.push({ kind: 'seq' }); i++; continue; }

        // >> append redirect
        if (ch === '>' && line[i + 1] === '>') {
            i += 2;
            while (i < len && /\s/.test(line[i]!)) i++;
            let file = '';
            while (i < len && !/[\s|;&>]/.test(line[i]!)) file += line[i++]!;
            tokens.push({ kind: 'redir', append: true, file });
            continue;
        }

        // > redirect
        if (ch === '>') {
            i++;
            while (i < len && /\s/.test(line[i]!)) i++;
            let file = '';
            while (i < len && !/[\s|;&>]/.test(line[i]!)) file += line[i++]!;
            tokens.push({ kind: 'redir', append: false, file });
            continue;
        }

        // Quoted string
        if (ch === '"' || ch === "'") {
            const quote = ch;
            i++;
            let value = '';
            while (i < len && line[i] !== quote) {
                if (line[i] === '\\' && quote === '"') {
                    i++;
                    value += line[i] === undefined ? '\\' : line[i]!;
                } else {
                    value += line[i]!;
                }
                i++;
            }
            i++; // closing quote
            tokens.push({ kind: 'word', value });
            continue;
        }

        // Bare word
        let value = '';
        while (i < len && !/[\s|;&>"']/.test(line[i]!)) value += line[i++]!;
        tokens.push({ kind: 'word', value });
    }

    return tokens;
}

// ----------------------------------------------------------------
// A single parsed command segment (between pipes / &&  / ;)
// ----------------------------------------------------------------

interface Cmd {
    argv:        string[];
    redirectOut: { file: string; append: boolean } | null;
}

// ----------------------------------------------------------------
// Shell
// ----------------------------------------------------------------

export class Shell {
    private _cwd:    string;
    private _env:    Record<string, string>;
    private _fs:     WasmFilesystem;
    private _pm:     ProcessManager;
    private _stdout: (text: string) => void;
    private _stderr: (text: string) => void;
    private _onPrompt: (cwd: string) => void;

    // Set to true when Ctrl+C fires during a builtin
    private _interrupted = false;

    constructor(opts: ShellOptions) {
        this._fs      = opts.fs;
        this._pm      = opts.processManager;
        this._cwd     = opts.initialCwd ?? '/';
        this._env     = opts.env ?? { HOME: '/', PATH: '/bin' };
        this._stdout  = opts.onStdout ?? console.log;
        this._stderr  = opts.onStderr ?? console.error;
        this._onPrompt = opts.onPrompt ?? (() => {});
    }

    // ----------------------------------------------------------------
    // Execute a command line string
    // Returns overall exit code.
    // ----------------------------------------------------------------

    async exec(line: string): Promise<number> {
        this._interrupted = false;
        const trimmed = line.trim();
        if (!trimmed || trimmed.startsWith('#')) return 0;

        const tokens = tokenize(trimmed);
        return this._runTokens(tokens);
    }

    // ----------------------------------------------------------------
    // Ctrl+C
    // ----------------------------------------------------------------

    interrupt(): void {
        this._interrupted = true;
        this._pm.interrupt();
    }

    /** Called by the terminal to get the shell prompt string */
    prompt(): string {
        return `${this._cwd} $ `;
    }

    get cwd(): string { return this._cwd; }

    // ----------------------------------------------------------------
    // Internal — token-level execution
    // ----------------------------------------------------------------

    private async _runTokens(tokens: Token[]): Promise<number> {
        // Split on ; and && to get execution groups
        type Group = { cmds: Token[]; connector: 'seq' | 'and' | 'end' };
        const groups: Group[] = [];
        let current: Token[] = [];

        for (const t of tokens) {
            if (t.kind === 'seq' || t.kind === 'and') {
                groups.push({ cmds: current, connector: t.kind });
                current = [];
            } else {
                current.push(t);
            }
        }
        if (current.length) groups.push({ cmds: current, connector: 'end' });

        let lastCode = 0;
        for (const group of groups) {
            if (this._interrupted) { lastCode = 130; break; }
            lastCode = await this._runPipeline(group.cmds);
            // && connector: skip rest if last command failed
            if (group.connector === 'and' && lastCode !== 0) break;
        }
        return lastCode;
    }

    // Split on | and run as a pipeline
    private async _runPipeline(tokens: Token[]): Promise<number> {
        const segments: Cmd[] = [];
        let current: string[] = [];
        let redirectOut: Cmd['redirectOut'] = null;

        for (const t of tokens) {
            if (t.kind === 'word')  { current.push(t.value); continue; }
            if (t.kind === 'redir') { redirectOut = { file: t.file, append: t.append }; continue; }
            if (t.kind === 'pipe') {
                segments.push({ argv: current, redirectOut });
                current = []; redirectOut = null;
            }
        }
        segments.push({ argv: current, redirectOut });

        if (segments.length === 1) {
            return this._runCmd(segments[0]!);
        }

        // True pipeline: chain stdout → next stdin via buffering
        // (simplified: collect each stage into a string buffer)
        let pipeInput = '';
        let code = 0;
        for (let i = 0; i < segments.length; i++) {
            const seg   = segments[i]!;
            const isLast = i === segments.length - 1;
            const collected: string[] = [];

            const segOut = isLast
                ? this._stdout
                : (t: string) => { collected.push(t); };

            // Inject pipe input as $PIPE_INPUT env var (simplified model)
            const savedEnv = { ...this._env };
            this._env['PIPE_INPUT'] = pipeInput;
            code = await this._runCmdWithIO(seg, segOut, this._stderr);
            this._env = savedEnv;
            pipeInput = collected.join('');
        }
        return code;
    }

    private _runCmd(cmd: Cmd): Promise<number> {
        return this._runCmdWithIO(cmd, this._stdout, this._stderr);
    }

    private async _runCmdWithIO(
        cmd: Cmd,
        stdout: (t: string) => void,
        stderr: (t: string) => void,
    ): Promise<number> {
        if (!cmd.argv.length) return 0;

        // Expand environment variables in all args
        const argv = cmd.argv.map(a =>
            a.replace(/\$(\w+)/g, (_, k) => this._env[k as string] ?? ''));

        // Handle stdout redirect
        let actualStdout = stdout;
        if (cmd.redirectOut) {
            const { file, append } = cmd.redirectOut;
            const resolvedFile = this._resolveRedirectPath(file);
            const chunks: string[] = [];
            actualStdout = (t: string) => chunks.push(t);
            const enc = new TextEncoder();
            const _flushRedirect = async (): Promise<void> => {
                const text = chunks.join('');
                if (append) {
                    const exists = await this._fs.exists(resolvedFile);
                    if (exists) {
                        const old = await this._fs.readAll(resolvedFile);
                        const combined = new Uint8Array(old.length + text.length);
                        combined.set(old);
                        combined.set(enc.encode(text), old.length);
                        await this._fs.writeAll(resolvedFile, combined);
                    } else {
                        await this._fs.writeAllString(resolvedFile, text);
                    }
                } else {
                    await this._fs.writeAllString(resolvedFile, text);
                }
            };
            // We'll flush after the command
            const code = await this._dispatch(argv, actualStdout, stderr);
            await _flushRedirect();
            return code;
        }

        return this._dispatch(argv, actualStdout, stderr);
    }

    private async _dispatch(
        argv: string[],
        stdout: (t: string) => void,
        stderr: (t: string) => void,
    ): Promise<number> {
        const name = argv[0];
        if (!name) return 0;

        const ctx: ShellContext = {
            fs:     this._fs,
            cwd:    this._cwd,
            env:    this._env,
            stdout,
            stderr,
            setCwd: (p) => {
                this._cwd = p;
                this._onPrompt(p);
            },
        };

        // Built-in command?
        const builtin = BUILTINS[name];
        if (builtin) {
            try {
                return await builtin(argv.slice(1), ctx);
            } catch (err) {
                if (err instanceof SignalError) return 128 + err.signal;
                stderr(`${name}: ${(err as Error).message}\n`);
                return 1;
            }
        }

        // External command: look up in memfs PATH
        const execPath = await this._resolveExec(name);
        if (!execPath) {
            stderr(`${name}: command not found\n`);
            return 127;
        }

        try {
            const { done } = await this._pm.spawn({
                name:     name,
                execPath,
                argv:     argv.slice(1),
                env:      { ...this._env },
                cwd:      this._cwd,
                onStdout: stdout,
                onStderr: stderr,
            });
            return await done;
        } catch (err) {
            if (err instanceof SignalError) return 128 + err.signal;
            stderr(`${name}: ${(err as Error).message}\n`);
            return 1;
        }
    }

    private _resolveRedirectPath(file: string): string {
        if (file.startsWith('/')) return file;
        const parts = [...this._cwd.split('/').filter(Boolean), ...file.split('/').filter(Boolean)];
        const out: string[] = [];
        for (const p of parts) {
            if (p === '.')  continue;
            if (p === '..') { out.pop(); continue; }
            out.push(p);
        }
        return '/' + out.join('/');
    }

    private async _resolveExec(name: string): Promise<string | null> {
        // Already an absolute or relative path
        if (name.includes('/')) {
            const path = name.startsWith('/') ? name : this._cwd + '/' + name;
            return await this._fs.exists(path) ? path : null;
        }
        // Search PATH
        const searchDirs = (this._env['PATH'] ?? '/bin').split(':');
        for (const dir of searchDirs) {
            const candidate = dir + '/' + name;
            if (await this._fs.exists(candidate)) return candidate;
        }
        return null;
    }
}
