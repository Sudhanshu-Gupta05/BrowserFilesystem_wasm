/**
 * sw.ts — Service Worker for the in-browser dev server.
 *
 * How it works
 * ────────────
 * 1. The DevServer class (devserver/DevServer.ts) registers this SW.
 * 2. When the user navigates to the dev server URL (e.g. http://localhost/),
 *    the SW intercepts the fetch.
 * 3. It posts a message to the controlling DevServer via a BroadcastChannel
 *    asking for the file contents.
 * 4. DevServer reads the file from memfs and replies with the bytes.
 * 5. SW returns a synthetic Response to the browser.
 *
 * HMR
 * ───
 * When memfs fires a watch event the DevServer posts { type:'hmr', path }
 * to the HMR BroadcastChannel.  The injected HMR client in the HTML page
 * listens to the same channel and triggers a module reload.
 *
 * MIME type detection
 * ───────────────────
 * Extension → Content-Type table matches what Vite uses so ES modules
 * load without CORS/MIME errors.
 */

/// <reference lib="webworker" />
declare const self: ServiceWorkerGlobalScope;

const DEV_CHANNEL   = new BroadcastChannel('wfs-dev-server');
const SCOPE_PREFIX  = self.registration.scope;

// ----------------------------------------------------------------
// MIME table
// ----------------------------------------------------------------

const MIME: Record<string, string> = {
    html:  'text/html; charset=utf-8',
    htm:   'text/html; charset=utf-8',
    css:   'text/css; charset=utf-8',
    js:    'application/javascript; charset=utf-8',
    mjs:   'application/javascript; charset=utf-8',
    ts:    'application/javascript; charset=utf-8',   // transpiled by DevServer
    jsx:   'application/javascript; charset=utf-8',
    tsx:   'application/javascript; charset=utf-8',
    json:  'application/json; charset=utf-8',
    svg:   'image/svg+xml',
    png:   'image/png',
    jpg:   'image/jpeg',
    jpeg:  'image/jpeg',
    gif:   'image/gif',
    wasm:  'application/wasm',
    txt:   'text/plain; charset=utf-8',
    md:    'text/markdown; charset=utf-8',
};

function mimeFor(path: string): string {
    const ext = path.split('.').pop()?.toLowerCase() ?? '';
    return MIME[ext] ?? 'application/octet-stream';
}

// ----------------------------------------------------------------
// Pending request map: requestId → { resolve, reject }
// ----------------------------------------------------------------

interface Pending {
    resolve: (bytes: Uint8Array | null) => void;
    reject:  (err: Error) => void;
}
const _pending = new Map<string, Pending>();
let   _reqSeq  = 0;

function requestFile(urlPath: string): Promise<Uint8Array | null> {
    const id = String(_reqSeq++);
    return new Promise<Uint8Array | null>((resolve, reject) => {
        _pending.set(id, { resolve, reject });
        DEV_CHANNEL.postMessage({ type: 'fetch', id, path: urlPath });
        // Timeout after 5 s to avoid hanging the browser fetch
        setTimeout(() => {
            if (_pending.has(id)) {
                _pending.delete(id);
                reject(new Error(`DevServer timeout for ${urlPath}`));
            }
        }, 5000);
    });
}

// ----------------------------------------------------------------
// Listen for replies from DevServer
// ----------------------------------------------------------------

DEV_CHANNEL.addEventListener('message', (event: MessageEvent) => {
    const { type, id, bytes, error } = event.data as {
        type: string; id: string; bytes?: ArrayBuffer; error?: string
    };
    if (type !== 'fetch_reply') return;
    const pending = _pending.get(id);
    if (!pending) return;
    _pending.delete(id);

    if (error) {
        pending.reject(new Error(error));
    } else {
        pending.resolve(bytes ? new Uint8Array(bytes) : null);
    }
});

// ----------------------------------------------------------------
// Install / activate
// ----------------------------------------------------------------

self.addEventListener('install', () => {
    // Skip waiting so the new SW takes over immediately
    self.skipWaiting();
});

self.addEventListener('activate', (event) => {
    event.waitUntil(self.clients.claim());
});

// ----------------------------------------------------------------
// Fetch interception
// ----------------------------------------------------------------

self.addEventListener('fetch', (event) => {
    const url = new URL(event.request.url);

    // Only intercept requests within our scope
    if (!event.request.url.startsWith(SCOPE_PREFIX)) return;

    // Ignore non-GET (form submits, etc.)
    if (event.request.method !== 'GET') return;

    event.respondWith(handleFetch(url));
});

async function handleFetch(url: URL): Promise<Response> {
    // Map URL path → memfs path
    let urlPath = decodeURIComponent(url.pathname);

    // Default document
    if (urlPath === '/' || urlPath === '') urlPath = '/index.html';

    try {
        const bytes = await requestFile(urlPath);

        if (bytes === null) {
            return new Response(`404 Not Found: ${urlPath}`, {
                status: 404,
                headers: { 'Content-Type': 'text/plain' },
            });
        }

        const mime = mimeFor(urlPath);
        return new Response(bytes, {
            status:  200,
            headers: {
                'Content-Type':   mime,
                'Content-Length': String(bytes.byteLength),
                // Allow cross-origin isolation (needed for SharedArrayBuffer)
                'Cross-Origin-Embedder-Policy': 'require-corp',
                'Cross-Origin-Opener-Policy':   'same-origin',
            },
        });
    } catch (err) {
        return new Response(`500 Internal Error: ${(err as Error).message}`, {
            status:  500,
            headers: { 'Content-Type': 'text/plain' },
        });
    }
}
