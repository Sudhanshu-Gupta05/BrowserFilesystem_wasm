/**
 * DevServer.ts — Vite-compatible in-browser dev server.
 *
 * Architecture
 * ────────────
 *   ┌─────────────┐    BroadcastChannel    ┌──────────────┐
 *   │  sw.ts      │ ──── 'fetch' req ────▶ │  DevServer   │
 *   │ (SW thread) │ ◀─── 'fetch_reply' ─── │  (main thrd) │
 *   └─────────────┘                        └──────┬───────┘
 *                                                 │ reads
 *                                          ┌──────▼───────┐
 *                                          │  WasmFilesys │
 *                                          │  (memfs)     │
 *                                          └──────────────┘
 *
 * HMR (Hot Module Replacement)
 * ────────────────────────────
 * 1. DevServer watches the project root in memfs (recursive).
 * 2. On any `modified` event it posts { type:'hmr', path } to the
 *    'wfs-hmr' BroadcastChannel.
 * 3. The HMR client snippet (injected into HTML by injectHmrClient)
 *    listens to that channel and does:
 *      - CSS: re-inserts the <link> tag (zero-flicker style swap).
 *      - JS module: full page reload (safe fallback; full HMR graph
 *        tracking is future work).
 *
 * Vite-like behaviour summary
 * ────────────────────────────
 *   vite dev   → DevServer.start()        — registers SW, opens iframe
 *   vite build → not handled here         — use a real bundler
 *   HMR        → BroadcastChannel 'wfs-hmr'
 *
 * Running Vite itself in the browser
 * ───────────────────────────────────
 * The real Vite tool is a Node.js process.  In the browser environment
 * we simulate its dev-server behaviour:
 *  • The SW serves files directly from memfs (no bundling step).
 *  • TypeScript / JSX is served as-is; the browser must support native
 *    ESM imports.  For transpilation add a simple esbuild-wasm step.
 *  • Node built-ins used by Vite's config (path, fs, etc.) are not
 *    needed because we bypass Vite's Node code entirely.
 */

import type { WasmFilesystem, WatchCallback } from '../wasm-filesystem';

const DEV_CHANNEL = new BroadcastChannel('wfs-dev-server');
const HMR_CHANNEL = new BroadcastChannel('wfs-hmr');

// ----------------------------------------------------------------
// HMR client snippet — injected into HTML files before </body>
// ----------------------------------------------------------------

const HMR_CLIENT_SNIPPET = `
<script type="module">
/* wasm_filesystem HMR client */
const _hmr = new BroadcastChannel('wfs-hmr');
_hmr.addEventListener('message', (e) => {
  const { path } = e.data;
  if (!path) return;
  if (path.endsWith('.css')) {
    // Swap stylesheet without full reload
    document.querySelectorAll('link[rel="stylesheet"]').forEach(link => {
      const href = new URL(link.getAttribute('href'), location.href);
      if (href.pathname === path) {
        link.setAttribute('href', path + '?t=' + Date.now());
      }
    });
  } else {
    // Full reload for JS / other assets
    location.reload();
  }
});
console.log('[wfs-hmr] listening for hot updates');
</script>
`;

// ----------------------------------------------------------------
// DevServer
// ----------------------------------------------------------------

export interface DevServerOptions {
    /** Root directory in memfs to serve (default: '/') */
    root?: string;
    /** Service worker script URL (default: auto-resolved) */
    swUrl?: string;
    /** Called when the server is ready (returns the "origin" URL) */
    onReady?: (origin: string) => void;
}

export class DevServer {
    private _fs:         WasmFilesystem;
    private _root:       string;
    private _watchId:    number | null = null;
    private _swReg:      ServiceWorkerRegistration | null = null;
    private _running     = false;

    // Stable bound reference so addEventListener/removeEventListener match
    private readonly _onSwMessageBound: (e: Event) => void;

