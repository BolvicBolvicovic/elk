// The wasm library seen from JavaScript: the contexts of the nodes (one each), the public elk_*
// functions, and structs read with the offsets the module itself reports (wasm_layout in
// src/wasm/runtime.c).

// A file of the playground directory (next to index.html), as bytes.
export async function fetchBytes(name) {
	const url = new URL(`../${name}`, import.meta.url);
	if (url.protocol === 'file:') return new Uint8Array(await (await import('node:fs/promises')).readFile(url));
	const res = await fetch(url);
	if (!res.ok) throw new Error(`cannot load ${name}: ${res.status}`);
	return new Uint8Array(await res.arrayBuffer());
}

// The endpoint every context gets for its control API (the page's own client, not a node's server):
// the snapshot leaves it out, so it is not drawn and not numbered.
export const CONTROL = 'playground-api';
const JOINED = new Set(['/api/devices', '/api/endpoints', '/api/remotes']);	// the routes whose arrays apiCall joins

export class Elk {
	constructor(mod) {
		this.m = mod;
		this.L = JSON.parse(mod.UTF8ToString(mod._wasm_layout()));
		this.contexts = [];	// { h, node, close() } of every node that runs, in node order
		this.valueType = { u16: 0, s16: 1, u32: 2, s32: 3, f32: 4, bool: 5, u64: 6, s64: 7, f64: 8, string: 9 };	// elk_value_type_t
	}

	// Runs fn(ptr) with `size` zeroed bytes of wasm memory, freed afterwards.
	scratch(size, fn) {
		const p = this.m._malloc(size);
		this.m.HEAPU8.fill(0, p, p + size);
		try { return fn(p); } finally { this.m._free(p); }
	}

	// Runs fn(owner) with an elk_fault_owner_t of a device (ELK_OBJECT_DEVICE) or an endpoint
	// (ELK_OBJECT_ENDPOINT); `name` is the C string pointer elk_list() gave.
	faultOwner(kind, name, fn) {
		const O = this.L.fault_owner;
		return this.scratch(O.size, (o) => {
			this.m.HEAP32[(o + O.kind) >> 2] = kind;
			this.m.HEAP32[(o + O.name) >> 2] = name;
			return fn(o);
		});
	}

	// Runs fn(ptr) with a NUL-terminated copy of a JS string.
	text(s, fn) {
		const n = this.m.lengthBytesUTF8(s) + 1;
		return this.scratch(n, (p) => { this.m.stringToUTF8(s, p, n); return fn(p); });
	}

	str(p) { return p ? this.m.UTF8ToString(p) : ''; }
	u8(p) { return this.m.HEAPU8[p]; }
	u16(p) { return this.m.HEAPU16[p >> 1]; }
	u32(p) { return this.m.HEAP32[p >> 2] >>> 0; }
	ptr(p) { return this.u32(p); }
	error(h = 0) { return this.str(this.m._elk_last_error(h)); }

	// Registers the context h of a node: the page steps it and shows what it holds. close() frees it.
	adopt(node, h, close = () => this.m._elk_destroy(h)) {
		this.m._wasm_attach(h);
		this.contexts.push({ h, node, close, port: this.addControl(h) });
		return h;
	}

	// Serves the control API of the context h (the one of `--web`) on a free port of the virtual
	// network; returns the port, 0 for a context that cannot (an endpoint needs a device to serve, so
	// the context's first device is assigned to it: the device is served on a second, unused port too).
	addControl(h) {
		const { m, L } = this;
		const [dev] = this.deviceNames(h);
		if (!dev) return 0;
		return this.text(CONTROL, (name) => this.text('127.0.0.1', (ip) => this.scratch(L.endpoint.size, (o) => {
			m.HEAP32[(o + L.endpoint.name) >> 2] = name;
			m.HEAP32[(o + L.endpoint.address) >> 2] = ip;
			m.HEAPU8[o + L.endpoint.any_port] = 1;
			m.HEAP32[(o + L.endpoint.http_address) >> 2] = ip;
			m.HEAPU8[o + L.endpoint.http_any_port] = 1;
			m.HEAPU8[o + L.endpoint.http_control] = 1;
			if (m._elk_device_add_endpoint(h, dev, name) !== 0 || m._elk_add_endpoint(h, o) !== 0) return 0;
			m.HEAPU8.fill(0, o, o + L.endpoint.size);
			return m._elk_get_endpoint_options(h, name, o) === 0 ? this.u16(o + L.endpoint.http_port) : 0;
		})));
	}

