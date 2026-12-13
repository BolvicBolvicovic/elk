; multi-endpoint.scm - several servers in one file, running together.
;
; Run it:   ./elk profiles/multi-endpoint.scm
;
; Three servers, each named with (id ...). A device lists the servers that serve it with
; (endpoints ...), so one device can be reached over several transports at once.
;
;   plant   Modbus TCP on 127.0.0.1:1502        unit 1 (meter)
;   gateway RTU-over-TCP on 127.0.0.1:1503      unit 1 (meter) again, with RTU framing
;   legacy  Modbus UDP on 127.0.0.1:1502        unit 2 (sensor) only
;
; Unit ids only have to be unique per server. TCP and UDP use separate port spaces, so "plant"
; and "legacy" may share 1502. Both transports of unit 1 show the same registers.
;
; Holding register 0 of the meter is the setpoint (write it from either transport and read it
; back from the other). The sensor's input 0 is a ramp.

(endpoint
  "plant"
  (transport tcp)
  (port 1502))

(endpoint
  "gateway"
  (transport rtu-tcp)
  (port 1503))

(endpoint
  "legacy"
  (transport udp)
  (port 1502))

(device "meter"
  (id (modbus 1))
  (endpoints "plant" "gateway")
  (point "setpoint" (id (modbus (holding 0))) (note "Write it from either transport") readable writable (static 100))
  (point "reading" (id (modbus (input 0))) (note "Counts 0 to 100 in steps of 5") readable (ramp (from 0) (to 100) (step 5) (every-ms 1000) (mode wrap))))

(device "udp-sensor"
  (id (modbus 2))
  (endpoints "legacy")
  (point "reading" (id (modbus (input 0))) (note "Climbs from 200 to 300 and back") readable (ramp (from 200) (to 300) (step 10) (every-ms 1000) (mode bounce))))
