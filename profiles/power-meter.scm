; power-meter.scm - generic three-phase electricity meter.
;
; A typical energy meter layout: measured values are read-only input registers,
; stored as 32-bit floats (2 registers each). Settings are holding registers.
; This is a generic example, not the register map of one specific vendor.
;
; Measured values (function code 04, float32, high word first):
;   0  Voltage L1 (V)      2  Voltage L2 (V)      4  Voltage L3 (V)
;   6  Current L1 (A)      8  Current L2 (A)     10  Current L3 (A)
;  12  Active power (W)   14  Frequency (Hz)     16  Power factor
;  18  Energy (kWh, counts up)
; Settings (function code 03/06/16):
;   0  CT ratio            1  Demand period (minutes)
; Bits:
;   coil 0      reset energy counter (writable)
;   discrete 0  phase-loss alarm

(endpoint "default-tcp" (transport tcp) (port 1502))

(device "three-phase-power-meter"
  (id (modbus 1))

  (point "input-0" (id (modbus (input 0))) readable (type float32) (ramp (from 228) (to 232) (step 0.5) (every-ms 2000) (mode bounce)))
  (point "input-2" (id (modbus (input 2))) readable (type float32) (ramp (from 229) (to 233) (step 0.5) (every-ms 2300) (mode bounce)))
  (point "input-4" (id (modbus (input 4))) readable (type float32) (ramp (from 227) (to 231) (step 0.5) (every-ms 2600) (mode bounce)))

  (point "input-6" (id (modbus (input 6))) readable (type float32) (ramp (from 4.0) (to 6.0) (step 0.1) (every-ms 1500) (mode bounce)))
  (point "input-8" (id (modbus (input 8))) readable (type float32) (ramp (from 4.2) (to 6.4) (step 0.1) (every-ms 1700) (mode bounce)))
  (point "input-10" (id (modbus (input 10))) readable (type float32) (ramp (from 3.8) (to 5.8) (step 0.1) (every-ms 1900) (mode bounce)))

  (point "input-12" (id (modbus (input 12))) readable (type float32) (ramp (from 2800) (to 3600) (step 50) (every-ms 1500) (mode bounce)))
  (point "input-14" (id (modbus (input 14))) readable (type float32) (ramp (from 49.95) (to 50.05) (step 0.01) (every-ms 3000) (mode bounce)))
  (point "input-16" (id (modbus (input 16))) readable (type float32) (static 0.97))
  (point "input-18" (id (modbus (input 18))) readable (type float32) (ramp (from 1000) (to 100000) (step 0.5) (every-ms 1000) (mode wrap)))

  (point "holding-0" (id (modbus (holding 0))) readable writable (static 1))
  (point "holding-1" (id (modbus (holding 1))) readable writable (static 15))

  (point "coil-0" (id (modbus (coil 0))) readable writable (static off))
  (point "discrete-0" (id (modbus (discrete 0))) readable (static off)))
