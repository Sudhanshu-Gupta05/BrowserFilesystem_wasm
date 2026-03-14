/**
 * mock-wasm-fs.ts — Pure JS in-memory filesystem.
 *
 * Implements the same async API as WasmFilesystem so the Shell,
 * builtins, and ProcessManager can run in the browser without a
 * compiled .wasm binary.  All data lives in JS Uint8Array objects.
 */

import type { StatInfo, DirEntry, DiagnosticsInfo } from '../src/js/types/filesystem';
import type { WatchCallback } from '../src/js/wasm-filesystem';

// ----------------------------------------------------------------
// Internal tree types
// ----------------------------------------------------------------

interface BaseNode {
    name:  string;
    ctime: number;  // seconds since epoch
    mtime: number;
}

interface FileNode extends BaseNode {
    type:    'file';
    content: Uint8Array;
}

interface DirNode extends BaseNode {
    type:     'dir';
    children: Map<string, FsNode>;
}

type FsNode = FileNode | DirNode;

interface Handle {
    node:  FileNode;
    flags: number;
    pos:   number;
}

interface WatchRecord {
    path:      string;
    recursive: boolean;
    callback:  WatchCallback;
}

// ----------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------

const enc = new TextEncoder();
const FLAGS_CREATE   = 4;
const FLAGS_TRUNCATE = 8;
const FLAGS_APPEND   = 16;

function normPath(p: string): string {
    const parts = p.split('/').filter(Boolean);
    const out: string[] = [];
    for (const seg of parts) {
        if (seg === '.')  continue;
        if (seg === '..') { out.pop(); continue; }
        out.push(seg);
    }
    return '/' + out.join('/');
}

function fsErr(msg: string): Error {
    return new Error(msg);
}

// ----------------------------------------------------------------
// MockWasmFilesystem
// ----------------------------------------------------------------

export class MockWasmFilesystem {

    private _root: DirNode = {
        type: 'dir', name: '', ctime: Date.now() / 1000, mtime: Date.now() / 1000,
        children: new Map(),
    };
    private _handles    = new Map<number, Handle>();
    private _nextHandle = 1;
    private _watchers   = new Map<number, WatchRecord>();
    private _nextWatch  = 1;

    // ----------------------------------------------------------------
    // Tree navigation
    // ----------------------------------------------------------------

    private _getNode(path: string): FsNode | null {
        const p = normPath(path);
        if (p === '/') return this._root;
        const parts = p.split('/').filter(Boolean);
        let cur: FsNode = this._root;
        for (const seg of parts) {
            if (cur.type !== 'dir') return null;
            const child = cur.children.get(seg);
            if (!child) return null;
            cur = child;
        }
        return cur;
    }

    /** Returns { parent, name } for path — null only for root */
    private _parentOf(path: string): { parent: DirNode; name: string } | null {
        const p = normPath(path);
        if (p === '/') return null;
        const parts = p.split('/').filter(Boolean);
        let cur: FsNode = this._root;
        for (let i = 0; i < parts.length - 1; i++) {
            if (cur.type !== 'dir') return null;
            const child = cur.children.get(parts[i]!);
            if (!child) return null;
            cur = child;
        }
        if (cur.type !== 'dir') return null;
        return { parent: cur, name: parts[parts.length - 1]! };
    }

    // ----------------------------------------------------------------
    // Watch notification
    // ----------------------------------------------------------------

    private _notify(event: number, path: string): void {
        for (const rec of this._watchers.values()) {
            const match = rec.recursive
                ? (path === rec.path || path.startsWith(rec.path === '/' ? '/' : rec.path + '/'))
                : path === rec.path;
            if (match) {
                try { rec.callback(event as 0, path); } catch { /* ignore */ }
            }
        }
    }

    // ----------------------------------------------------------------
    // Directory operations
    // ----------------------------------------------------------------

    async mkdir(path: string): Promise<void> {
        const p = normPath(path);
        const pr = this._parentOf(p);
        if (!pr) throw fsErr(`${path}: cannot create root`);
        if (pr.parent.children.has(pr.name)) throw fsErr(`${path}: File exists`);
        const now = Date.now() / 1000;
        pr.parent.children.set(pr.name, {
            type: 'dir', name: pr.name, ctime: now, mtime: now, children: new Map(),
        });
        this._notify(0 /* created */, p);
    }

