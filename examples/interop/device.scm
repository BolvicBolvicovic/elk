; Device used by pymodbus_interop.py. The script adds the (endpoint ...) line for each transport.
; Register map:
;   coils 0-15            all off, writable
;   discrete inputs 0-7   0 = on, others off
;   holding 0-9           holding 0 = 1234, others 0, writable
;   input 0-1             float32 230.5
;   holding 100-103       u64 0x0123456789ABCDEF
;   holding 104-107       s64 -123456789012
;   holding 108-111       float64 -1234.5678
;   holding 112-115       u64 0x0102030405060708, low-first (register order reversed)
;   holding 116-117       float32 230.5, byte-order little (BADC)
;   holding 118-119       float32 230.5, byte-order little + low-first (DCBA)
;   holding 120-123       s64 -2, byte-order little
;   holding 124-131       string "elk-sim", NUL padded, 8 registers
;   holding 140-143       string, 4 registers, empty, writable
;   input 10-13           string "ABCDEFGH", byte-order little
;   file 1, records 0-2   0x1234 0x5678 0x9ABC
;   FIFO pointer 5        values 1 2 3
;   function code 0x41    selector 01: fixed reply 04 DE AD BE EF; selector 02: holding 0-1 as
;                         byte count + 2 registers

(device
  "interop-test-device"
  (id (modbus 1))
  (vendor-name "elk")
  (product-code "interop")
  (major-minor-revision "1.0")
  (point "coil-0" (id (modbus (coil 0))) readable writable (count 16))
  (point "discrete-0" (id (modbus (discrete 0))) readable (static on))
  (point "discrete-1" (id (modbus (discrete 1))) readable (count 7))
  (point "holding-0" (id (modbus (holding 0))) readable writable (static 1234))
  (point "holding-1" (id (modbus (holding 1))) readable writable (count 9))
  (point "input-0" (id (modbus (input 0))) readable (type float32) (static 230.5))
  (point "holding-100" (id (modbus (holding 100))) readable writable (type u64) (static #x0123456789ABCDEF))
  (point "holding-104" (id (modbus (holding 104))) readable writable (type s64) (static -123456789012))
  (point "holding-108" (id (modbus (holding 108))) readable writable (type float64) (static -1234.5678))
  (point "holding-112" (id (modbus (holding 112))) readable writable (type u64) (word-order low-first) (static #x0102030405060708))
  (point "holding-116" (id (modbus (holding 116))) readable writable (type float32) (byte-order little) (static 230.5))
  (point "holding-118" (id (modbus (holding 118))) readable writable (type float32) (byte-order little) (word-order low-first) (static 230.5))
  (point "holding-120" (id (modbus (holding 120))) readable writable (type s64) (byte-order little) (static -2))
  (point "holding-124" (id (modbus (holding 124))) readable writable (type string) (length 8) (static "elk-sim"))
  (point "holding-140" (id (modbus (holding 140))) readable writable (type string) (length 4))
  (point "input-10" (id (modbus (input 10))) readable (type string) (length 4) (byte-order little) (static "ABCDEFGH"))
  (file 1 (record 0 #x1234 #x5678 #x9ABC))
  (fifo 5 (values 1 2 3))
  (function "vendor-test" (id (modbus #x41))
    (on (modbus "01") (reply "04 DE AD BE EF"))
    (on (modbus "02") (registers holding 0 2))))
