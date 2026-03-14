import { defineConfig } from 'vite';

export default defineConfig({
    root: 'demo',
    server: {
        port: 5173,
        open: true,
        headers: {
            // Required for SharedArrayBuffer (two-thread WASM architecture)
            'Cross-Origin-Opener-Policy':   'same-origin',
            'Cross-Origin-Embedder-Policy': 'require-corp',
        },
    },
    // Resolve src/ imports from the project root
    resolve: {
        alias: {
            '@wfs': '/src/js',
        },
    },
    optimizeDeps: {
        // Prevent Vite from pre-bundling worker files
        exclude: ['src/js/worker'],
    },
});
