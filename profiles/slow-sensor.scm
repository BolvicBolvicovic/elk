; slow-sensor.scm - temperature sensor that sometimes answers late.
;
; About 30% of responses are delayed by 1.5 seconds. Use it to test client timeouts and retries.
; Other clients are not blocked while a response waits.
;
; Input register 0: temperature in 0.1 C (drifts between 20.0 and 25.0 C).

(endpoint "default-tcp"
  (transport tcp)
  (port 1502)
  (seed 7))     ; same seed = same sequence of late answers every run

(device "slow-temperature-sensor"
  (id (modbus 1))
  (fault (kind delay) (delay-ms 1500) (percent 30))

  (point "temperature" (id (modbus (input 0))) (note "Temperature (0.1 C)") readable (type s16) (ramp (from 200) (to 250) (step 1) (every-ms 2000) (mode bounce))))
