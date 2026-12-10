; io-module.scm - remote I/O block: 16 digital in, 16 digital out, 8 analog in, 4 analog out.
;
; Analog values are in microamps of a 4-20 mA loop (4000 = 4 mA, 20000 = 20 mA).
;
;   discrete 0-7    digital inputs, off      discrete 8-15  digital inputs, on
;   coil 0-15       digital outputs (writable)
;   input 0-7       analog inputs; channel 0 sweeps the full range, the rest are fixed
;   holding 0-3     analog outputs (writable)

(endpoint "default-tcp" (transport tcp) (port 1502))

(device "remote-io-module"
  (id (modbus 1))

  (point "discrete-0" (id (modbus (discrete 0))) readable (count 8) (static off))
  (point "discrete-8" (id (modbus (discrete 8))) readable (count 8) (static on))

  (point "coil-0" (id (modbus (coil 0))) readable writable (count 16) (static off))

  (point "input-0" (id (modbus (input 0))) readable (ramp (from 4000) (to 20000) (step 160) (every-ms 1000) (mode bounce)))
  (point "input-1" (id (modbus (input 1))) readable (count 7) (static 12000))

  (point "holding-0" (id (modbus (holding 0))) readable writable (count 4) (static 4000)))
