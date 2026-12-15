// Starting points. A playground is a list of nodes; each node is code in one language. Before the run,
// setup() describes what the node adds (devices and servers) and the playground builds it; while it
// runs, loop(ctx) is called every second with the context that was built (a client talks to the others).

const cDevice = `#include <elk.h>

/* The device is data: its points, the device, the server that serves it, and the whole description. */
static const elk_point_t points[] = {
	{
		.id = { .modbus = { .space = ELK_HOLDING, .address = 0 } },
		.name = "setpoint", .note = "Setpoint", .readable = true, .value.as_u16 = 42,
	},
	{
		.id = { .modbus = { .space = ELK_INPUT, .address = 0 } },
		.name = "level", .note = "Level", .readable = true, .kind = ELK_POINT_RAMP,
		.ramp = { .from = 0, .to = 100, .step = 5, .every_ms = 1000 },
	},
};

static const char* const server_ids[] = { "boiler" };

static const elk_device_options_t devices[] = {
	{
		.name = "boiler", .id = { .modbus = { .address = 2 } },
		.points = points, .point_count = 2,
		.endpoints = server_ids, .endpoint_count = 1,
	},
};

static const elk_endpoint_options_t servers[] = {
	{
		.id = "boiler", .transport = ELK_TRANSPORT_TCP, .address = "127.0.0.1", .port = 1510,
		.fd = -1, .data_bits = 8, .stop_bits = 1,
	},
};

static const elk_options_t options = {
	.devices = devices, .device_count = 1,
	.endpoints = servers, .endpoint_count = 1,
};

/* Runs before the run: return what this node adds. */
const elk_options_t* setup(void)
{
	return &options;
}
`;

const cClient = `#include <elk.h>
#include <stdio.h>

static elk_client_t* client;

/* This node adds nothing, so it has no setup(). Runs every second while the playground runs. */
void loop(elk_t* ctx)
{
	elk_client_options_t options = elk_client_options_defaults();
	elk_target_t setpoint_at = { .id.modbus = { ELK_HOLDING, 0 }, .type = ELK_TYPE_U16 };
	elk_target_t level_at = { .id.modbus = { ELK_INPUT, 0 }, .type = ELK_TYPE_U16 };
	elk_value_t setpoint;
	elk_value_t level;

	(void)ctx;
	options.port = 1510;
	if (!client && elk_client_open(&options, &client) != ELK_OK)
		return;
	if (elk_client_read(client, 2, &setpoint_at, &setpoint) == ELK_OK &&
	    elk_client_read(client, 2, &level_at, &level) == ELK_OK)
		printf("setpoint %u, level %u\\n", setpoint.value.as_u16, level.value.as_u16);
	else
		printf("read failed: %s\\n", elk_client_last_error(client));
}
`;

const pyDevice = `import elk


def log_write(access):
    print(f"a client wrote {list(access.values)} to holding {access.address}")


def setup():
    """Runs before the run: return what this node adds."""
    return elk.BuildDesc(
        devices=[elk.BuildDevice(
            name="chiller",
            ids=3,
            points=[
                {"space": "holding", "address": 0, "value": 7, "note": "Setpoint", "on_write": log_write},
                {"space": "input", "address": 0, "note": "Temperature",
                 "ramp": {"from": 0, "to": 50, "step": 1, "every_ms": 1000}},
            ],
            endpoints=["chiller"],
        )],
        endpoints=[elk.EndpointOptions(id="chiller", port=1520)],
    )
`;

const pyClient = `import elk

client = None


def loop(ctx):
    """This node adds nothing, so it has no setup(). Runs every second while the playground runs."""
    global client
    if client is None:
        client = elk.Client("tcp", port=1520, unit=3)
    setpoint = client.read("holding", 0, "u16")
    temperature = client.read("input", 0, "u16")
    print(f"setpoint {setpoint}, temperature {temperature}")
`;

export const templates = {
	c: { label: 'C device', name: 'device', source: cDevice },
	'c-client': { label: 'C client', lang: 'c', name: 'client', source: cClient },
	python: { label: 'Python device', name: 'device', source: pyDevice },
	'python-client': { label: 'Python client', lang: 'python', name: 'client', source: pyClient },
	scheme: {
		label: 'Scheme config',
		name: 'config',
		source: `(endpoint "plc" (transport tcp) (port 1502))

(device "sensor"
  (id (modbus 1))
  (endpoints "plc")
  (point "setpoint" (id (modbus (holding 0))) readable writable (static 42) (note "Setpoint"))
  (point "level" (id (modbus (input 0))) readable (sine (offset 50) (amplitude 5) (period-ms 10000)) (note "Level")))
`,
	},
};

export const examples = [
	{
		title: 'C device and client',
		nodes: [
			{ lang: 'c', name: 'boiler', source: cDevice },
			{ lang: 'c', name: 'client', source: cClient },
		],
	},
	{
		title: 'Python device and client',
		nodes: [
			{ lang: 'python', name: 'chiller', source: pyDevice },
			{ lang: 'python', name: 'client', source: pyClient },
		],
	},
	{
		title: 'Pump station',
		nodes: [{
			lang: 'scheme', name: 'pump station', source: `; A pump station on Modbus TCP, port 1502. Press Run, then read holding 0-1 with the client.
(endpoint "pump-tcp" (transport tcp) (port 1502))

(device "pump-station-1"
  (id (modbus 1))
  (endpoints "pump-tcp")
  (point "setpoint" (id (modbus (holding 0))) readable writable (static 42)
    (note "Flow the pump aims for"))
  (point "flow" (id (modbus (holding 1))) readable writable
    (ramp (from 0) (to 100) (step 10) (every-ms 1000) (mode wrap))
    (unit "m3/h") (note "Moves by itself; a client write freezes it"))
  (point "pressure" (id (modbus (input 0))) readable (type float32)
    (sine (offset 50) (amplitude 5) (period-ms 60000))
    (unit "bar") (note "Swings around 50"))
  (point "running" (id (modbus (coil 0))) readable writable (static 1)
    (note "1 while the pump runs"))
  (fault (kind delay) (delay-ms 150) (percent 5)))
`,
		}],
	},
	{
		title: 'Two transports',
		nodes: [{
			lang: 'scheme', name: 'plant', source: `; One device on TCP 1502, another on UDP 1503.
(endpoint "tcp" (transport tcp) (port 1502))
(endpoint "udp" (transport udp) (port 1503))

(device "tank" (id (modbus 1)) (endpoints "tcp")
  (point "level" (id (modbus (holding 0))) readable writable
    (ramp (from 0) (to 1000) (step 25) (every-ms 500))
    (unit "mm") (note "Fills and wraps")))

(device "valve" (id (modbus 2)) (endpoints "udp")
  (point "open" (id (modbus (coil 0))) readable writable (static 0)
    (note "1 opens the valve"))
  (point "position" (id (modbus (holding 0))) readable writable (static 30)
    (unit "%") (note "How far the valve is open")))
`,
		}],
	},
];
