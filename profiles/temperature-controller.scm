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

  (point "process-value" (id (modbus (input 0))) (note "Process value (0.1 C)") readable (type s16) (ramp (from 180) (to 240) (step 2) (every-ms 3000) (mode bounce)))
  (point "output-power" (id (modbus (input 1))) (unit "%") readable (type u16) (ramp (from 0)   (to 100) (step 5) (every-ms 2000) (mode bounce)))

  (point "setpoint" (id (modbus (holding 0))) (note "Setpoint (0.1 C)") readable writable (type s16) (static 210))
  (point "mode" (id (modbus (holding 1))) (note "0 = off, 1 = auto, 2 = manual") readable writable (static 1))

  (point "run-enable" (id (modbus (coil 0))) readable writable (static on))
  (point "high-temperature" (id (modbus (discrete 0))) (note "High-temperature alarm") readable (static off))
  (point "sensor-fault" (id (modbus (discrete 1))) (note "Sensor-fault alarm") readable (static off)))
