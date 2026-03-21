# wasm_filesystem

A self-contained WebAssembly filesystem module with a two-thread architecture, POSIX-like shell builtins, an in-browser dev server, and an npm-like package manager.

App is hosted at URL : https://main.d11fcdhsmi0g5f.amplifyapp.com

---

## Architecture

The module uses a **Mantle Queue / Core Queue** two-thread design.

```
━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━
  MANTLE QUEUE  (JS main thread)           queue/MantleQueue.ts
━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━
  ┌───────────────────────────────────────────────────────┐
  │  WasmFilesystem  — public async API facade            │
  │    mkdir / mkdirP / open / read / write / watch …     │
  │                                                       │
  │  mantleInvoke(fn)  — queueMicrotask scheduler         │
  │    queueMicrotask-based main-thread scheduler          │
  │                                                       │
  │  onTaskStatus observer (optional)                     │
  │    receives INSERT → START → FINISH/FAIL events       │
  │    from the Core Queue for every operation            │
  └───────────────────┬───────────────────────────────────┘
                      │  CoreQueueRequest { id, taskId, args, priority? }
                      │  postMessage (Transferable for write/readAll)
━━━━━━━━━━━━━━━━━━━━━━│━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━
  CORE QUEUE    (Web Worker / dedicated thread)  queue/CoreQueue.ts
━━━━━━━━━━━━━━━━━━━━━━│━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━
                      ▼
  ┌───────────────────────────────────────────────────────┐
  │  CoreQueue  — serialised FIFO task executor           │
  │    analogous to _core_q / ps_scheduler                │
  │                                                       │
  │  Lifecycle events posted back to Mantle:              │
  │    TaskLifecycle.Inserted  (INSERT)                   │
  │    TaskLifecycle.Started   (START)                    │
  │    TaskLifecycle.Finished  (FINISH) ← carries result  │
  │    TaskLifecycle.Failed    (FAIL)   ← carries error   │
  │                                                       │
  │  CoreTaskId enum — typed op identifiers               │
  │    Mkdir · MkdirP · Open · Read · Write · Watch …     │
  │    analogous to core_task_id in task_identifiers.hpp  │
  └───────────────────┬───────────────────────────────────┘
                      │  embind calls
  WASM / C++ pthread  ▼
  ┌───────────────────────────────────────────────────────┐
  │  C++ FileSystem  (PROXY_TO_PTHREAD)                   │
  │    MemoryPool — slab allocator, 4 KB blocks           │
  │    BlockBuffer — chained pool blocks                  │
  │    Mutex-protected, thread-safe                       │
  └───────────────────────────────────────────────────────┘

━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━
  Supporting layers
━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━

  ProcessTable (C++) — POSIX-like signal model
    spawn / wait / reap · SIGINT · SIGTERM · SIGSTOP / CONT

  DevServer — Vite-compatible in-browser dev server
    Service Worker intercepts fetch → reads from memfs
    HMR via BroadcastChannel "wfs-hmr"

  PackageManager — npm-like package installer
    Fetches ESM bundles from esm.sh CDN
    Writes to /node_modules/<pkg>/index.js

  context.ts — thread context assertions (dev mode)
    assertCoreContext()   — throws in DEV if called from main thread
    assertMantleContext() — throws in DEV if called from Worker thread
```

### Queue layer summary

| Concept | Implementation |
|---|---|
| Core Queue executor | `CoreQueue` — Web Worker thread |
| Core thread context | `assertCoreContext()` — throws in DEV if on main thread |
| Submit work to Core | `WasmFilesystem._core(CoreTaskId, args)` |
| Main-thread scheduler | `MantleQueue.mantleInvoke(fn)` via `queueMicrotask` |
| Mantle thread context | `assertMantleContext()` — throws in DEV if in Worker |
| Task lifecycle events | `CoreTaskStatus` — Inserted / Started / Finished / Failed |
| Typed op identifiers | `CoreTaskId` enum |


---

## Prerequisites

| Tool | Version | Required for |
|------|---------|-------------|
| Node.js | 18+ | Always |
| npm | 9+ | Always |
| CMake | 3.20+ | WASM build only |
| Emscripten (`emcc`) | 3.1+ | WASM build only |
| GTest | any | C++ tests only |

---

## Running in the Browser

### Option A — JS memfs demo (no WASM build needed)

This path runs the full Shell, builtins, ProcessManager, and DevServer using a pure-JS in-memory filesystem. No `emcc` required.

**Step 1 — Clone / navigate to the project:**
**Step 2 — Start the dev server:**
```bash
bash run.sh
```

**Step 3 — Open in Chrome:**
```
http://localhost:5173
```

That's it. The terminal is live.

---

### Option B — Full WASM build

This path compiles the C++ `FileSystem` and `ProcessTable` to a real `.wasm` binary and connects it to the JS layer.

**Step 1 — Install Emscripten (one-time setup):**
```bash
git clone https://github.com/emscripten-core/emsdk.git ~/emsdk
cd ~/emsdk
./emsdk install latest
./emsdk activate latest
source ~/emsdk/emsdk_env.sh   # adds emcc to PATH
```

To verify:
```bash
emcc --version
```

