/**
 * main.ts — Browser terminal demo for wasm_filesystem.
 *
 * Tries to load the real C++ WASM module first (/wasm/wasm_filesystem.js).
 * Falls back to MockWasmFilesystem (pure JS in-memory) if the binary is
 * not present, so the demo works with or without a compiled .wasm binary.
 */

import { MockWasmFilesystem } from './mock-wasm-fs';
import { WasmFilesystem }     from '../src/js/wasm-filesystem';
// ?worker tells Vite to bundle filesystem.worker.ts as a proper worker chunk.
// This must be done from within Vite's root (demo/) — files outside root are
// not processed by Vite's worker transform when referenced via new URL().
import FsWorker from '../src/js/worker/filesystem.worker.ts?worker';
import { Shell }              from '../src/js/shell/Shell';
import { ProcessManager }     from '../src/js/process/ProcessManager';

// ----------------------------------------------------------------
// UI elements
// ----------------------------------------------------------------

const terminal    = document.getElementById('terminal')    as HTMLDivElement;
const promptLabel = document.getElementById('prompt-label') as HTMLSpanElement;
const cmdInput    = document.getElementById('cmd-input')   as HTMLInputElement;
const statusBar   = document.getElementById('status-bar')  as HTMLDivElement;

// ----------------------------------------------------------------
// Output helpers
// ----------------------------------------------------------------

function appendLines(text: string, cls: string): void {
    const parts = text.split('\n');
    for (let i = 0; i < parts.length; i++) {
        const part = parts[i]!;
        if (i === parts.length - 1 && part === '') continue;
        const el = document.createElement('div');
        el.className = 'line ' + cls;
        el.textContent = part;
        terminal.appendChild(el);
    }
    terminal.scrollTop = terminal.scrollHeight;
}

function printInfo(text: string)  { appendLines(text, 'info');   }
function printOut(text: string)   { appendLines(text, 'stdout'); }
function printErr(text: string)   { appendLines(text, 'stderr'); }
function printBlank()             { printOut(''); }

// ----------------------------------------------------------------
// Prompt / status
// ----------------------------------------------------------------

function setPrompt(cwd: string): void {
    promptLabel.textContent = `${cwd} $ `;
}

// ----------------------------------------------------------------
// Command history
// ----------------------------------------------------------------

const history: string[] = [];
let histIdx = -1;

// ----------------------------------------------------------------
// Module-level shell/pm — assigned in boot() once fs is ready
// ----------------------------------------------------------------

let shell!: Shell;
let running = false;

// ----------------------------------------------------------------
// Populate demo filesystem
// ----------------------------------------------------------------

