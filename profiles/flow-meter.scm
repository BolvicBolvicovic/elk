; flow-meter.scm - liquid flow meter with a totalizer.
;
; Input registers (read-only, float32 = 2 registers, high word first):
;   0  Flow rate (m3/h)        2  Fluid temperature (C)
;   4  Totalizer (m3, 32-bit unsigned integer, 2 registers)
; Bits:
;   coil 0      reset totalizer (writable)
;   discrete 0  empty-pipe alarm

(endpoint "default-tcp" (transport tcp) (port 1502))

(device "flow-meter"
  (id (modbus 1))

  (point "flow-rate" (id (modbus (input 0))) (unit "m3/h") readable (type float32) (ramp (from 10) (to 50) (step 0.5) (every-ms 1000) (mode bounce)))
  (point "fluid-temperature" (id (modbus (input 2))) (unit "C") readable (type float32) (ramp (from 14.5) (to 16.5) (step 0.1) (every-ms 4000) (mode bounce)))
  (point "totalizer" (id (modbus (input 4))) (unit "m3") (note "Totalizer, 32-bit unsigned") readable (type u32)     (ramp (from 0) (to 4000000000) (step 1) (every-ms 1000) (mode wrap)))

  (point "reset-totalizer" (id (modbus (coil 0))) (note "Write on to reset the totalizer") readable writable (static off))
  (point "empty-pipe" (id (modbus (discrete 0))) (note "Empty-pipe alarm") readable (static off)))
