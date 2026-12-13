; rtu-udp.scm - Modbus RTU frames carried one per UDP datagram.
;
; Run it:   ./elk profiles/rtu-udp.scm
; Read it:  send a UDP datagram to 127.0.0.1:1502 holding one RTU frame ([addr][PDU][CRC lo hi]),
;           e.g. read holding register 0 of unit 1: 01 03 00 00 00 01 84 0A
;           The reply comes back as one datagram to the sender's address. Bad CRC, unknown
;           unit and unit 0 (broadcast) get no reply; there is no frame-gap timing.
; Faults apply as in rtu-tcp, except disconnect (no connection).

(endpoint "default-rtu-udp"
  (transport rtu-udp)
  (port 1502))

(device "rtu-udp-example"
  (id (modbus 1))

  (point "answer" (id (modbus (holding 0))) (note "Always 42") readable writable (static 42))
  (point "sweep" (id (modbus (holding 1))) (note "Counts 0 to 100 in steps of 10") readable writable (ramp (from 0) (to 100) (step 10) (every-ms 1000) (mode wrap)))

  (fault (kind delay) (delay-ms 50) (percent 10)))