    async mkdirP(path: string): Promise<void> {
        const p = normPath(path);
        const parts = p.split('/').filter(Boolean);
        let cur: FsNode = this._root;
        let curPath = '';
        for (const seg of parts) {
            if (cur.type !== 'dir') throw fsErr(`${curPath}: not a directory`);
            curPath += '/' + seg;
            if (!cur.children.has(seg)) {
                const now = Date.now() / 1000;
                const dir: DirNode = { type: 'dir', name: seg, ctime: now, mtime: now, children: new Map() };
                cur.children.set(seg, dir);
                this._notify(0, curPath);
                cur = dir;
            } else {
                cur = cur.children.get(seg)!;
            }
        }
    }

    async rmdir(path: string): Promise<void> {
        const p = normPath(path);
        const node = this._getNode(p);
        if (!node)               throw fsErr(`${path}: No such file or directory`);
        if (node.type !== 'dir') throw fsErr(`${path}: Not a directory`);
        if (node.children.size)  throw fsErr(`${path}: Directory not empty`);
        const pr = this._parentOf(p)!;
        pr.parent.children.delete(pr.name);
        this._notify(2 /* deleted */, p);
    }

    async unlink(path: string): Promise<void> {
        const p = normPath(path);
        const node = this._getNode(p);
        if (!node)               throw fsErr(`${path}: No such file or directory`);
        if (node.type === 'dir') throw fsErr(`${path}: Is a directory`);
        const pr = this._parentOf(p)!;
        pr.parent.children.delete(pr.name);
        this._notify(2, p);
    }

    async rename(from: string, to: string): Promise<void> {
        const fp = normPath(from), tp = normPath(to);
        const node = this._getNode(fp);
        if (!node) throw fsErr(`${from}: No such file or directory`);
        const fpr = this._parentOf(fp)!;
        const tpr = this._parentOf(tp);
        if (!tpr) throw fsErr(`${to}: parent directory not found`);
        fpr.parent.children.delete(fpr.name);
        tpr.parent.children.set(tpr.name, node);
        (node as BaseNode).name  = tpr.name;
        (node as BaseNode).mtime = Date.now() / 1000;
        this._notify(2, fp);
        this._notify(1 /* modified */, tp);
    }

    async exists(path: string): Promise<boolean> {
        return this._getNode(normPath(path)) !== null;
    }

    async stat(path: string): Promise<StatInfo> {
        const p    = normPath(path);
        const node = this._getNode(p);
        if (!node) throw fsErr(`${path}: No such file or directory`);
        return {
            name:        node.name || '/',
            isDirectory: node.type === 'dir',
            size:        node.type === 'file' ? node.content.byteLength : 0,
            ctimeSec:    node.ctime,
            mtimeSec:    node.mtime,
            mode:        node.type === 'dir' ? 0o755 : 0o644,
        };
    }

    async readdir(path: string): Promise<DirEntry[]> {
        const p    = normPath(path);
        const node = this._getNode(p);
        if (!node)               throw fsErr(`${path}: No such file or directory`);
        if (node.type !== 'dir') throw fsErr(`${path}: Not a directory`);
        const out: DirEntry[] = [];
        for (const child of node.children.values()) {
            out.push({
                name:        child.name,
                isDirectory: child.type === 'dir',
                size:        child.type === 'file' ? child.content.byteLength : 0,
            });
        }
        return out;
    }

    // ----------------------------------------------------------------
    // Handle-based file I/O
    // ----------------------------------------------------------------

    async open(path: string, flags: number): Promise<number> {
        const p    = normPath(path);
        let node   = this._getNode(p) as FileNode | null;

        if (!node) {
            if (!(flags & FLAGS_CREATE)) throw fsErr(`${path}: No such file or directory`);
            const pr = this._parentOf(p);
            if (!pr) throw fsErr(`${path}: parent not found`);
            const now = Date.now() / 1000;
            node = { type: 'file', name: pr.name, ctime: now, mtime: now, content: new Uint8Array(0) };
            pr.parent.children.set(pr.name, node);
            this._notify(0, p);
        } else if (node.type === 'dir') {
            throw fsErr(`${path}: Is a directory`);
        }

        if (flags & FLAGS_TRUNCATE) {
            node.content = new Uint8Array(0);
            node.mtime   = Date.now() / 1000;
        }

        const pos    = (flags & FLAGS_APPEND) ? node.content.byteLength : 0;
        const handle = this._nextHandle++;
        this._handles.set(handle, { node, flags, pos });
        return handle;
    }

    async close(handle: number): Promise<void> {
        if (!this._handles.has(handle)) throw fsErr(`invalid file handle ${handle}`);
        this._handles.delete(handle);
    }

    async flush(_handle: number): Promise<void> { /* no-op in memfs */ }

