; A slave in front of a real PLC: tests talk to elk, elk is the master of the PLC.
; Writes of the test reach the PLC, the PLC's input shows up here, and the link state is a
; point the test can read. Every fault of elk still applies on this (slave) side.
;
; Register map (unit 1, tests connect to 127.0.0.1:1502):
;   coil 0     start button: a write is forwarded to coil 0 of the PLC
;   holding 0  setpoint: a write is forwarded to holding 0 of the PLC
;   input 0    the PLC's input 0, as of the last reply (a read asks the PLC again)
;   coil 8     link ok: the last request to the PLC got a reply
;   holding 8  seconds since the PLC last answered (65535 = never)
; Try: mbpoll -a 1 -t 0 -r 1 -p 1502 127.0.0.1 1   (then read input 1, coil 9 and holding 9)
(remote "plc"
  (transport tcp)
  (address "127.0.0.1")
  (port 1503)
  (unit-id 1)
  (timeout-ms 500)
  (retries 1))

(endpoint "default-tcp"
  (transport tcp)
  (port 1502))

(device
  "plc-front"
  
  (id (modbus 1))

  (point "coil-0" (id (modbus (coil 0))) readable writable (static #f)
    (on-write (remote-write "plc" (coil 0) self)))

  (point "holding-0" (id (modbus (holding 0))) readable writable (static 0)
    (on-write (remote-write "plc" (holding 0) self)))

  (point "input-0" (id (modbus (input 0))) readable (type u16) (static 0)
    (on-read (remote-read "plc" (input 0) (into self))))

  (point "coil-8" (id (modbus (coil 8))) readable writable (static #f)
    (on-read (set! self (remote-ok? "plc"))))

  (point "holding-8" (id (modbus (holding 8))) readable writable (static 65535)
    (on-read (set! self (min 65535 (floor (/ (remote-age-ms "plc") 1000)))))))
