/**
 * PackageManager.ts — `npm install` in the browser.
 *
 * How it works
 * ────────────
 * Real npm talks to the npm registry over HTTPS, runs lifecycle scripts
 * (Node.js processes), and writes to a real disk.  In our environment:
 *
 *  1. Registry fetches  →  fetch() to esm.sh (ESM CDN that bundles npm
 *                          packages as browser-ready ES modules).
 *  2. Lifecycle scripts →  not supported (no Node.js runtime).
 *  3. Disk writes       →  write files into memfs under /node_modules/.
 *
 * Dependency resolution
 * ──────────────────────
 * We use esm.sh's `/api/deps/<pkg>@<ver>` endpoint to get the flat
 * dependency list, then fetch each package concurrently.  This gives
 * us the same packages a bundler would resolve without needing a full
 * SAT solver.
 *
 * File layout in memfs
 * ──────────────────────
 *   /node_modules/<pkg>/              — package directory
 *   /node_modules/<pkg>/package.json  — package.json from registry
 *   /node_modules/<pkg>/index.js      — main ES module bundle from esm.sh
 *   /node_modules/.package-lock.json  — ledger of installed versions
 *
 * Import path rewriting
 * ──────────────────────
 * After install, callers can import packages as:
 *   import React from '/node_modules/react/index.js';
 * The DevServer serves these directly from memfs.
 *
 * Usage
 * ──────
 *   const pm = new PackageManager(fs);
 *   await pm.install();                       // reads /package.json
 *   await pm.add('lodash', '4.17.21');        // add one package
 *   await pm.remove('lodash');                // remove
 */

import type { WasmFilesystem } from '../wasm-filesystem';

// ----------------------------------------------------------------
// Types
// ----------------------------------------------------------------

export interface PackageJson {
    name?:            string;
    version?:         string;
    dependencies?:    Record<string, string>;
    devDependencies?: Record<string, string>;
}

export interface InstalledPackage {
    name:    string;
    version: string;
    url:     string;  // esm.sh URL used to fetch
}

export interface InstallResult {
    installed: InstalledPackage[];
    skipped:   string[];   // already present at correct version
    errors:    Array<{ name: string; error: string }>;
}

export interface PackageManagerOptions {
    /** CDN base URL (default: https://esm.sh) */
    cdnBase?: string;
    /** Concurrency for parallel package fetches (default: 8) */
    concurrency?: number;
    /** Called with progress messages */
    onLog?: (msg: string) => void;
}

// ----------------------------------------------------------------
// Lockfile entry
// ----------------------------------------------------------------

interface LockEntry {
    version: string;
    url:     string;
    integrity?: string;   // future: subresource integrity
}

type Lockfile = Record<string, LockEntry>;

// ----------------------------------------------------------------
// PackageManager
// ----------------------------------------------------------------

export class PackageManager {
    private _fs:          WasmFilesystem;
    private _cdnBase:     string;
    private _concurrency: number;
    private _log:         (msg: string) => void;

    constructor(fs: WasmFilesystem, opts: PackageManagerOptions = {}) {
        this._fs          = fs;
        this._cdnBase     = (opts.cdnBase ?? 'https://esm.sh').replace(/\/$/, '');
        this._concurrency = opts.concurrency ?? 8;
        this._log         = opts.onLog ?? ((m) => console.log('[npm]', m));
    }

    // ----------------------------------------------------------------
    // install — reads /package.json, installs all deps
    // ----------------------------------------------------------------

    async install(pkgJsonPath = '/package.json'): Promise<InstallResult> {
        const pkgJson = await this._readPackageJson(pkgJsonPath);
        const deps = {
            ...pkgJson.dependencies,
            ...pkgJson.devDependencies,
        };
        if (!Object.keys(deps).length) {
            this._log('No dependencies found in package.json');
            return { installed: [], skipped: [], errors: [] };
        }

        this._log(`Installing ${Object.keys(deps).length} packages...`);
        return this._installDeps(deps);
    }

