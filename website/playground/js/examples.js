// Starting points. A playground is a list of nodes; each node is code in one language that adds
// devices and servers to the shared context (and, for clients, talks to them).

const cDevice = `#include <mogbus.h>
#include <stdio.h>

/* Runs once when you press Run: add devices and servers to the shared context. */
void setup(mogbus_t* ctx)
{
	mogbus_device_t*	dev = NULL;
	mogbus_server_t*	server = NULL;
	mogbus_server_options_t	options = mogbus_server_options_defaults();
	mogbus_point_t		setpoint = { .space = MOGBUS_HOLDING, .address = 0, .value = 42, .note = "Setpoint" };
	mogbus_point_t		level = {
		.space = MOGBUS_INPUT, .address = 0, .kind = MOGBUS_POINT_RAMP, .note = "Level",
		.ramp = { .from = 0, .to = 100, .step = 5, .every_ms = 1000 },
	};

	mogbus_add_device(ctx, 2, "Boiler", &dev);
	mogbus_device_add_point(dev, &setpoint);
	mogbus_device_add_point(dev, &level);
	mogbus_device_add_server(dev, "boiler");
	options.id = "boiler";
	options.port = 1510;
	if (mogbus_server_create(ctx, &options, &server) != MOGBUS_OK)
		printf("cannot start the server: %s\\n", mogbus_last_error(ctx));
}
`;

const cClient = `#include <mogbus.h>
#include <stdio.h>

static mogbus_client_t* client;

/* Runs once when you press Run, after the nodes before it. */
void setup(mogbus_t* ctx)
{
	mogbus_client_options_t options = mogbus_client_options_defaults();

	(void)ctx;
	options.port = 1510;
	mogbus_client_open(&options, &client);
}

/* Runs every second while the playground runs. */
void tick(void)
{
	uint16_t value[2] = { 0 };

	if (mogbus_client_read_holding_registers(client, 2, 0, 1, value) == MOGBUS_OK &&
	    mogbus_client_read_input_registers(client, 2, 0, 1, value + 1) == MOGBUS_OK)
		printf("setpoint %u, level %u\\n", value[0], value[1]);
	else
		printf("read failed: %s\\n", mogbus_client_last_error(client));
}
`;

const pyDevice = `import mogbus


def setup(ctx):
    """Runs once when you press Run: add devices and servers to the shared context."""
    dev = ctx.add_device(3, "Chiller")
    dev.add_point("holding", 0, value=7, note="Setpoint")
    dev.add_point("input", 0, ramp={"from": 0, "to": 50, "step": 1, "every_ms": 1000}, note="Temperature")
    dev.set_written_hook(lambda access: print(f"a client wrote {list(access.values)} to holding {access.address}"))
    dev.add_server("chiller")
    ctx.serve(id="chiller", port=1520)
`;

const pyClient = `import mogbus

client = None


def setup(ctx):
    """Runs once when you press Run, after the nodes before it."""
    global client
    client = mogbus.Client("tcp", port=1520, unit=3)


def tick():
    """Runs every second while the playground runs."""
    setpoint = client.read_holding_registers(0, 1)[0]
    temperature = client.read_input_registers(0, 1)[0]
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
		source: `(server (id "plc") (mode tcp) (port 1502))

(device
  (name "Sensor")
  (unit-id 1)
  (servers "plc")
  (holding 0 (static 42) (note "Setpoint"))
  (input 0 (sine (offset 50) (amplitude 5) (period-ms 10000)) (note "Level")))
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
(server (mode tcp) (port 1502))

(device
  (name "Pump Station #1")
  (unit-id 1)
  (holding 0 (static 42) (note "Setpoint"))
  (holding 1 (ramp (from 0) (to 100) (step 10) (every-ms 1000) (mode wrap)) (note "Flow"))
  (input 0 (type float32) (sine (offset 50) (amplitude 5) (period-ms 60000)) (note "Pressure"))
  (coil 0 (static 1) (note "Running"))
  (fault (kind delay) (delay-ms 150) (percent 5)))
`,
		}],
	},
	{
		title: 'Two transports',
		nodes: [{
			lang: 'scheme', name: 'plant', source: `; One device on TCP 1502, another on UDP 1503.
(server (id "tcp") (mode tcp) (port 1502))
(server (id "udp") (mode udp) (port 1503))

(device (name "Tank") (unit-id 1) (servers "tcp")
  (holding 0 (ramp (from 0) (to 1000) (step 25) (every-ms 500)) (note "Level")))

(device (name "Valve") (unit-id 2) (servers "udp")
  (coil 0 (static 0) (note "Open"))
  (holding 0 (static 30) (note "Position %")))
`,
		}],
	},
];
