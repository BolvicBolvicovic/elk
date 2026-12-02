// Smoke test of the WebAssembly sandbox: load Scheme configs in the page, start their servers, and
// talk Modbus TCP to them over the in-instance virtual network with raw requests. The second config
// also has a remote, so the library's own client runs over the same virtual network while the page
// drives the context. Run with `make wasm-test` (or `node tools/wasm_smoke.mjs` after `make wasm`).
import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { dirname, join } from 'node:path';
import createMogbusModule from '../build/wasm/mogbus.mjs';

const here = dirname(fileURLToPath(import.meta.url));
const module = await createMogbusModule({
	locateFile: (path) => join(here, '..', 'build', 'wasm', path),
});

const minimal = `
(server
  (mode tcp)
  (port 1502))

(device
  (name "Minimal example")
  (unit-id 1)
  (holding 0 (static 42)))
`;

// Two servers: the front device asks the PLC device behind a remote on every read, so the reply
// needs both servers and the stepwise client to advance.
const remote = `
(server (id "plc") (mode tcp) (port 1503))
(server (id "front") (mode tcp) (port 1502))
(remote "plc" (mode tcp) (host "127.0.0.1") (port 1503) (unit-id 1) (timeout-ms 500))

(device (name "PLC") (unit-id 1) (servers "plc")
  (input 0 (static 7)))

(device (name "front") (unit-id 1) (servers "front")
  (input 0 (static 0) (on-read (remote-read "plc" (input 0) (into self)))))
`;

// Copies a JS string into wasm memory; the caller frees the pointer.
function cstr(text) {
	const size = module.lengthBytesUTF8(text) + 1;
	const ptr = module._malloc(size);

	module.stringToUTF8(text, ptr, size);
	return ptr;
}

// Starts a context from config text and returns its handle.
function startContext(text) {
	const ctx = module._mb_create();

	assert.ok(ctx, 'context created');
	const cfg = cstr(text);

	try {
		assert.equal(module._mb_load_config(ctx, cfg), 0,
			`config loaded: ${module.UTF8ToString(module._mb_last_error(ctx))}`);
	} finally {
		module._free(cfg);
	}
	assert.equal(module._mb_server_start_all(ctx), 0, 'servers started');
	return ctx;
}

function connect(host, port) {
	const ptr = cstr(host);

	try {
		return module._mb_net_connect(ptr, port);
	} finally {
		module._free(ptr);
	}
}

// Reads one register (FC 03 or 04) and returns its value, stepping the context until the reply
// arrives. `steps` is how many no-block steps a single request may take.
function readRegister(ctx, fd, unit, fc, address) {
	const request = [0x00, 0x01, 0x00, 0x00, 0x00, 0x06, unit, fc,
		address >> 8, address & 0xff, 0x00, 0x01];
	const out = module._mb_buffer();

	module.HEAPU8.set(request, out);
	assert.equal(module._mb_net_send(fd, out, request.length), request.length, 'request sent');

	let readable = false;

	for (let i = 0; i < 50 && !readable; i++) {
		module._mb_step(ctx, 0);
		readable = module._mb_net_readable(fd) !== 0;
	}
	assert.ok(readable, 'server answered without blocking');
	assert.equal(module._mb_net_recv(fd, out, 256), 11, 'one register in the reply');
	return (module.HEAPU8[out + 9] << 8) | module.HEAPU8[out + 10];
}

// Scenario 1: config text, a config server and a page-side Modbus client.
{
	const ctx = startContext(minimal);

	assert.equal(module._mb_server_count(ctx), 1, 'one server in the config');
	const fd = connect('127.0.0.1', 1502);

	assert.ok(fd >= 0, 'page-side client connected');
	assert.equal(readRegister(ctx, fd, 1, 0x03, 0), 42, 'holding register 0 is the configured value');
	module._mb_net_close(fd);
	module._mb_stop(ctx);
	module._mb_step(ctx, 0);
	module._mb_destroy(ctx);
	assert.equal(connect('127.0.0.1', 1502), -1, 'the listener is gone');
}

// Scenario 2: two servers plus a remote; a read of the front device is answered first with its
// own value, then with the value the remote copied in on a later step.
{
	const ctx = startContext(remote);

	assert.equal(module._mb_server_count(ctx), 2, 'two servers in the config');
	const fd = connect('127.0.0.1', 1502);

	assert.ok(fd >= 0, 'page-side client connected');
	assert.equal(readRegister(ctx, fd, 1, 0x04, 0), 0, 'the front value starts empty');

	let value = 0;

	for (let i = 0; i < 20 && value !== 7; i++)
		value = readRegister(ctx, fd, 1, 0x04, 0);
	assert.equal(value, 7, 'the remote reply reached the front device');
	module._mb_net_close(fd);
	module._mb_stop(ctx);
	module._mb_step(ctx, 0);
	module._mb_destroy(ctx);
}

// Scenario 3: a UDP server, reached through a page-side datagram socket.
{
	const ctx = startContext(`
(server (mode udp) (port 1504))
(device (name "UDP") (unit-id 2) (holding 0 (static 9)))
`);
	const out = module._mb_buffer();
	const request = [0x00, 0x02, 0x00, 0x00, 0x00, 0x06, 2, 0x03, 0, 0, 0, 1];
	const host = cstr('127.0.0.1');
	const fd = module._mb_net_udp_open(host, 0);

	module._free(host);
	assert.ok(fd >= 0, 'page-side datagram socket opened');
	module.HEAPU8.set(request, out);
	const target = cstr('127.0.0.1');

	assert.equal(module._mb_net_udp_send(fd, target, 1504, out, request.length), request.length,
		'datagram sent');
	module._free(target);
	let readable = false;

	for (let i = 0; i < 50 && !readable; i++) {
		module._mb_step(ctx, 0);
		readable = module._mb_net_readable(fd) !== 0;
	}
	assert.ok(readable, 'UDP server answered');
	assert.equal(module._mb_net_udp_recv(fd, out, 256, 0, 0), 11, 'one register in the reply');
	assert.equal((module.HEAPU8[out + 9] << 8) | module.HEAPU8[out + 10], 9,
		'holding register 0 of the UDP device');
	module._mb_net_close(fd);
	module._mb_stop(ctx);
	module._mb_step(ctx, 0);
	module._mb_destroy(ctx);
}

module._mb_net_reset();
console.log('wasm smoke test: ok');