async function populateDemoFs(fs: WasmFilesystem): Promise<void> {
    await fs.mkdirP('/home/user/project/src');
    await fs.mkdirP('/home/user/project/public');
    await fs.mkdirP('/bin');
    await fs.mkdirP('/tmp');

    await fs.writeAllString('/home/user/README.md', [
        '# wasm_filesystem — Browser Terminal',
        '',
        'This terminal runs entirely in your browser.',
        'The filesystem is an in-memory store (memfs) backed by JS Uint8Arrays.',
        'In production it is backed by a C++ MemoryPool inside a WebAssembly module.',
        '',
        '## Architecture',
        '  ┌───────────────┐  BroadcastChannel   ┌──────────────┐',
        '  │  sw.ts (SW)   │ ──── fetch req ───▶ │  DevServer   │',
        '  │  intercepts   │ ◀─── fetch reply ── │  (main thrd) │',
        '  └───────────────┘                     └──────┬───────┘',
        '                                               │ reads',
        '                                        ┌──────▼───────┐',
        '                                        │  C++ memfs   │',
        '                                        │  WASM Worker │',
        '                                        └──────────────┘',
        '',
        '## Quick start',
        '  ls -la              # list files',
        '  cat README.md       # read this file',
        '  echo "hi" > /tmp/x  # redirect to file',
        '  cat /tmp/x          # read it back',
        '  mkdir -p a/b/c      # nested dirs',
    ].join('\n') + '\n');

    await fs.writeAllString('/home/user/project/package.json', JSON.stringify({
        name:    'my-wasm-app',
        version: '1.0.0',
        type:    'module',
        scripts: { dev: 'vite', build: 'vite build' },
        dependencies:    { 'wasm_filesystem': '^1.0.0' },
        devDependencies: { vite: '^5.2.0', typescript: '^5.9.3' },
    }, null, 2) + '\n');

    await fs.writeAllString('/home/user/project/src/main.ts', [
        "import { WasmFilesystem } from 'wasm_filesystem';",
        '',
        "const fs = await WasmFilesystem.create({",
        "    jsUrl:   '/wasm/wasm_filesystem.js',",
        "    wasmUrl: '/wasm/wasm_filesystem.wasm',",
        '});',
        '',
        "await fs.mkdirP('/project/src');",
        "await fs.writeAllString('/project/src/index.ts', 'console.log(\"hello world\");');",
        '',
        "const data = await fs.readAll('/project/src/index.ts');",
        'console.log(new TextDecoder().decode(data));',
    ].join('\n') + '\n');

    await fs.writeAllString('/home/user/project/public/index.html', [
        '<!doctype html>',
        '<html lang="en">',
        '<head>',
        '  <meta charset="UTF-8" />',
        '  <title>My WASM App</title>',
        '</head>',
        '<body>',
        '  <script type="module" src="/src/main.ts"></script>',
        '</body>',
        '</html>',
    ].join('\n') + '\n');

    await fs.writeAllString('/home/user/project/vite.config.ts', [
        "import { defineConfig } from 'vite';",
        '',
        'export default defineConfig({',
        '    server: {',
        '        headers: {',
        "            'Cross-Origin-Opener-Policy':   'same-origin',",
        "            'Cross-Origin-Embedder-Policy': 'require-corp',",
        '        },',
        '    },',
        '});',
    ].join('\n') + '\n');
}

// ----------------------------------------------------------------
// Status bar
// ----------------------------------------------------------------

async function refreshStatus(fs: WasmFilesystem, wasmMode: boolean): Promise<void> {
    const d = await fs.diagnostics();
    statusBar.textContent =
        `handles: ${d.openHandles}  watchers: ${d.watchCount}  ` +
        (wasmMode ? '[C++ WASM — real binary]' : '[JS memfs — no WASM binary needed for this demo]');
}

// ----------------------------------------------------------------
// Run a command line
// ----------------------------------------------------------------

