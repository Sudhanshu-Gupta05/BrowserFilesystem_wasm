/**
 * builtins.ts — All shell built-in commands.
 *
 * Each builtin is a pure async function:
 *   (argv: string[], ctx: ShellContext) => Promise<number>   (returns exit code)
 *
 * Interaction with memfs
 * ──────────────────────
 * Builtins receive `ctx.fs` (a WasmFilesystem) and perform operations
 * directly — no Worker round-trip overhead for simple path operations.
 *
 * echo / cat model
 * ────────────────
 * `echo` writes its args to ctx.stdout as a string.
 * `cat` opens each path via ctx.fs.readAll() and writes bytes decoded
 * as UTF-8 to ctx.stdout, exactly like the POSIX command.
 */

import type { WasmFilesystem } from '../wasm-filesystem';

// ----------------------------------------------------------------
// Context passed to every builtin
// ----------------------------------------------------------------

export interface ShellContext {
    fs:      WasmFilesystem;
    cwd:     string;            // mutable — `cd` updates this
    env:     Record<string, string>;
    stdout:  (line: string) => void;
    stderr:  (line: string) => void;
    setCwd:  (path: string) => void;
}

export type Builtin = (argv: string[], ctx: ShellContext) => Promise<number>;

const decoder = new TextDecoder();

// ----------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------

function resolvePath(ctx: ShellContext, p: string): string {
    if (p.startsWith('/')) return normalizePath(p);
    return normalizePath(ctx.cwd + '/' + p);
}

function normalizePath(p: string): string {
    const parts = p.split('/').filter(Boolean);
    const out: string[] = [];
    for (const seg of parts) {
        if (seg === '.')  continue;
        if (seg === '..') { out.pop(); continue; }
        out.push(seg);
    }
    return '/' + out.join('/');
}

// ----------------------------------------------------------------
// echo
// ----------------------------------------------------------------

export const echo: Builtin = async (argv, ctx) => {
    // Handle -n flag (no trailing newline)
    let newline = true;
    const args = [...argv];
    if (args[0] === '-n') { newline = false; args.shift(); }

    // Expand $VAR references from ctx.env
    const text = args.map(a => a.replace(/\$(\w+)/g, (_, k) => ctx.env[k] ?? '')).join(' ');
    ctx.stdout(newline ? text + '\n' : text);
    return 0;
};

// ----------------------------------------------------------------
// cat
// ----------------------------------------------------------------

export const cat: Builtin = async (argv, ctx) => {
    if (argv.length === 0) {
        ctx.stderr('cat: no files specified\n');
        return 1;
    }
    let code = 0;
    for (const arg of argv) {
        const path = resolvePath(ctx, arg);
        try {
            const bytes = await ctx.fs.readAll(path);
            ctx.stdout(decoder.decode(bytes));
        } catch (err: unknown) {
            ctx.stderr(`cat: ${path}: ${(err as Error).message}\n`);
            code = 1;
        }
    }
    return code;
};

// ----------------------------------------------------------------
// ls
// ----------------------------------------------------------------

export const ls: Builtin = async (argv, ctx) => {
    const flags = argv.filter(a => a.startsWith('-'));
    const paths = argv.filter(a => !a.startsWith('-'));
    const targets = paths.length ? paths : [ctx.cwd];
    const longFormat = flags.some(f => f.includes('l'));
    const showHidden = flags.some(f => f.includes('a'));

    let code = 0;
    for (const target of targets) {
        const path = resolvePath(ctx, target);
        try {
            const stat = await ctx.fs.stat(path);
            if (!stat.isDirectory) {
                ctx.stdout(_formatEntry(stat.name, false, stat.size, stat.mtimeSec, longFormat));
                continue;
            }
            const entries = await ctx.fs.readdir(path);
            if (targets.length > 1) ctx.stdout(`${path}:\n`);
            const sorted = entries
                .filter(e => showHidden || !e.name.startsWith('.'))
                .sort((a, b) => a.name.localeCompare(b.name));
            for (const e of sorted) {
                ctx.stdout(_formatEntry(e.name, e.isDirectory, e.size, 0, longFormat));
            }
        } catch (err: unknown) {
            ctx.stderr(`ls: ${path}: ${(err as Error).message}\n`);
            code = 1;
        }
    }
    return code;
};

function _formatEntry(name: string, isDir: boolean, size: number, mtime: number, long: boolean): string {
    if (!long) return (isDir ? name + '/' : name) + '\n';
    const type  = isDir ? 'd' : '-';
    const perms = isDir ? 'rwxr-xr-x' : 'rw-r--r--';
    const date  = mtime ? new Date(mtime * 1000).toISOString().slice(0, 16).replace('T', ' ') : '-';
    const sizeStr = size.toString().padStart(8);
    return `${type}${perms}  1 user  group ${sizeStr} ${date}  ${name}${isDir ? '/' : ''}\n`;
}

// ----------------------------------------------------------------
// pwd
// ----------------------------------------------------------------

