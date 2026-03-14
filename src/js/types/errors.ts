import { ErrorCode } from './filesystem';

// ----------------------------------------------------------------
// Typed JS error classes for wasm_filesystem
// ----------------------------------------------------------------

/** Base for all wasm_filesystem errors thrown in JS */
export class WfsError extends Error {
    constructor(message: string) {
        super(message);
        this.name = 'WfsError';
        // Fix prototype chain for instanceof checks across transpilation targets
        Object.setPrototypeOf(this, new.target.prototype);
    }
}

/** Wraps a C++ FileSystemError thrown through the WASM boundary */
export class FileSystemError extends WfsError {
    readonly code: ErrorCode;

    constructor(code: ErrorCode, message: string) {
        super(message);
        this.name  = 'FileSystemError';
        this.code  = code;
        Object.setPrototypeOf(this, new.target.prototype);
    }

    get isNotFound()         { return this.code === ErrorCode.notFound; }
    get isAlreadyExists()    { return this.code === ErrorCode.alreadyExists; }
    get isPermissionDenied() { return this.code === ErrorCode.permissionDenied; }
    get isOutOfMemory()      { return this.code === ErrorCode.outOfMemory; }
    get isInvalidHandle()    { return this.code === ErrorCode.invalidHandle; }
}

/** WASM module failed to load or initialize */
export class WasmLoadError extends WfsError {
    constructor(cause?: unknown) {
        super(`Failed to load wasm_filesystem module${cause ? ': ' + String(cause) : ''}`);
        this.name = 'WasmLoadError';
        Object.setPrototypeOf(this, new.target.prototype);
    }
}

/** Worker thread communication error */
export class WorkerError extends WfsError {
    constructor(message: string) {
        super(message);
        this.name = 'WorkerError';
        Object.setPrototypeOf(this, new.target.prototype);
    }
}

// ----------------------------------------------------------------
// Error translation: converts raw WASM exception objects to typed JS errors
// ----------------------------------------------------------------

/** Emscripten wraps C++ exceptions as objects with a `message` field when
 *  -fwasm-exceptions is active; this translates them to our typed hierarchy. */
export function translateWasmError(raw: unknown): WfsError {
    if (raw instanceof WfsError) return raw;

    if (raw !== null && typeof raw === 'object') {
        const obj = raw as Record<string, unknown>;
        // Emscripten embind surfaces C++ exceptions as objects with these fields
        if (typeof obj['code'] === 'number' && typeof obj['message'] === 'string') {
            return new FileSystemError(obj['code'] as ErrorCode, obj['message']);
        }
        // Generic JS Error
        if (raw instanceof Error) {
            return new WfsError(raw.message);
        }
    }

    return new WfsError(String(raw));
}

/** Wraps a synchronous call that may throw a WASM exception */
export function guardWasm<T>(fn: () => T): T {
    try {
        return fn();
    } catch (err) {
        throw translateWasmError(err);
    }
}

/** Wraps an async call that may throw a WASM exception */
export async function guardWasmAsync<T>(fn: () => Promise<T>): Promise<T> {
    try {
        return await fn();
    } catch (err) {
        throw translateWasmError(err);
    }
}
