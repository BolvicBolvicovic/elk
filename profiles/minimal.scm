; minimal.scm - the smallest useful device.
;
; Run it:   ./elk profiles/minimal.scm
; Read it:  holding register 0 always returns 42.
;           holding register 1 counts 0, 10, 20 ... 100 and starts again, one step per second.

(endpoint "default-tcp"
  (transport tcp)
  (port 1502))

(device "minimal-example"
  (id (modbus 1))

  (point "answer" (id (modbus (holding 0))) (note "Always 42") readable writable (static 42))
  (point "sweep" (id (modbus (holding 1))) (note "Counts 0 to 100 in steps of 10") readable writable (ramp (from 0) (to 100) (step 10) (every-ms 1000) (mode wrap))))
