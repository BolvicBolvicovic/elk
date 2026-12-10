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

  (point "input-0" (id (modbus (input 0))) readable (static 1))
  (point "input-1" (id (modbus (input 1))) readable (ramp (from 0) (to 5000) (step 250) (every-ms 500) (mode hold)))
  (point "input-2" (id (modbus (input 2))) readable (ramp (from 0) (to 120)  (step 6)   (every-ms 500) (mode hold)))
  (point "input-3" (id (modbus (input 3))) readable (static 5400))
  (point "input-4" (id (modbus (input 4))) readable (ramp (from 350) (to 520) (step 5) (every-ms 5000) (mode bounce)))
  (point "input-5" (id (modbus (input 5))) readable (type u32) (ramp (from 0) (to 4000000000) (step 10) (every-ms 1000) (mode wrap)))

  (point "holding-0" (id (modbus (holding 0))) readable writable (static 0))
  (point "holding-1" (id (modbus (holding 1))) readable writable (static 5000))
  (point "holding-2" (id (modbus (holding 2))) readable (static 0))

  (point "coil-0" (id (modbus (coil 0))) readable writable (static on))
  (point "coil-1" (id (modbus (coil 1))) readable writable (static off))
  (point "discrete-0" (id (modbus (discrete 0))) readable (static on))
  (point "discrete-1" (id (modbus (discrete 1))) readable (static off)))