	// The contexts that serve a control API (one that added its first device since gets its endpoint now).
	controls() {
		for (const c of this.contexts) if (!c.port) c.port = this.addControl(c.h);
		return this.contexts.filter((c) => c.port);
	}

	// A request of the page's `api` (js/api_worker.js), as { status, body }: a device route goes to the
	// context that holds the unit; the lists of what the nodes run (devices, endpoints, remotes) are
	// the nodes' lists joined, without the control endpoints; anything else goes to the first context
	// that has an API. An unknown unit is the 404 the API itself would answer.
	apiCall(method, path, body) {
		const unit = /^\/api\/devices\/(\d+)(?:[/?]|$)/.exec(path)?.[1];
		if (unit !== undefined) {
			const c = this.controls().find((x) => this.deviceNames(x.h).some((d) => this.unitOf(x.h, d) === Number(unit)));
			return c ? this.http(c, method, path, body) : { status: 404, body: JSON.stringify({ error: `no device with unit id ${unit}` }) };
		}
		if (method === 'GET' && JOINED.has(path)) {
			const joined = [];
			for (const c of this.controls()) {
				const r = this.http(c, 'GET', path);
				if (r.status !== 200) return r;
				joined.push(...JSON.parse(r.body));
			}
			return { status: 200, body: JSON.stringify(path === '/api/endpoints' ? joined.filter((e) => e.name !== CONTROL) : joined) };
		}
		const [first] = this.controls();
		if (!first) throw new Error('no context has a control API');
		return this.http(first, method, path, body);
	}

	// The Modbus unit id of the device d of the context h (-1 for a device of another protocol).
	unitOf(h, d) {
		return this.scratch(this.L.device.size, (p) => {
			this.m._elk_device_info(h, d, p);
			return this.u32(p + this.L.device.protocol) === this.L.protocols.modbus ? this.u32(p + this.L.device.unit_id) : -1;
		});
	}

	// One HTTP request to the control API of a context, over the virtual network: wasm_http() runs
	// the exchange and steps the servers while it waits. Returns { status, body } (body as text);
	// the API's own error answers (4xx, 5xx) are replies, not exceptions.
	http(c, method, path, body = '') {
		const { m } = this;
		const data = body === '' ? '' : (typeof body === 'string' ? body : JSON.stringify(body));
		const req = `${method} ${path} HTTP/1.1\r\nHost: 127.0.0.1:${c.port}\r\nConnection: close\r\n`
			+ (data === '' ? '' : `Content-Type: application/json\r\nContent-Length: ${m.lengthBytesUTF8(data)}\r\n`)
			+ `\r\n${data}`;
		for (let cap = 1 << 16; cap <= 1 << 22; cap *= 4) {
			let reply = '';
			const n = this.text(req, (r) => this.scratch(cap, (out) => {
				const len = m._wasm_http(c.port, r, m.lengthBytesUTF8(req), out, cap);
				if (len >= 0) reply = new TextDecoder().decode(m.HEAPU8.slice(out, out + len));
				return len;
			}));
			if (n === -2) continue;
			if (n < 0) throw new Error(`no answer from the control API of port ${c.port}`);
			const i = reply.indexOf('\r\n\r\n');
			return { status: Number(/^HTTP\/1\.1 (\d+)/.exec(reply)?.[1] ?? 0), body: i < 0 ? '' : reply.slice(i + 4) };
		}
		throw new Error('the control API reply is too large');
	}

	// An empty context for a node that describes nothing (a Scheme config loads into it, a client
	// node only receives it in loop()).
	create(node) {
		const h = this.scratch(4, (out) => {
			if (this.m._elk_create(out) !== 0) throw new Error('cannot create a context');
			return this.ptr(out);
		});
		return this.adopt(node, h);
	}

