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

  (point "input-0" (id (modbus (input 0))) readable (type float32) (ramp (from 10) (to 50) (step 0.5) (every-ms 1000) (mode bounce)))
  (point "input-2" (id (modbus (input 2))) readable (type float32) (ramp (from 14.5) (to 16.5) (step 0.1) (every-ms 4000) (mode bounce)))
  (point "input-4" (id (modbus (input 4))) readable (type u32)     (ramp (from 0) (to 4000000000) (step 1) (every-ms 1000) (mode wrap)))

  (point "coil-0" (id (modbus (coil 0))) readable writable (static off))
  (point "discrete-0" (id (modbus (discrete 0))) readable (static off)))
