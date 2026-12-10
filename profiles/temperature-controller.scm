; temperature-controller.scm - single-loop temperature controller.
;
; Temperatures are whole numbers in tenths of a degree (215 = 21.5 C), signed.
;
; Input registers (read-only):
;   0  Process value (0.1 C)   drifts between 18.0 and 24.0 C
;   1  Output power (%)        moves between 0 and 100
; Holding registers (read/write):
;   0  Setpoint (0.1 C)
;   1  Mode: 0 = off, 1 = auto, 2 = manual
; Bits:
;   coil 0      run enable (writable)
;   discrete 0  high-temperature alarm
;   discrete 1  sensor-fault alarm

(endpoint "default-tcp" (transport tcp) (port 1502))

(device "temperature-controller"
  (id (modbus 1))

  (point "input-0" (id (modbus (input 0))) readable (type s16) (ramp (from 180) (to 240) (step 2) (every-ms 3000) (mode bounce)))
  (point "input-1" (id (modbus (input 1))) readable (type u16) (ramp (from 0)   (to 100) (step 5) (every-ms 2000) (mode bounce)))

  (point "holding-0" (id (modbus (holding 0))) readable writable (type s16) (static 210))
  (point "holding-1" (id (modbus (holding 1))) readable writable (static 1))

  (point "coil-0" (id (modbus (coil 0))) readable writable (static on))
  (point "discrete-0" (id (modbus (discrete 0))) readable (static off))
  (point "discrete-1" (id (modbus (discrete 1))) readable (static off)))