	// The context of a node's description: elk_build() of the elk_options_t at `options`.
	build(node, options) {
		const h = this.scratch(4, (out) => {
			if (this.m._elk_build(options, out) !== 0) throw new Error(this.error());
			return this.ptr(out);
		});
		return this.adopt(node, h);
	}

	destroy() {
		for (const c of this.contexts) {
			this.m._wasm_detach(c.h);
			c.close();
		}
		if (this.contexts.length) this.m._wasm_reset();
		this.contexts = [];
	}

	// The context of Scheme config text, with every (endpoint ...) it describes started: elk_load_config()
	// reads the text in a context of its own and elk_build() makes the node's context from what it returned.
	// A config error about a form starts with "line N: ": the line goes to the node's editor.
	loadConfig(node, text) {
		const reader = this.scratch(4, (out) => {
			if (this.m._elk_create(out) !== 0) throw new Error('cannot create a context');
			return this.ptr(out);
		});
		try {
			return this.scratch(this.L.options.size, (loaded) => {
				if (this.text(text, (p) => this.m._elk_load_config(reader, 1, p, loaded)) !== 0) {
					const m = /^line (\d+): ([^]*)$/.exec(this.error(reader));
					const err = new Error(m ? m[2] : this.error(reader));
					err.line = m ? Number(m[1]) : null;
					throw err;
				}
				return this.build(node, loaded);
			});
		} finally {
			this.m._elk_destroy(reader);
		}
	}

	// The endpoints of the context h, or the ones a device (C string pointer `of`) is assigned to,
	// without the control endpoint.
	endpointNames(h, of = 0) {
		return this.listNames(h, 0 /* ELK_OBJECT_ENDPOINT */, of).filter((e) => this.str(e) !== CONTROL);
	}

	// The names (C string pointers) of the devices of the context h, through elk_list(). A name stays
	// valid until its device is removed. elk_list_t on wasm32: names, capacity, count.
	deviceNames(h) { return this.listNames(h, 2 /* ELK_OBJECT_DEVICE */, 0); }

	// elk_list() of one kind in the context h; `of` is a C string pointer or 0. A short buffer is
	// asked again with the count the first call returned.
	listNames(h, kind, of) {
		let cap = 16;
		for (;;) {
			const done = this.scratch(cap * 4 + 12, (p) => {
				const list = p + cap * 4;
				this.m.HEAP32[list >> 2] = p;
				this.m.HEAP32[(list + 4) >> 2] = cap;
				if (this.m._elk_list(h, kind, of, list) !== 0) return [];
				const count = this.u32(list + 8);
				if (count > cap) { cap = count; return null; }
				return Array.from({ length: count }, (_, i) => this.ptr(p + i * 4));
			});
			if (done) return done;
		}
	}

	// The names (C string pointers) of what the device dev has, through elk_list(): kind 3 is its
	// points. Same buffer layout as deviceNames().
	pointNames(h, dev) { return this.listNames(h, 3 /* ELK_OBJECT_POINT */, dev); }

	// The first device with this unit id, in node order, and the context it belongs to.
	device(unit) {
		for (const c of this.contexts) {
			for (const dev of this.deviceNames(c.h)) {
				if (this.unitOf(c.h, dev) === unit) return { h: c.h, dev };
			}
		}
		throw new Error(`no device with unit id ${unit}`);
	}

	setValue(unit, space, address, value) {
		const { m, L } = this;
		const { h, dev } = this.device(unit);
		const name = this.scratch(L.point.size, (p) => {
			for (const point of this.pointNames(h, dev)) {
				m._elk_point_info(h, dev, point, p);
				if (this.u32(p + L.point.protocol) === L.protocols.modbus
					&& this.u32(p + L.point.space) === space && this.u32(p + L.point.address) === address)
					return this.ptr(p + L.point.name);
			}
			return 0;
		});
		if (!name) throw new Error(`no point at ${L.spaces[space]} ${address}`);
		this.scratch(L.value.size, (v) => {
			m.HEAP32[(v + L.value.type) >> 2] = this.valueType.f64;
			m.HEAPF64[(v + L.value.value) >> 3] = value;
			if (m._elk_device_write(h, dev, name, v, 1) !== 0)
				throw new Error(this.error(h));
		});
	}

