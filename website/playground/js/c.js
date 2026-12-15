// C nodes: compiled in the worker by xcc (cc.wasm, a C compiler built as WebAssembly) and linked
// into the library's own instance: the module shares the library's memory and function table and
// imports the elk_* (and a few libc) functions straight from it, so it calls the real library and
// the library can call its hooks. Built by `make playground` (see tools/playground/xcc.patch).

import { fetchBytes } from './elk.js';

const REGION = 256 * 1024;	// data and stack of one C node, malloc'd from the library
const TABLE_SLOTS = 64;		// room for the node's function pointers (hooks)

let compiler = null;
let headers = null;

async function load() {
	if (compiler) return;
	const encode = new TextEncoder();
	const [cc, json] = await Promise.all([fetchBytes('cc.wasm'), fetchBytes('c-headers.json')]);
	compiler = await WebAssembly.compile(cc);
	headers = Object.entries(JSON.parse(new TextDecoder().decode(json))).map(([p, text]) => [p, encode.encode(text)]);
}

// The WASI calls cc.wasm makes, over an in-memory file system holding the headers and the source.
function wasi(args, files) {
	let memory = null;
	let stderr = '';
	let unlinked = 0;
	const fds = new Map([[3, { dir: '/' }]]);
	const view = () => new DataView(memory.buffer);
	const bytes = () => new Uint8Array(memory.buffer);
	const text = (p, n) => new TextDecoder().decode(bytes().subarray(p, p + n));
	const isDir = (path) => [...files.keys()].some((f) => f.startsWith(path.endsWith('/') ? path : `${path}/`));
	const stat = (buf, file, dir) => {
		bytes().fill(0, buf, buf + 64);
		view().setUint8(buf + 16, dir ? 3 : 4);
		view().setBigUint64(buf + 32, BigInt(file ? file.length : 0), true);
		return 0;
	};
	const ENOENT = 44, EBADF = 8;
	const argv = args.map((a) => new TextEncoder().encode(`${a}\0`));
	const imports = {
		args_sizes_get: (count, size) => {
			view().setUint32(count, argv.length, true);
			view().setUint32(size, argv.reduce((n, a) => n + a.length, 0), true);
			return 0;
		},
		args_get: (ptrs, buf) => {
			for (const [i, a] of argv.entries()) {
				view().setUint32(ptrs + 4 * i, buf, true);
				bytes().set(a, buf);
				buf += a.length;
			}
			return 0;
		},
		fd_prestat_get: (fd, buf) => {
			if (!fds.get(fd)?.dir) return EBADF;
			view().setUint8(buf, 0);
			view().setUint32(buf + 4, 1, true);
			return 0;
		},
		fd_prestat_dir_name: (fd, p) => (bytes().set([47], p), 0),
		path_open: (dirfd, dirflags, p, n, oflags, rb, ri, fdflags, out) => {
			const path = `/${text(p, n)}`.replace(/\/+/g, '/');
			const dir = !files.has(path) && isDir(path);
			if (!files.has(path) && !dir && !(oflags & 1)) return ENOENT;	// O_CREAT
			if (oflags & 9) files.set(path, new Uint8Array(0));		// O_CREAT, O_TRUNC
			const fd = Math.max(...fds.keys()) + 1;
			fds.set(fd, dir ? { dir: path } : { path, pos: 0 });
			view().setUint32(out, fd, true);
			return 0;
		},
		fd_read: (fd, iovs, count, nread) => {
			const f = fds.get(fd);
			const data = f?.path ? files.get(f.path) : new Uint8Array(0);
			let total = 0;
			for (let i = 0; i < count; i++) {
				const p = view().getUint32(iovs + 8 * i, true);
				const len = view().getUint32(iovs + 8 * i + 4, true);
				const chunk = data.subarray(f?.pos ?? 0, (f?.pos ?? 0) + len);
				bytes().set(chunk, p);
				if (f) f.pos += chunk.length;
				total += chunk.length;
			}
			view().setUint32(nread, total, true);
			return 0;
		},
		fd_write: (fd, iovs, count, nwritten) => {
			let total = 0;
			for (let i = 0; i < count; i++) {
				const p = view().getUint32(iovs + 8 * i, true);
				const len = view().getUint32(iovs + 8 * i + 4, true);
				const chunk = bytes().slice(p, p + len);
				const f = fds.get(fd);
				if (f?.path) {
					const old = files.get(f.path);
					const grown = new Uint8Array(Math.max(old.length, f.pos + len));
					grown.set(old);
					grown.set(chunk, f.pos);
					files.set(f.path, grown);
					f.pos += len;
				} else {
					stderr += new TextDecoder().decode(chunk);
				}
				total += len;
			}
			view().setUint32(nwritten, total, true);
			return 0;
		},
		fd_seek: (fd, offset, whence, out) => {
			const f = fds.get(fd);
			if (!f?.path) return EBADF;
			const size = files.get(f.path).length;
			f.pos = Number(offset) + [0, f.pos, size][whence];
			view().setBigUint64(out, BigInt(f.pos), true);
			return 0;
		},
		fd_close: (fd) => (fds.delete(fd), 0),
		fd_filestat_get: (fd, buf) => {
			const f = fds.get(fd);
			return f ? stat(buf, f.path && files.get(f.path), !f.path) : EBADF;
		},
		path_filestat_get: (fd, flags, p, n, buf) => {
			const path = `/${text(p, n)}`.replace(/\/+/g, '/');
			if (files.has(path)) return stat(buf, files.get(path), false);
			return isDir(path) ? stat(buf, null, true) : ENOENT;
		},
		// An unlinked file lives on while open (the compiler writes to such temp files).
		path_unlink_file: (fd, p, n) => {
			const path = `/${text(p, n)}`.replace(/\/+/g, '/');
			const hidden = `\0${path}#${++unlinked}`;
			files.set(hidden, files.get(path));
			files.delete(path);
			for (const f of fds.values()) if (f.path === path) f.path = hidden;
			return 0;
		},
		random_get: (buf, len) => (crypto.getRandomValues(bytes().subarray(buf, buf + len)), 0),
		proc_exit: (code) => { throw { exit: code }; },
	};
	return { imports, bind: (m) => { memory = m; }, stderr: () => stderr };
}

