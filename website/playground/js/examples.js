// Starting points. A playground is a list of nodes; each node is code in one language that adds
// devices and servers to the shared context (and, for clients, talks to them).

const cDevice = `#include <elk.h>
#include <stdio.h>

/* Runs once when you press Run: add devices and servers to the shared context. */
void setup(elk_t* ctx)
{
	elk_device_t*	dev = NULL;
	elk_endpoint_t*	server = NULL;
	elk_endpoint_options_t	options = elk_endpoint_options_defaults();
	elk_point_t		setpoint = { .id = { .modbus = { .space = ELK_HOLDING, .address = 0 } },
					     .value.as_u16 = 42, .note = "Setpoint", .name = "setpoint", .readable = true };
	elk_point_t		level = {
		.id = { .modbus = { .space = ELK_INPUT, .address = 0 } }, .kind = ELK_POINT_RAMP, .note = "Level",
		.ramp = { .from = 0, .to = 100, .step = 5, .every_ms = 1000 },
		.name = "level", .readable = true,
	};

	elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = 2 } }, "boiler", &dev);
	elk_device_add_point(dev, &setpoint);
	elk_device_add_point(dev, &level);
	elk_device_add_endpoint(dev, "boiler");
	options.id = "boiler";
	options.port = 1510;
	if (elk_endpoint_create(ctx, &options, &server) != ELK_OK)
		printf("cannot start the server: %s\\n", elk_last_error(ctx));
}
`;

const cClient = `#include <elk.h>
#include <stdio.h>

static elk_client_t* client;

/* Runs once when you press Run, after the nodes before it. */
void setup(elk_t* ctx)
{
	elk_client_options_t options = elk_client_options_defaults();

	(void)ctx;
	options.port = 1510;
	elk_client_open(&options, &client);
}

/* Runs every second while the playground runs. */
void tick(void)
{
	elk_target_t setpoint_at = { .id.modbus = { ELK_HOLDING, 0 }, .type = ELK_TYPE_U16 };
	elk_target_t level_at = { .id.modbus = { ELK_INPUT, 0 }, .type = ELK_TYPE_U16 };
	elk_value_t setpoint;
	elk_value_t level;

	if (elk_client_read(client, 2, &setpoint_at, &setpoint) == ELK_OK &&
	    elk_client_read(client, 2, &level_at, &level) == ELK_OK)
		printf("setpoint %u, level %u\\n", setpoint.value.as_u16, level.value.as_u16);
	else
		printf("read failed: %s\\n", elk_client_last_error(client));
}
`;

const pyDevice = `import elk


def setup(ctx):
    """Runs once when you press Run: add devices and servers to the shared context."""
    dev = ctx.add_device(3, "chiller")
    dev.add_point("holding", 0, value=7, note="Setpoint",
                  on_write=lambda access: print(f"a client wrote {list(access.values)} to holding {access.address}"))
    dev.add_point("input", 0, ramp={"from": 0, "to": 50, "step": 1, "every_ms": 1000}, note="Temperature")
    dev.add_endpoint("chiller")
    ctx.serve(id="chiller", port=1520)
`;

const pyClient = `import elk

client = None


def setup(ctx):
    """Runs once when you press Run, after the nodes before it."""
    global client
    client = elk.Client("tcp", port=1520, unit=3)


def tick():
    """Runs every second while the playground runs."""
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
