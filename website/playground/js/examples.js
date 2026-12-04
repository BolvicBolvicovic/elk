// Starting points. A playground is a list of nodes; each node is code in one language that adds
// devices and servers to the shared context (and, for clients, talks to them).

export const templates = {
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