async function runLine(line: string, fs: WasmFilesystem, wasmMode: boolean): Promise<void> {
    const trimmed = line.trim();

    appendLines(`${shell.cwd} $ ${line}`, 'prompt');

    if (!trimmed) { setPrompt(shell.cwd); return; }

    if (trimmed === 'help') {
        printInfo('Built-in commands:');
        printOut('  echo [-n] [args]   print text (supports $VAR expansion)');
        printOut('  cat  <file...>     display file contents');
        printOut('  ls   [-la] [path]  list directory');
        printOut('  pwd                print working directory');
        printOut('  cd   <dir>         change directory');
        printOut('  mkdir [-p] <dir>   make directory');
        printOut('  rm   [-r] <path>   remove file or directory');
        printOut('  cp   <src> <dst>   copy file');
        printOut('  mv   <src> <dst>   move / rename');
        printOut('  touch <file...>    create empty file');
        printBlank();
        printInfo('Demo commands:');
        printOut('  help               this message');
        printOut('  clear              clear the terminal');
        printOut('  arch               show architecture diagram');
        printBlank();
        printInfo('Shell features:');
        printOut('  cmd1 | cmd2        pipe stdout to next command');
        printOut('  cmd > file         redirect stdout to file (overwrite)');
        printOut('  cmd >> file        redirect stdout to file (append)');
        printOut('  cmd1 ; cmd2        run sequentially');
        printOut('  cmd1 && cmd2       run cmd2 only if cmd1 succeeds');
        printOut('  "quoted strings"   preserve spaces');
        printOut("  '$VAR'             environment variable expansion");
        printBlank();
        printOut('  Ctrl+C             interrupt running command');
        setPrompt(shell.cwd);
        return;
    }

    if (trimmed === 'clear') {
        terminal.innerHTML = '';
        setPrompt(shell.cwd);
        return;
    }

    if (trimmed === 'arch') {
        printInfo('wasm_filesystem — Two-thread architecture');
        printBlank();
        printOut('  Main thread (JS)');
        printOut('  ┌─────────────────────────────────────────────┐');
        printOut('  │  WasmFilesystem (async API)                 │');
        printOut('  │    mkdir / open / read / write / watch …    │');
        printOut('  └─────────────────────┬───────────────────────┘');
        printOut('                        │  postMessage (Transferable)');
        printOut('  Worker thread         ▼');
        printOut('  ┌─────────────────────────────────────────────┐');
        printOut('  │  filesystem.worker.ts                       │');
        printOut('  │    owns WASM module instance                │');
        printOut('  │    serialises all C++ calls                 │');
        printOut('  └─────────────────────┬───────────────────────┘');
        printOut('                        │  embind calls');
        printOut('  WASM / C++ pthread    ▼');
        printOut('  ┌─────────────────────────────────────────────┐');
        printOut('  │  C++ FileSystem  (PROXY_TO_PTHREAD)         │');
        printOut('  │    MemoryPool — slab allocator, 4 KB blocks │');
        printOut('  │    BlockBuffer — chained pool blocks        │');
        printOut('  │    Mutex-protected, thread-safe             │');
        printOut('  └─────────────────────────────────────────────┘');
        printBlank();
        printOut('  ProcessTable (C++) — POSIX-like signal model');
        printOut('    spawn / wait / reap · SIGINT · SIGTERM · SIGSTOP / CONT');
        printBlank();
        printOut('  DevServer  — Vite-compatible in-browser dev server');
        printOut('    Service Worker intercepts fetch → reads from memfs');
        printOut('    HMR via BroadcastChannel "wfs-hmr"');
        printBlank();
        printOut('  PackageManager — npm-like package installer');
        printOut('    Fetches ESM bundles from esm.sh CDN');
        printOut('    Writes to /node_modules/<pkg>/index.js');
        setPrompt(shell.cwd);
        return;
    }

    history.push(line);
    histIdx = -1;

    running = true;
    cmdInput.disabled = true;
    try {
        await shell.exec(line);
    } catch (err) {
        printErr(`Error: ${(err as Error).message}`);
    } finally {
        running = false;
        cmdInput.disabled = false;
        cmdInput.focus();
        setPrompt(shell.cwd);
        await refreshStatus(fs, wasmMode);
    }
}

// ----------------------------------------------------------------
// Tab completion
// ----------------------------------------------------------------

async function tabComplete(fs: WasmFilesystem): Promise<void> {
    const val    = cmdInput.value;
    const parts  = val.split(/\s+/);
    const last   = parts[parts.length - 1] ?? '';
    if (!last) return;

    const slash  = last.lastIndexOf('/');
    const dir    = slash >= 0 ? last.slice(0, slash) || '/' : shell.cwd;
    const prefix = slash >= 0 ? last.slice(slash + 1) : last;

    try {
        const entries = await fs.readdir(dir.startsWith('/') ? dir : shell.cwd + '/' + dir);
        const matches = entries.filter((e) => e.name.startsWith(prefix));
        if (matches.length === 1) {
            const match = matches[0]!;
            const completion = (slash >= 0 ? last.slice(0, slash + 1) : '') +
                               match.name + (match.isDirectory ? '/' : '');
            parts[parts.length - 1] = completion;
            cmdInput.value = parts.join(' ');
        } else if (matches.length > 1) {
            appendLines(matches.map((e) => e.name + (e.isDirectory ? '/' : '')).join('  '), 'info');
        }
    } catch { /* ignore */ }
}

// ----------------------------------------------------------------
// Boot
// ----------------------------------------------------------------