	// The number an elk_value_t at v holds, by its type (elk_value_type_t).
	valueNumber(v) {
		const { m, L } = this;
		const at = v + L.value.value;
		const view = new DataView(m.HEAPU8.buffer);
		switch (this.u32(v + L.value.type)) {
		case this.valueType.bool: return m.HEAPU8[at];
		case this.valueType.u16: return view.getUint16(at, true);
		case this.valueType.s16: return view.getInt16(at, true);
		case this.valueType.u32: return view.getUint32(at, true);
		case this.valueType.s32: return view.getInt32(at, true);
		case this.valueType.f32: return view.getFloat32(at, true);
		case this.valueType.u64: return Number(view.getBigUint64(at, true));
		case this.valueType.s64: return Number(view.getBigInt64(at, true));
		default: return view.getFloat64(at, true);
		}
	}

	// Only the fields given are written: elk_set_fault rejects fields the kind does not use.
	setFault(unit, kind, { percent, delay_ms, code }) {
		const F = this.L.fault;
		const { h, dev } = this.device(unit);
		const rc = this.scratch(F.size, (f) => {
			this.m.HEAPU8.fill(0, f, f + F.size);
			this.m.HEAP32[(f + F.kind) >> 2] = kind;
			if (percent !== undefined) this.m.HEAP32[(f + F.percent) >> 2] = percent;
			if (delay_ms !== undefined) this.m.HEAP32[(f + F.delay_ms) >> 2] = delay_ms;
			if (code !== undefined) this.m.HEAPU8[f + F.modbus_exception] = code;
			return this.faultOwner(2 /* ELK_OBJECT_DEVICE */, dev, (o) => this.m._elk_set_fault(h, o, f));
		});
		if (rc !== 0) throw new Error(this.error(h));
	}

	clearFault(unit, kind) {
		const { h, dev } = this.device(unit);
		this.faultOwner(2 /* ELK_OBJECT_DEVICE */, dev, (o) => this.m._elk_clear_fault(h, o, kind));
	}

	// Endpoint faults are the ones of the server, not of a device: delay, drop, disconnect,
	// corrupt-pdu and restart; only the fields given are written. The web UI's endpoint controls
	// say "corrupt" and give the down time of a restart as delay_ms: the two are mapped here.
	// The servers of all nodes are numbered in one list, in node order, as snapshot() lists them.
	endpointAt(index) {
		let left = index;
		for (const c of this.contexts) {
			for (const e of this.endpointNames(c.h)) {
				if (left-- === 0) return { h: c.h, endpoint: e };
			}
		}
		throw new Error(`no endpoint ${index}`);
	}

	setEndpointFault(index, kind, { percent, delay_ms }) {
		const F = this.L.fault;
		const { h, endpoint } = this.endpointAt(index);
		const rc = this.scratch(F.size, (f) => {
			this.m.HEAPU8.fill(0, f, f + F.size);
			this.m.HEAP32[(f + F.kind) >> 2] = kind;
			if (percent !== undefined) this.m.HEAP32[(f + F.percent) >> 2] = percent;
			if (delay_ms !== undefined)
				this.m.HEAP32[(f + (this.L.faults[kind] === 'restart' ? F.down_ms : F.delay_ms)) >> 2] = delay_ms;
			return this.faultOwner(0 /* ELK_OBJECT_ENDPOINT */, endpoint, (o) => this.m._elk_set_fault(h, o, f));
		});
		if (rc !== 0) throw new Error(this.error(h));
	}

	clearEndpointFault(index, kind) {
		const { h, endpoint } = this.endpointAt(index);
		if (this.faultOwner(0 /* ELK_OBJECT_ENDPOINT */, endpoint, (o) => this.m._elk_clear_fault(h, o, kind)) !== 0)
			throw new Error(this.error(h));
	}

