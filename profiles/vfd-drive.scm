; vfd-drive.scm - variable frequency drive for a motor.
;
; The drive "accelerates" after start-up: output frequency and current climb and then hold.
; Units: frequency in 0.01 Hz (5000 = 50.00 Hz), current in 0.1 A, voltage in 0.1 V,
; temperature in 0.1 C.
;
; Input registers (read-only):
;   0  Status word              1  Output frequency (0.01 Hz)   2  Motor current (0.1 A)
;   3  DC bus voltage (0.1 V)   4  Drive temperature (0.1 C)
;   5-6  Energy counter (32-bit, high word first)
; Holding registers (read/write):
;   0  Control word             1  Frequency setpoint (0.01 Hz)
;   2  Fault code (read-only: a client write gets exception 02)
; Bits:
;   coil 0 run command   coil 1 fault reset
;   discrete 0 running   discrete 1 fault active

(endpoint "default-tcp" (transport tcp) (port 1502))

(device "variable-frequency-drive"
  (id (modbus 1))

  (point "status-word" (id (modbus (input 0))) readable (static 1))
  (point "output-frequency" (id (modbus (input 1))) (unit "0.01 Hz") readable (ramp (from 0) (to 5000) (step 250) (every-ms 500) (mode hold)))
  (point "motor-current" (id (modbus (input 2))) (unit "0.1 A") readable (ramp (from 0) (to 120)  (step 6)   (every-ms 500) (mode hold)))
  (point "dc-bus-voltage" (id (modbus (input 3))) (unit "0.1 V") readable (static 5400))
  (point "drive-temperature" (id (modbus (input 4))) (unit "0.1 C") readable (ramp (from 350) (to 520) (step 5) (every-ms 5000) (mode bounce)))
  (point "energy-counter" (id (modbus (input 5))) (note "32-bit, high word first") readable (type u32) (ramp (from 0) (to 4000000000) (step 10) (every-ms 1000) (mode wrap)))

  (point "control-word" (id (modbus (holding 0))) readable writable (static 0))
  (point "frequency-setpoint" (id (modbus (holding 1))) (unit "0.01 Hz") readable writable (static 5000))
  (point "fault-code" (id (modbus (holding 2))) (note "Read-only: a client write gets exception 02") readable (static 0))

  (point "run" (id (modbus (coil 0))) (note "Run command") readable writable (static on))
  (point "fault-reset" (id (modbus (coil 1))) readable writable (static off))
  (point "running" (id (modbus (discrete 0))) readable (static on))
  (point "fault-active" (id (modbus (discrete 1))) readable (static off)))
