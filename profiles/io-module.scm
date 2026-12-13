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

  (point "inputs-low" (id (modbus (discrete 0))) (note "Digital inputs 0 to 7, off") readable (count 8) (static off))
  (point "inputs-high" (id (modbus (discrete 8))) (note "Digital inputs 8 to 15, on") readable (count 8) (static on))

  (point "outputs" (id (modbus (coil 0))) (note "Digital outputs 0 to 15") readable writable (count 16) (static off))

  (point "analog-in-0" (id (modbus (input 0))) (unit "uA") (note "Analog input 0, sweeps 4 to 20 mA") readable (ramp (from 4000) (to 20000) (step 160) (every-ms 1000) (mode bounce)))
  (point "analog-in-rest" (id (modbus (input 1))) (unit "uA") (note "Analog inputs 1 to 7, fixed at 12 mA") readable (count 7) (static 12000))

  (point "analog-out" (id (modbus (holding 0))) (unit "uA") (note "Analog outputs 0 to 3") readable writable (count 4) (static 4000)))
