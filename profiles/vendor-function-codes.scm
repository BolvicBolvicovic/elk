; vendor-function-codes.scm - a generic vendor-style device with user-defined function codes.
;
; Register map:
;   holding 0     status word, 1 = ready
;   holding 1     serial number, high word
;   holding 2     serial number, low word
;   holding 3     setpoint (writable)
;   input 0-1     process value and supply voltage, 0.1 units
;   coil 0        output (writable)
;
; User-defined function codes (request data = the bytes after the function code):
;   0x41 "Vendor info"     data 01 -> fixed reply 04 56 45 4E 44 (byte count 4, "VEND")
;                          data 02 -> byte count + holding 0-2 (status, serial number)
;                          data 03 -> byte count + input 0-1 (live values)
;                          data 04 -> echo of the request data
;                          anything else -> exception 03
;   0x64 "Vendor service"  data 00 00 -> reply 00 01 (acknowledged)
;                          data 00 FF -> exception 04 (device failure)
;                          data 7E    -> no response at all
;                          anything else -> exception 03
;
; Try it with a client that can send raw PDUs, or see examples/interop/pymodbus_interop.py.

(endpoint "default-tcp" (transport tcp) (port 1502))

(device "vendor-device"
  (id (modbus 1))

  (point "status" (id (modbus (holding 0))) (note "Status word, 1 = ready") readable writable (static 1))
  (point "serial-high" (id (modbus (holding 1))) (note "Serial number, high word") readable writable (static #x0012))
  (point "serial-low" (id (modbus (holding 2))) (note "Serial number, low word") readable writable (static #x3456))
  (point "setpoint" (id (modbus (holding 3))) readable writable (static 500))
  (point "process-value" (id (modbus (input 0))) (note "Process value (0.1 units)") readable (ramp (from 200) (to 300) (step 1) (every-ms 1000) (mode bounce)))
  (point "supply-voltage" (id (modbus (input 1))) (note "Supply voltage (0.1 units)") readable (static 2400))
  (point "output" (id (modbus (coil 0))) readable writable (static off))

  (function "vendor-info" (id (modbus #x41))
    (on (modbus "01") (reply "04 56 45 4E 44"))
    (on (modbus "02") (registers holding 0 3))
    (on (modbus "03") (registers input 0 2))
    (on (modbus "04") (echo)))

  (function "vendor-service" (id (modbus #x64))
    (on (modbus "00 00") (reply "00 01"))
    (on (modbus "00 FF") (exception 4))
    (on (modbus "7E") (no-response))))