async function boot(): Promise<void> {
    // 1. Resolve filesystem — real WASM or JS mock fallback
    let fs: WasmFilesystem;
    let wasmMode: boolean;

    statusBar.textContent = 'Loading WASM module…';

    // SharedArrayBuffer requires COOP + COEP headers. Detect early so the
    // error message is actionable rather than a cryptic WASM instantiation failure.
    const sabAvailable = typeof SharedArrayBuffer !== 'undefined';
    if (!sabAvailable) {
        printErr('⚠ SharedArrayBuffer unavailable — COOP/COEP headers may not be set.');
        printErr('  Falling back to JS mock mode.');
    }

    try {
        if (!sabAvailable) throw new Error('SharedArrayBuffer not available');

        // Probe the WASM file is reachable before handing off to the Worker
        const probe = await fetch('/wasm/wasm_filesystem.wasm', { method: 'HEAD' });
        if (!probe.ok) throw new Error(`WASM binary not found (HTTP ${probe.status})`);

        fs = await WasmFilesystem.create({
            worker:  new FsWorker(),
            jsUrl:   '/wasm/wasm_filesystem.js',
            wasmUrl: '/wasm/wasm_filesystem.wasm',
        });
        wasmMode = true;
        printInfo('● C++ WASM module loaded');
    } catch (err) {
        console.error('[wasm_filesystem] WASM load failed:', err);
        printErr(`⚠ WASM load failed: ${(err as Error).message}`);
        fs = new MockWasmFilesystem() as unknown as WasmFilesystem;
        wasmMode = false;
        printInfo('● JS memfs (no WASM binary — mock mode)');
    }

    // 2. Wire Shell + ProcessManager to the resolved fs
    const pm = new ProcessManager(fs);
    shell = new Shell({
        fs,
        processManager: pm,
        initialCwd:  '/home/user',
        env:         { HOME: '/home/user', PATH: '/bin', USER: 'user', TERM: 'xterm-256color' },
        onStdout:    (t) => appendLines(t, 'stdout'),
        onStderr:    (t) => appendLines(t, 'stderr'),
        onPrompt:    (cwd) => setPrompt(cwd),
    });

    // 3. Input handling (registered once shell is live)
    cmdInput.addEventListener('keydown', (e: KeyboardEvent) => {
        if (e.ctrlKey && e.key === 'c') {
            e.preventDefault();
            if (running) { shell.interrupt(); appendLines('^C', 'stderr'); }
            return;
        }
        if (e.key === 'ArrowUp') {
            e.preventDefault();
            if (histIdx < history.length - 1) {
                histIdx++;
                cmdInput.value = history[history.length - 1 - histIdx] ?? '';
            }
            return;
        }
        if (e.key === 'ArrowDown') {
            e.preventDefault();
            if (histIdx > 0) {
                histIdx--;
                cmdInput.value = history[history.length - 1 - histIdx] ?? '';
            } else {
                histIdx = -1;
                cmdInput.value = '';
            }
            return;
        }
        if (e.key === 'Tab') {
            e.preventDefault();
            void tabComplete(fs);
            return;
        }
        if (e.key === 'Enter') {
            e.preventDefault();
            if (running) return;
            const line = cmdInput.value;
            cmdInput.value = '';
            histIdx = -1;
            void runLine(line, fs, wasmMode);
        }
    });

    // 4. Populate demo files
    await populateDemoFs(fs);

    // 5. Welcome banner
    printInfo('╔══════════════════════════════════════════════════╗');
    printInfo('║        wasm_filesystem — Browser Terminal        ║');
    printInfo('╠══════════════════════════════════════════════════╣');
    printInfo('║  In-memory filesystem  •  POSIX shell builtins  ║');
    printInfo('║  Pipes  •  Redirects  •  Ctrl+C  •  Tab-complete║');
    printInfo('╚══════════════════════════════════════════════════╝');
    printBlank();
    printOut('  Type "help" for commands   •   "arch" for architecture');
    printOut('  Demo project pre-loaded at /home/user/project/');
    printBlank();
    printOut('  Quick tour:');
    printOut('    ls -la');
    printOut('    cat README.md');
    printOut('    ls -l project/');
    printOut('    cat project/package.json');
    printOut('    echo "Hello, memfs!" > /tmp/greet.txt && cat /tmp/greet.txt');
    printBlank();

    setPrompt(shell.cwd);
    await refreshStatus(fs, wasmMode);
    cmdInput.focus();
}

void boot();
