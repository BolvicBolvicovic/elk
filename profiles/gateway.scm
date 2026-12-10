; A transparent gateway: every request to unit 5 on port 1502 is forwarded to unit 1 of a real
; PLC (here 127.0.0.1:1503) for every function code, and the PLC's reply goes back. The faults of the
; gateway device still apply to the replies. Every server mode forwards.
; Try: mbpoll -a 5 -t 4 -r 1 -p 1502 127.0.0.1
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
  "plc-gateway"
  (id (modbus 5))
  (gateway "plc" (unit-id 1)))