    constructor(fs: WasmFilesystem, opts: DevServerOptions = {}) {
        this._fs   = fs;
        this._root = opts.root ?? '/';
        this._onSwMessageBound = (e: Event) => this._onSwMessage(e as MessageEvent);
        DEV_CHANNEL.addEventListener('message', this._onSwMessageBound);
    }

    // ----------------------------------------------------------------
    // start — register SW + begin watching
    // ----------------------------------------------------------------

    async start(opts: DevServerOptions = {}): Promise<string> {
        if (this._running) return self.location.origin;
        this._running = true;

        // Register Service Worker
        if (!('serviceWorker' in navigator)) {
            throw new Error('Service Workers not supported in this environment');
        }
        const swUrl = opts.swUrl ?? new URL('../../service-worker/sw.ts', import.meta.url).href;
        this._swReg = await navigator.serviceWorker.register(swUrl, {
            scope: '/',
            type:  'module',
        });

        // Wait for SW to become active
        await new Promise<void>((resolve) => {
            const sw = this._swReg!.installing ?? this._swReg!.waiting ?? this._swReg!.active;
            if (!sw || sw.state === 'activated') { resolve(); return; }
            sw.addEventListener('statechange', function handler() {
                if (sw.state === 'activated') {
                    sw.removeEventListener('statechange', handler);
                    resolve();
                }
            });
        });

        // Start memfs watcher for HMR
        this._watchId = await this._fs.watchAsync(
            this._root,
            this._onFileChange,
            true /* recursive */
        );

        const origin = self.location.origin;
        opts.onReady?.(origin);
        console.info(`[wfs-dev] serving "${this._root}" at ${origin}`);
        return origin;
    }

    // ----------------------------------------------------------------
    // stop
    // ----------------------------------------------------------------

    async stop(): Promise<void> {
        this._running = false;
        if (this._watchId !== null) {
            await this._fs.unwatch(this._watchId);
            this._watchId = null;
        }
        if (this._swReg) {
            await this._swReg.unregister();
            this._swReg = null;
        }
        DEV_CHANNEL.removeEventListener('message', this._onSwMessageBound);
        console.info('[wfs-dev] stopped');
    }

    // ----------------------------------------------------------------
    // File serving — responds to SW 'fetch' messages
    // ----------------------------------------------------------------

    private _onSwMessage = async (event: MessageEvent): Promise<void> => {
        const { type, id, path } = event.data as { type: string; id: string; path: string };
        if (type !== 'fetch') return;

        // Resolve memfs path
        const fsPath = this._root === '/'
            ? path
            : this._root.replace(/\/$/, '') + path;

        try {
            const exists = await this._fs.exists(fsPath);
            if (!exists) {
                DEV_CHANNEL.postMessage({ type: 'fetch_reply', id, bytes: null });
                return;
            }

            let bytes = await this._fs.readAll(fsPath);

            // Inject HMR client into HTML files
            if (fsPath.endsWith('.html')) {
                const html = new TextDecoder().decode(bytes);
                const patched = html.includes('wfs-hmr')
                    ? html
                    : html.replace('</body>', HMR_CLIENT_SNIPPET + '</body>');
                bytes = new TextEncoder().encode(patched);
            }

            // BroadcastChannel uses structured clone — copy is unavoidable here.
            // For large files a MessageChannel pair would allow transferable buffers,
            // but BroadcastChannel doesn't support that.
            const copy = bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength);
            DEV_CHANNEL.postMessage({ type: 'fetch_reply', id, bytes: copy });
        } catch (err) {
            DEV_CHANNEL.postMessage({
                type: 'fetch_reply', id, bytes: null,
                error: (err as Error).message,
            });
        }
    };

    // ----------------------------------------------------------------
    // HMR — broadcast file changes to in-page HMR client
    // ----------------------------------------------------------------

    private _onFileChange: WatchCallback = (event, path) => {
        // Only broadcast 'modified' events (created/deleted trigger full reload)
        HMR_CHANNEL.postMessage({ type: 'hmr', path, event });
        console.debug(`[wfs-hmr] ${path} changed (event ${event})`);
    };
}
