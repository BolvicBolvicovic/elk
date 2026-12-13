; energy-meter.scm - revenue-style energy meter with a 64-bit counter and text registers.
;
; Shows the register layouts real meters use beyond plain float32: a 64-bit integer energy
; counter, a float64, a byte-swapped float32 (BADC) and ASCII strings. This is a generic
; example, not the register map of one specific vendor.
;
; Input registers (function code 04):
;   0-3    Total active energy (Wh)   u64, counts up, high word first
;   4-7    Active power (W)           float64, high word first
;   8-9    Voltage L1 (V)             float32, byte-swapped (BADC: bytes B A D C)
;   10-11  Current L1 (A)             float32, byte-swapped (BADC)
;   20-27  Serial number              string, 8 registers (16 bytes), NUL padded
;   28-35  Model name                 string, 8 registers (16 bytes), space padded
; Holding registers (function code 03/06/16):
;   0      CT ratio
;   1      Firmware version (0x0102), read-only: a client write gets exception 02
; Bits:
;   coil 0      reset energy counter (writable)
;
; Decode BADC by swapping the two bytes of every register, then reading a normal big-endian
; float32. See docs/user/config/points/byte-order.md for the byte-order and word-order table.

(endpoint "default-tcp" (transport tcp) (port 1502))

(device "energy-meter"
  (id (modbus 1))

  (point "total-energy" (id (modbus (input 0))) (unit "Wh") (note "Total active energy, 64-bit counter") readable (type u64) (ramp (from 12345678900) (to 12345999900) (step 10) (every-ms 1000) (mode wrap)))
  (point "active-power" (id (modbus (input 4))) (unit "W") (note "Active power, float64") readable (type float64) (ramp (from 2800.5) (to 3600.25) (step 12.75) (every-ms 1500) (mode bounce)))
  (point "voltage-l1" (id (modbus (input 8))) (unit "V") (note "Voltage L1, byte-swapped float32 (BADC)") readable (type float32) (byte-order little)
    (ramp (from 228) (to 232) (step 0.5) (every-ms 2000) (mode bounce)))
  (point "current-l1" (id (modbus (input 10))) (unit "A") (note "Current L1, byte-swapped float32 (BADC)") readable (type float32) (byte-order little)
    (ramp (from 4.0) (to 6.0) (step 0.1) (every-ms 1500) (mode bounce)))
  (point "serial-number" (id (modbus (input 20))) (note "Serial number, NUL padded") readable (type string) (length 8) (static "EM3-2026-000417"))
  (point "model-name" (id (modbus (input 28))) (note "Model name, space padded") readable (type string) (length 8) (padding space) (static "EM-100 3P"))

  (point "ct-ratio" (id (modbus (holding 0))) (note "Current transformer ratio") readable writable (static 1))
  (point "firmware-version" (id (modbus (holding 1))) (note "Read-only: a client write gets exception 02") readable (static #x0102))
  (point "reset-energy" (id (modbus (coil 0))) (note "Write on to reset the energy counter") readable writable (static off)))
