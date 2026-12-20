; mqtt-broker.scm - one device served over Modbus TCP and by an MQTT broker at the same time.
;
; Run it:   ./elk profiles/mqtt-broker.scm
;
; Two servers share the device:
;
;   plant   Modbus TCP on 127.0.0.1:1502     unit 1
;   broker  MQTT broker on 127.0.0.1:1883    topics below "boiler/"
;
; A client that subscribes to the broker gets the current value of the points it matches (as retained
; messages) and then every change; a client that publishes to a topic writes the point, as a Modbus client
; writes a register. The topic of a point is the device prefix and the point topic, without the leading "/":
;
;   boiler/temperature   float32  ramps between 40 and 80 (also Modbus holding 0-1)
;   boiler/setpoint      u16      writable from both protocols (also Modbus holding 2)
;   boiler/running       bool     only over MQTT: Modbus clients never see it
;   boiler/serial        string   read-only
;
; Try it with any MQTT client, for example:
;   mosquitto_sub -h 127.0.0.1 -t 'boiler/#' -v
;   mosquitto_pub -h 127.0.0.1 -t boiler/setpoint -m 75
;
; To ask for a login, write (mqtt (username "operator") (password "s3cret")) in place of (mqtt) below;
; add (tls ...) to serve MQTT over TLS (the port is then 8883).

(endpoint "plant" (port 1502))

(endpoint "broker" (mqtt))

(device "boiler"
  (id (modbus 1) (mqtt "/boiler"))
  (endpoints "plant" "broker")

  (point "temperature" (id (modbus (holding 0)) (mqtt "/temperature")) (unit "degC") (type float32)
    (ramp (from 40) (to 80) (step 0.5) (every-ms 1000) (mode bounce)))
  (point "setpoint" (id (modbus (holding 2)) (mqtt "/setpoint")) (unit "degC") (static 60))
  (point "running" (id (mqtt "/running")) (type bool) (static on))
  (point "serial" (id (mqtt "/serial")) (type string) (length 4) (static "B-100") (access read-only)))