    // ----------------------------------------------------------------
    // add — install a single package and update package.json
    // ----------------------------------------------------------------

    async add(name: string, version = 'latest'): Promise<InstallResult> {
        const result = await this._installDeps({ [name]: version });
        if (!result.errors.length) {
            await this._addToPackageJson(name, result.installed.find(p => p.name === name)?.version ?? version);
        }
        return result;
    }

    // ----------------------------------------------------------------
    // remove — delete from node_modules and package.json
    // ----------------------------------------------------------------

    async remove(name: string): Promise<void> {
        const nmPath = `/node_modules/${name}`;
        const exists = await this._fs.exists(nmPath);
        if (exists) {
            await this._rmDir(nmPath);
            this._log(`Removed ${name}`);
        }
        await this._removeFromPackageJson(name);
        await this._updateLockfile(name, null);
    }

    // ----------------------------------------------------------------
    // Internal — install a set of deps concurrently
    // ----------------------------------------------------------------

    private async _installDeps(deps: Record<string, string>): Promise<InstallResult> {
        const lockfile = await this._readLockfile();
        const installed: InstalledPackage[] = [];
        const skipped:   string[] = [];
        const errors:    InstallResult['errors'] = [];

        // Expand transitive deps via CDN
        const expanded = await this._resolveDeps(deps);

        // Chunked concurrency
        const entries = Object.entries(expanded);
        for (let i = 0; i < entries.length; i += this._concurrency) {
            const chunk = entries.slice(i, i + this._concurrency);
            await Promise.all(chunk.map(async ([name, version]) => {
                const existing = lockfile[name];
                if (existing && existing.version === version) {
                    const alreadyOnDisk = await this._fs.exists(`/node_modules/${name}/index.js`);
                    if (alreadyOnDisk) {
                        skipped.push(name);
                        this._log(`  ✓ ${name}@${version} (cached)`);
                        return;
                    }
                }
                try {
                    const pkg = await this._fetchPackage(name, version);
                    await this._writePackage(pkg);
                    lockfile[name] = { version: pkg.version, url: pkg.url };
                    installed.push(pkg);
                    this._log(`  + ${name}@${pkg.version}`);
                } catch (err) {
                    const msg = (err as Error).message;
                    errors.push({ name, error: msg });
                    this._log(`  ✗ ${name}: ${msg}`);
                }
            }));
        }

        await this._writeLockfile(lockfile);
        return { installed, skipped, errors };
    }

    // ----------------------------------------------------------------
    // Dependency resolution via esm.sh /api/deps
    // ----------------------------------------------------------------

    private async _resolveDeps(direct: Record<string, string>): Promise<Record<string, string>> {
        const out: Record<string, string> = {};

        // Fetch transitive dep lists concurrently
        await Promise.all(
            Object.entries(direct).map(async ([name, rawVer]) => {
                const version = rawVer.replace(/^[^~]?[\^~]/, ''); // strip ^ ~ for lookup
                out[name] = version;
                try {
                    const url = `${this._cdnBase}/api/deps/${name}@${version}`;
                    const res = await fetch(url);
                    if (!res.ok) return;
                    const data = await res.json() as Record<string, string> | unknown[];
                    // esm.sh returns { "name@ver": "ver", ... }
                    if (typeof data === 'object' && !Array.isArray(data)) {
                        for (const [k, v] of Object.entries(data as Record<string, string>)) {
                            const pkgName = k.includes('@') ? k.split('@')[0] : k;
                            if (pkgName && !out[pkgName]) out[pkgName] = String(v);
                        }
                    }
                } catch {
                    // Dep list fetch failed — just install the direct dep
                }
            })
        );

        return out;
    }

    // ----------------------------------------------------------------
    // Fetch a single package from esm.sh
    // ----------------------------------------------------------------