	// Everything the page draws: servers (with traffic counters), devices, points, faults, remotes.
	snapshot() {
		const { L, m } = this;
		const servers = [];
		const devices = [];
		const remotes = [];
		const owners = {};	// unit id -> the node whose context holds the device
		for (const c of this.contexts) {
			for (const s of this.endpointNames(c.h)) {
				servers.push(this.scratch(L.endpoint.size, (o) => {
					m._elk_get_endpoint_options(c.h, s, o);
					const faults = [];
					this.scratch(L.fault.size, (f) => {
						for (let k = 0; k < L.faults.length; k++) {
							this.m.HEAPU8.fill(0, f, f + L.fault.size);
							if (this.faultOwner(0 /* ELK_OBJECT_ENDPOINT */, s, (o) => m._elk_get_fault(c.h, o, k, f)) !== 0) continue;
							faults.push({ kind: k, name: L.faults[k] === 'corrupt-pdu' ? 'corrupt' : L.faults[k],
								      percent: this.u32(f + L.fault.percent),
								      scheduled: this.u32(f + L.fault.schedule_count) > 0,
								      delay_ms: this.u32(f + (L.faults[k] === 'restart' ? L.fault.down_ms : L.fault.delay_ms)) });
						}
					});
					const metrics = this.scratch(32768, (b) => (m._elk_endpoint_metrics(c.h, s, b, 32768, 0), this.str(b)));
					let requests = 0;
					for (const [, n] of metrics.matchAll(/^elk_responses_total\{[^}]*\} (\d+)/gm)) requests += Number(n);
					return {
						index: servers.length,
						id: this.str(this.ptr(o + L.endpoint.name)),
						faults,
						transport: this.transportLabel(this.u32(o + L.endpoint.link), this.u32(o + L.endpoint.framing)),
						address: this.str(this.ptr(o + L.endpoint.address)) || '127.0.0.1',
						port: this.u16(o + L.endpoint.port),
						requests,
						connections: Number((metrics.match(/^elk_connections_active (\d+)/m) || [0, 0])[1]),
					};
				}));
			}
			for (const d of this.deviceNames(c.h)) {
				const info = this.describeDevice(c.h, d);
				devices.push(info);
				owners[info.unit] ??= c.node;
			}
			for (const name of this.listNames(c.h, 1 /* ELK_OBJECT_REMOTE */, 0)) {
				remotes.push(this.scratch(L.remote.size, (r) => {
					m._elk_remote_info(c.h, name, r);
					return {
						name: this.str(this.ptr(r + L.remote.name)),
						address: this.str(this.ptr(r + L.remote.address)),
						ok: this.u8(r + L.remote.ok) !== 0,
						error: this.str(r + L.remote.last_error),
					};
				}));
			}
		}
		return { servers, devices, remotes, owners };
	}

	describeDevice(h, d) {
		const { L, m } = this;
		const D = L.device;
		const info = this.scratch(D.size, (p) => {
			m._elk_device_info(h, d, p);
			const faults = [];
			this.scratch(L.fault.size, (f) => {
				for (let k = 0; k < L.faults.length; k++) {
					if (this.faultOwner(2 /* ELK_OBJECT_DEVICE */, d, (o) => m._elk_get_fault(h, o, k, f)) !== 0) continue;
					faults.push({ kind: k, name: L.faults[k], percent: this.u32(f + L.fault.percent),
						      scheduled: this.u32(f + L.fault.schedule_count) > 0,
						      delay_ms: this.u32(f + L.fault.delay_ms), code: this.u8(f + L.fault.modbus_exception) });
				}
			});
			return { name: this.str(this.ptr(p + D.name)), unit: this.u32(p + D.unit_id), faults };
		});
		info.servers = [];
		for (const id of this.endpointNames(h, d)) info.servers.push(this.str(id));
		info.points = [];
		this.scratch(L.point.size, (p) => this.scratch(L.value.size, (v) => {
			for (const point of this.pointNames(h, d)) {
				m._elk_point_info(h, d, point, p);
				if (this.u32(p + L.point.protocol) !== L.protocols.modbus) continue;
				const space = this.u32(p + L.point.space);
				const address = this.u32(p + L.point.address);
				m.HEAPU8.fill(0, v, v + L.value.size);
				const got = m._elk_device_read(h, d, this.ptr(p + L.point.name), v) === 0;
				info.points.push({ space, spaceName: L.spaces[space], address,
						   note: this.str(this.ptr(p + L.point.note)),
						   readOnly: this.u8(p + L.point.unwritable) !== 0,
						   value: got ? this.valueNumber(v) : 0 });
			}
		}));
		return info;
	}

	// A link and a framing as the page names a transport: "tcp" and "udp" for MBAP, else "rtu-tcp", "ascii-udp", ...
	transportLabel(link, framing) {
		const { L } = this;
		return L.framings[framing] === 'mbap' ? L.links[link] : `${L.framings[framing]}-${L.links[link]}`;
	}

	splitTransport(label) {
		const i = label.indexOf('-');
		return i < 0 ? [label, 'mbap'] : [label.slice(i + 1), label.slice(0, i)];
	}

	// The endpoint of the elk_client_options_t at o (as a C node passes it to elk_client_open).
	clientOptions(o) {
		const { L } = this;
		return { transport: this.transportLabel(this.u32(o + L.client.link), this.u32(o + L.client.framing)), host: this.str(this.ptr(o + L.client.address)) || '127.0.0.1',
			 port: this.u16(o + L.client.port) };
	}

	// One request from the page's own client: open, ask, close. Blocking is fine in the worker:
	// the runtime steps the servers while the call waits.
	request({ transport, host, port, unit, fc, address, count, value }) {
		const { L, m } = this;
		return this.text(host, (h) => this.scratch(L.client.size, (o) => this.scratch(4, (out) => {
			m.HEAPU8.fill(0, o, o + L.client.size);
			const [link, framing] = this.splitTransport(transport);
			m.HEAP32[(o + L.client.link) >> 2] = L.links.indexOf(link);
			m.HEAP32[(o + L.client.framing) >> 2] = L.framings.indexOf(framing);
			m.HEAP32[(o + L.client.address) >> 2] = h;
			m.HEAPU16[(o + L.client.port) >> 1] = port;
			m.HEAP32[(o + L.client.timeout_ms) >> 2] = 1000;
			if (m._elk_client_open(o, out) !== 0) throw new Error(this.str(m._elk_last_error(0)));
			const c = this.ptr(out);
			try {
				// One elk_client_read() or elk_client_write() of `count` values of one table: bits for the
				// coil and discrete tables, raw 16-bit registers for the others.
				const space = L.spaces.indexOf({ 1: 'coil', 2: 'discrete', 3: 'holding', 4: 'input', 5: 'coil', 6: 'holding' }[fc]);
				const bits = fc === 1 || fc === 2 || fc === 5;
				const write = fc >= 5;
				const n = write ? 1 : count;
				return this.scratch(L.target.size, (t) => this.scratch(L.value.size * n, (v) => {
					m.HEAPU8.fill(0, t, t + L.target.size);
					m.HEAPU8.fill(0, v, v + L.value.size * n);
					m.HEAP32[(t + L.target.device_protocol) >> 2] = L.protocols.modbus;
					m.HEAP32[(t + L.target.device_unit) >> 2] = unit;
					m.HEAP32[(t + L.target.protocol) >> 2] = L.protocols.modbus;
					m.HEAP32[(t + L.target.space) >> 2] = space;
					m.HEAP32[(t + L.target.address) >> 2] = address;
					m.HEAP32[(t + L.target.type) >> 2] = this.valueType[bits ? 'bool' : 'u16'];
					m.HEAP32[(t + L.target.count) >> 2] = n;
					if (write) {
						m.HEAP32[(v + L.value.type) >> 2] = this.valueType[bits ? 'bool' : 'u16'];
						if (bits) m.HEAPU8[v + L.value.value] = value ? 1 : 0;
						else m.HEAPU16[(v + L.value.value) >> 1] = value;
					}
					const result = write ? m._elk_client_write(c, t, v) : m._elk_client_read(c, t, v);
					if (result !== 0) throw new Error(this.str(m._elk_client_last_error(c)));
					return write ? [] : Array.from({ length: n }, (_, i) => this.valueNumber(v + i * L.value.size));
				}));
			} finally {
				m._elk_client_close(c);
			}
		})));
	}
}
