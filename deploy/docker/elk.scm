; Container default config: Modbus TCP on every interface, port 1502.
;
; The built-in default binds 127.0.0.1, which a published container port cannot reach, so the
; container binds 0.0.0.0. Publish the port to loopback (-p 127.0.0.1:1502:1502) unless remote
; clients are meant to connect. The first device's unit id is what `elk --health` probes.
; The HTTP endpoint on 9102 serves /healthz, /readyz and /metrics (Prometheus).
;
; Mount your own file over /etc/elk/elk.scm, or pass another path as the container command.

(endpoint "container-tcp"
  (transport tcp)
  (port 1502)
  (address "0.0.0.0")
  (idle-timeout-ms 60000)
  (http (port 9102) (address "0.0.0.0")))

(device "container-example"
  (id (modbus 1))

  (point "holding-0" (id (modbus (holding 0))) (static 42) unwritable)
  (point "holding-1" (id (modbus (holding 1))) (ramp (from 0) (to 100) (step 10) (every-ms 1000) (mode wrap)) unwritable))