    private async _fetchPackage(name: string, version: string): Promise<InstalledPackage & { code: string; pkgJson: string }> {
        const versionSuffix = version && version !== 'latest' ? `@${version}` : '';
        const esmUrl        = `${this._cdnBase}/${name}${versionSuffix}`;

        // Fetch the ES module bundle
        const res = await fetch(esmUrl);
        if (!res.ok) throw new Error(`HTTP ${res.status} fetching ${esmUrl}`);
        const code = await res.text();

        // Resolve the actual version from X-ESM-Version header or the redirect URL
        const actualVersion = res.headers.get('X-TypeScript-Types')?.match(/@(\d+\.\d+\.\d+)/)?.[1]
            ?? version;

        // Fetch package.json metadata
        let pkgJsonText = '{}';
        try {
            const pjRes = await fetch(`${this._cdnBase}/${name}${versionSuffix}/package.json`);
            if (pjRes.ok) pkgJsonText = await pjRes.text();
        } catch { /* non-critical */ }

        return {
            name,
            version:  actualVersion || version,
            url:      esmUrl,
            code,
            pkgJson:  pkgJsonText,
        };
    }

    // ----------------------------------------------------------------
    // Write package files to memfs
    // ----------------------------------------------------------------

    private async _writePackage(
        pkg: InstalledPackage & { code: string; pkgJson: string }
    ): Promise<void> {
        const dir = `/node_modules/${pkg.name}`;
        await this._fs.mkdirP(dir);
        await this._fs.writeAllString(`${dir}/index.js`,      pkg.code);
        await this._fs.writeAllString(`${dir}/package.json`,  pkg.pkgJson);
    }

    // ----------------------------------------------------------------
    // Lockfile helpers
    // ----------------------------------------------------------------

    private async _readLockfile(): Promise<Lockfile> {
        const path = '/node_modules/.package-lock.json';
        try {
            const bytes = await this._fs.readAll(path);
            return JSON.parse(new TextDecoder().decode(bytes)) as Lockfile;
        } catch { return {}; }
    }

    private async _writeLockfile(lf: Lockfile): Promise<void> {
        await this._fs.mkdirP('/node_modules');
        await this._fs.writeAllString(
            '/node_modules/.package-lock.json',
            JSON.stringify(lf, null, 2)
        );
    }

    private async _updateLockfile(name: string, entry: LockEntry | null): Promise<void> {
        const lf = await this._readLockfile();
        if (entry === null) delete lf[name];
        else lf[name] = entry;
        await this._writeLockfile(lf);
    }

    // ----------------------------------------------------------------
    // package.json helpers
    // ----------------------------------------------------------------

    private async _readPackageJson(path: string): Promise<PackageJson> {
        const exists = await this._fs.exists(path);
        if (!exists) return {};
        const bytes = await this._fs.readAll(path);
        return JSON.parse(new TextDecoder().decode(bytes)) as PackageJson;
    }

    private async _addToPackageJson(name: string, version: string): Promise<void> {
        const path = '/package.json';
        const pkg  = await this._readPackageJson(path);
        pkg.dependencies = { ...(pkg.dependencies ?? {}), [name]: `^${version}` };
        await this._fs.writeAllString(path, JSON.stringify(pkg, null, 2) + '\n');
    }

    private async _removeFromPackageJson(name: string): Promise<void> {
        const path = '/package.json';
        const pkg  = await this._readPackageJson(path);
        if (pkg.dependencies)    delete pkg.dependencies[name];
        if (pkg.devDependencies) delete pkg.devDependencies[name];
        await this._fs.writeAllString(path, JSON.stringify(pkg, null, 2) + '\n');
    }

    // ----------------------------------------------------------------
    // Recursive directory remove (for node_modules/<pkg>)
    // ----------------------------------------------------------------

    private async _rmDir(path: string): Promise<void> {
        const entries = await this._fs.readdir(path);
        for (const e of entries) {
            const child = `${path}/${e.name}`;
            if (e.isDirectory) await this._rmDir(child);
            else await this._fs.unlink(child);
        }
        await this._fs.rmdir(path);
    }
}