// Compiles one C node for a data region at `base` and table entries from `tableBase`.
function compile(source, base, tableBase) {
	const files = new Map(headers);
	files.set('/tmp/user.c', new TextEncoder().encode(source));
	const exported = ['setup', 'loop'].filter((f) => new RegExp(`^[^\\n;{}()]*\\b${f}\\s*\\([^;{)]*\\)\\s*\\{`, 'm').test(source));
	if (!exported.length) throw Object.assign(new Error('define setup() and/or loop(): see the examples'), { line: null });
	const w = wasi(['wcc', '-nostdlib', '-Wl,--allow-undefined', `--entry-point=${exported[0]}`, '-e', exported.join(','),
		'--stack-size=65536', `--global-base=${base}`, `--table-base=${tableBase}`, '--import-env',
		'-o', '/tmp/user.wasm', '/tmp/user.c'], files);
	const instance = new WebAssembly.Instance(compiler, { wasi_snapshot_preview1: w.imports });
	w.bind(instance.exports.memory);
	let code = 0;
	try {
		instance.exports._start();
	} catch (e) {
		if (e?.exit === undefined) throw e;
		code = e.exit;
	}
	if (code !== 0 || !files.has('/tmp/user.wasm')) {
		const m = /user\.c\((\d+)\): (.*)/.exec(w.stderr());
		const err = new Error(m ? m[2] : w.stderr().trim() || `the compiler failed (${code})`);
		err.line = m ? Number(m[1]) : null;
		throw err;
	}
	return files.get('/tmp/user.wasm');
}

// Compiles a C node and links it into the library's instance: returns its exports (setup and loop, each only if the node defines it).
// opened(options) runs before each elk_client_open() of the node, with the options' address.
export async function runC(mb, source, opened) {
	await load();
	const M = mb.m;
	const base = M._malloc(REGION);
	M.HEAPU8.fill(0, base, base + REGION);
	const tableBase = M.wasmTable.length;
	M.wasmTable.grow(TABLE_SLOTS);
	const module = new WebAssembly.Module(compile(source, base, tableBase));
	const env = { memory: M.wasmMemory, __indirect_function_table: M.wasmTable };
	for (const i of WebAssembly.Module.imports(module)) {
		if (i.kind !== 'function') continue;
		const f = M[`_${i.name}`];
		if (!f) throw new Error(`${i.name}() is not available in the playground`);
		env[i.name] = i.name === 'elk_client_open' ? (o, out) => (opened(o), f(o, out)) : f;
	}
	return new WebAssembly.Instance(module, { env }).exports;
}
