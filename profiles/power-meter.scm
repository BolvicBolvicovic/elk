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

  (point "voltage-l1" (id (modbus (input 0))) (unit "V") readable (type float32) (ramp (from 228) (to 232) (step 0.5) (every-ms 2000) (mode bounce)))
  (point "voltage-l2" (id (modbus (input 2))) (unit "V") readable (type float32) (ramp (from 229) (to 233) (step 0.5) (every-ms 2300) (mode bounce)))
  (point "voltage-l3" (id (modbus (input 4))) (unit "V") readable (type float32) (ramp (from 227) (to 231) (step 0.5) (every-ms 2600) (mode bounce)))

  (point "current-l1" (id (modbus (input 6))) (unit "A") readable (type float32) (ramp (from 4.0) (to 6.0) (step 0.1) (every-ms 1500) (mode bounce)))
  (point "current-l2" (id (modbus (input 8))) (unit "A") readable (type float32) (ramp (from 4.2) (to 6.4) (step 0.1) (every-ms 1700) (mode bounce)))
  (point "current-l3" (id (modbus (input 10))) (unit "A") readable (type float32) (ramp (from 3.8) (to 5.8) (step 0.1) (every-ms 1900) (mode bounce)))

  (point "active-power" (id (modbus (input 12))) (unit "W") readable (type float32) (ramp (from 2800) (to 3600) (step 50) (every-ms 1500) (mode bounce)))
  (point "frequency" (id (modbus (input 14))) (unit "Hz") readable (type float32) (ramp (from 49.95) (to 50.05) (step 0.01) (every-ms 3000) (mode bounce)))
  (point "power-factor" (id (modbus (input 16))) readable (type float32) (static 0.97))
  (point "energy" (id (modbus (input 18))) (unit "kWh") (note "Counts up") readable (type float32) (ramp (from 1000) (to 100000) (step 0.5) (every-ms 1000) (mode wrap)))

  (point "ct-ratio" (id (modbus (holding 0))) (note "Current transformer ratio") readable writable (static 1))
  (point "demand-period" (id (modbus (holding 1))) (unit "min") readable writable (static 15))

  (point "reset-energy" (id (modbus (coil 0))) (note "Write on to reset the energy counter") readable writable (static off))
  (point "phase-loss" (id (modbus (discrete 0))) (note "Phase-loss alarm") readable (static off)))