**Step 2 — Build and serve:**
bash run.sh --wasm
```

**Step 3 — Open in Chrome:**
```
http://localhost:5173
```

---

### run.sh options

```
bash run.sh              # JS demo on port 5173
bash run.sh --wasm       # build C++ WASM first, then serve
bash run.sh --port 8080  # use a custom port
bash run.sh --help       # show usage
```

What `run.sh` does in order:

1. `npm install` — installs JS dependencies (skipped if `node_modules` already exists)
2. `bash scripts/build.sh release` — compiles C++ → WASM via `emcmake` + `cmake` (only with `--wasm`)
3. `tsc --noEmit` — type-checks all TypeScript; exits on error
4. `npx vite --port <PORT>` — starts the dev server with the required security headers

---

## npm Scripts

```bash
npm run dev            # start dev server (same as bash run.sh)
npm run type-check     # TypeScript check only
npm run build          # full build: C++ WASM + TypeScript → dist/
npm run build:wasm     # C++ WASM build only (needs emcc)
npm run build:ts       # TypeScript build only → dist/
npm run clean          # remove dist/ and build/
```

---

## Running C++ Tests

Tests use GoogleTest and run natively (no browser, no WASM).

**Step 1 — Install GTest (one-time):**
```bash
# macOS
brew install googletest

# Ubuntu / Debian
sudo apt install libgtest-dev
```

**Step 2 — Configure and build:**
```bash
cmake -B build/native -DBUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/native -- -j$(nproc)
```

**Step 3 — Run all tests:**
```bash
ctest --test-dir build/native --output-on-failure
```

Expected output:
```
[==========] 56 tests from 4 test suites ran.
[  PASSED  ] 56 tests.
```

Test suites:

| Suite | Tests | Covers |
|-------|-------|--------|
| `MemoryPool` | 9 | slab allocator alloc/free/expand |
| `BlockBuffer` | 6 | chained blocks, read/write/resize |
| `FsTest` | 32 | all filesystem operations |
| `ProcTest` | 15 | ProcessTable, signals, SIGCHLD |

---

## Project Structure

```
wasm_filesystem/
├── run.sh                        # start the browser demo
├── CMakeLists.txt                # C++ build (native tests + WASM target)
├── tsconfig.json
├── vite.config.ts
├── package.json
│
├── demo/                         # browser terminal demo
│   ├── index.html                # terminal UI
│   ├── main.ts                   # wires Shell + MockWasmFilesystem to the DOM
│   └── mock-wasm-fs.ts           # pure-JS drop-in for the WASM module
│
├── src/
│   ├── cpp/
│   │   ├── filesystem/
│   │   │   ├── ErrorCode.hpp     # typed error codes
│   │   │   ├── MemoryPool.hpp    # slab allocator + BlockBuffer
│   │   │   ├── FileEntry.hpp     # file/dir node types
│   │   │   ├── FileSystem.hpp
│   │   │   └── FileSystem.cpp
│   │   ├── process/
│   │   │   ├── Signal.hpp        # POSIX signal enum (lowercase, avoids macro collision)
│   │   │   ├── ProcessTable.hpp
│   │   │   └── ProcessTable.cpp
│   │   └── bindings/
│   │       ├── bindings.cpp      # Emscripten embind for FileSystem
│   │       └── process_bindings.cpp
│   │
│   ├── js/
│   │   ├── wasm-filesystem.ts    # public async API (Mantle facade)
│   │   ├── queue/                # Mantle / Core queue layer
│   │   │   ├── CoreTaskId.ts     # typed op enum (analogous to core_task_id)
│   │   │   ├── TaskStatus.ts     # INSERT/START/FINISH/FAIL lifecycle types
│   │   │   ├── CoreQueue.ts      # Core Queue — Worker-side serialised executor
│   │   │   ├── MantleQueue.ts    # Mantle Queue — main-thread scheduler & router
│   │   │   └── context.ts        # assertCoreContext / assertMantleContext
│   │   ├── types/
│   │   │   ├── filesystem.ts     # TypeScript mirrors of C++ types
│   │   │   └── errors.ts         # typed error classes
│   │   ├── worker/
│   │   │   └── filesystem.worker.ts  # Core thread — owns WASM, drives CoreQueue
│   │   ├── shell/
│   │   │   ├── Shell.ts          # tokeniser, pipes, redirects, &&, ;
│   │   │   └── builtins.ts       # echo, cat, ls, cd, mkdir, rm, cp, mv, touch
│   │   ├── process/
│   │   │   └── ProcessManager.ts # spawn workers, SIGINT, wait/reap
│   │   ├── devserver/
│   │   │   └── DevServer.ts      # Service Worker + HMR
│   │   └── package/
│   │       └── PackageManager.ts # esm.sh-based npm install
│   │
│   └── service-worker/
│       └── sw.ts                 # intercepts fetch, serves files from memfs
│
├── scripts/
│   └── build.sh                  # emcmake + cmake wrapper
│
└── tests/
    ├── test_memory_pool.cpp
    ├── test_filesystem.cpp
    └── test_process_table.cpp
```

---

## Browser Requirements

SharedArrayBuffer (needed for the two-thread WASM design) requires two HTTP headers. The Vite dev server sets these automatically:

```
Cross-Origin-Opener-Policy:   same-origin
Cross-Origin-Embedder-Policy: require-corp
```

Chrome 92+, Firefox 79+, and Safari 15.2+ all support SharedArrayBuffer when these headers are present.