    async tell(handle: number): Promise<number> {
        const h = this._handles.get(handle);
        if (!h) throw fsErr(`invalid file handle ${handle}`);
        return h.pos;
    }

    async read(handle: number, length: number): Promise<Uint8Array> {
        const h = this._handles.get(handle);
        if (!h) throw fsErr(`invalid file handle ${handle}`);
        const avail = Math.max(0, h.node.content.byteLength - h.pos);
        const n     = Math.min(length, avail);
        const out   = h.node.content.slice(h.pos, h.pos + n);
        h.pos += n;
        return out;
    }

    async write(handle: number, data: Uint8Array): Promise<number> {
        const h = this._handles.get(handle);
        if (!h) throw fsErr(`invalid file handle ${handle}`);
        this._writeAt(h.node, h.pos, data);
        h.pos          += data.length;
        h.node.mtime    = Date.now() / 1000;
        this._notify(1, this._handlePath(handle) ?? '');
        return data.length;
    }

    async writeString(handle: number, text: string): Promise<number> {
        return this.write(handle, enc.encode(text));
    }

    async seek(handle: number, offset: number, whence: 0 | 1 | 2): Promise<number> {
        const h = this._handles.get(handle);
        if (!h) throw fsErr(`invalid file handle ${handle}`);
        const size = h.node.content.byteLength;
        let newPos: number;
        if      (whence === 0) newPos = offset;
        else if (whence === 1) newPos = h.pos + offset;
        else                   newPos = size  + offset;
        h.pos = Math.max(0, Math.min(size, newPos));
        return h.pos;
    }

    async truncate(handle: number, newSize: number): Promise<void> {
        const h = this._handles.get(handle);
        if (!h) throw fsErr(`invalid file handle ${handle}`);
        const cur = h.node.content;
        if (newSize < cur.byteLength) {
            h.node.content = cur.slice(0, newSize);
        } else if (newSize > cur.byteLength) {
            const bigger = new Uint8Array(newSize);
            bigger.set(cur);
            h.node.content = bigger;
        }
        h.node.mtime = Date.now() / 1000;
    }

    // ----------------------------------------------------------------
    // Convenience helpers
    // ----------------------------------------------------------------

    async readAll(path: string): Promise<Uint8Array> {
        const p    = normPath(path);
        const node = this._getNode(p);
        if (!node)               throw fsErr(`${path}: No such file or directory`);
        if (node.type === 'dir') throw fsErr(`${path}: Is a directory`);
        return (node as FileNode).content.slice();
    }

    async writeAll(path: string, data: Uint8Array): Promise<void> {
        const p    = normPath(path);
        let node   = this._getNode(p) as FileNode | null;
        const now  = Date.now() / 1000;
        if (!node) {
            const pr = this._parentOf(p);
            if (!pr) throw fsErr(`${path}: parent directory not found`);
            node = { type: 'file', name: pr.name, ctime: now, mtime: now, content: data.slice() };
            pr.parent.children.set(pr.name, node);
            this._notify(0, p);
        } else if (node.type === 'dir') {
            throw fsErr(`${path}: Is a directory`);
        } else {
            node.content = data.slice();
            node.mtime   = now;
            this._notify(1, p);
        }
    }

    async writeAllString(path: string, text: string): Promise<void> {
        await this.writeAll(path, enc.encode(text));
    }

    async diagnostics(): Promise<DiagnosticsInfo> {
        return {
            totalPoolBlocks: 0,
            allocatedBlocks: 0,
            openHandles:     this._handles.size,
            watchCount:      this._watchers.size,
        };
    }

    // ----------------------------------------------------------------
    // Watch API — mirrors WasmFilesystem.watchAsync
    // ----------------------------------------------------------------

    async watchAsync(path: string, callback: WatchCallback, recursive = false): Promise<number> {
        const id = this._nextWatch++;
        this._watchers.set(id, { path: normPath(path), recursive, callback });
        return id;
    }

    async unwatch(watchId: number): Promise<void> {
        this._watchers.delete(watchId);
    }

    dispose(): void {
        this._handles.clear();
        this._watchers.clear();
    }

    // ----------------------------------------------------------------
    // Private helpers
    // ----------------------------------------------------------------

    private _writeAt(node: FileNode, pos: number, data: Uint8Array): void {
        const end = pos + data.length;
        if (end > node.content.byteLength) {
            const bigger = new Uint8Array(end);
            bigger.set(node.content);
            node.content = bigger;
        }
        node.content.set(data, pos);
    }

    /** Best-effort path lookup for a handle (used for watch notifications) */
    private _handlePath(_handle: number): string | null {
        return null;  // not worth tracking in the mock
    }
}