export const pwd: Builtin = async (_argv, ctx) => {
    ctx.stdout(ctx.cwd + '\n');
    return 0;
};

// ----------------------------------------------------------------
// cd
// ----------------------------------------------------------------

export const cd: Builtin = async (argv, ctx) => {
    const target = argv[0] ?? ctx.env['HOME'] ?? '/';
    const path   = resolvePath(ctx, target);
    try {
        const stat = await ctx.fs.stat(path);
        if (!stat.isDirectory) {
            ctx.stderr(`cd: ${path}: not a directory\n`);
            return 1;
        }
        ctx.setCwd(path);
        return 0;
    } catch (err: unknown) {
        ctx.stderr(`cd: ${path}: ${(err as Error).message}\n`);
        return 1;
    }
};

// ----------------------------------------------------------------
// mkdir
// ----------------------------------------------------------------

export const mkdir: Builtin = async (argv, ctx) => {
    if (!argv.length) { ctx.stderr('mkdir: missing operand\n'); return 1; }
    const flags = argv.filter(a => a.startsWith('-'));
    const paths = argv.filter(a => !a.startsWith('-'));
    const parents = flags.some(f => f.includes('p'));
    let code = 0;
    for (const p of paths) {
        const path = resolvePath(ctx, p);
        try {
            parents ? await ctx.fs.mkdirP(path) : await ctx.fs.mkdir(path);
        } catch (err: unknown) {
            ctx.stderr(`mkdir: ${path}: ${(err as Error).message}\n`);
            code = 1;
        }
    }
    return code;
};

// ----------------------------------------------------------------
// rm
// ----------------------------------------------------------------

export const rm: Builtin = async (argv, ctx) => {
    if (!argv.length) { ctx.stderr('rm: missing operand\n'); return 1; }
    const flags = argv.filter(a => a.startsWith('-'));
    const paths = argv.filter(a => !a.startsWith('-'));
    const recursive = flags.some(f => f.includes('r') || f.includes('R'));
    let code = 0;
    for (const p of paths) {
        const path = resolvePath(ctx, p);
        try {
            const stat = await ctx.fs.stat(path);
            if (stat.isDirectory) {
                if (!recursive) {
                    ctx.stderr(`rm: ${path}: is a directory (use -r)\n`);
                    code = 1;
                    continue;
                }
                await _rmRecursive(ctx.fs, path);
            } else {
                await ctx.fs.unlink(path);
            }
        } catch (err: unknown) {
            ctx.stderr(`rm: ${path}: ${(err as Error).message}\n`);
            code = 1;
        }
    }
    return code;
};

async function _rmRecursive(fs: WasmFilesystem, path: string): Promise<void> {
    const entries = await fs.readdir(path);
    for (const e of entries) {
        const child = path === '/' ? '/' + e.name : path + '/' + e.name;
        if (e.isDirectory) await _rmRecursive(fs, child);
        else await fs.unlink(child);
    }
    await fs.rmdir(path);
}

// ----------------------------------------------------------------
// cp
// ----------------------------------------------------------------

export const cp: Builtin = async (argv, ctx) => {
    if (argv.length < 2) { ctx.stderr('cp: missing destination operand\n'); return 1; }
    const src  = resolvePath(ctx, argv[argv.length - 2]!);
    const dest = resolvePath(ctx, argv[argv.length - 1]!);
    try {
        const data = await ctx.fs.readAll(src);
        await ctx.fs.writeAll(dest, data);
        return 0;
    } catch (err: unknown) {
        ctx.stderr(`cp: ${(err as Error).message}\n`);
        return 1;
    }
};

// ----------------------------------------------------------------
// mv
// ----------------------------------------------------------------

export const mv: Builtin = async (argv, ctx) => {
    if (argv.length < 2) { ctx.stderr('mv: missing operand\n'); return 1; }
    const src  = resolvePath(ctx, argv[0]!);
    const dest = resolvePath(ctx, argv[1]!);
    try {
        await ctx.fs.rename(src, dest);
        return 0;
    } catch (err: unknown) {
        ctx.stderr(`mv: ${(err as Error).message}\n`);
        return 1;
    }
};

// ----------------------------------------------------------------
// touch
// ----------------------------------------------------------------

export const touch: Builtin = async (argv, ctx) => {
    for (const p of argv) {
        const path = resolvePath(ctx, p);
        try {
            const exists = await ctx.fs.exists(path);
            if (!exists) await ctx.fs.writeAllString(path, '');
        } catch (err: unknown) {
            ctx.stderr(`touch: ${path}: ${(err as Error).message}\n`);
        }
    }
    return 0;
};

// ----------------------------------------------------------------
// Built-in registry
// ----------------------------------------------------------------

export const BUILTINS: Record<string, Builtin> = {
    echo,
    cat,
    ls,
    pwd,
    cd,
    mkdir,
    rm,
    cp,
    mv,
    touch,
};
