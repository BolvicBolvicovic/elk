; pump-station.scm - the pump station of step 1 with live values and a process behind them.
; Machines address values by table and address, so the comments below say which point is meant.

(endpoint "tcp" (transport tcp) (port 1502) (seed 7)
  (http (port 9102) (control on)))

(device "pump-station"
  (id (modbus 1))
  (note "A tank, one pump and their alarms, as the SCADA of the site sees them")

  ; Holding registers, coil and discrete inputs: as in step 1.
  (point "level-setpoint" (id (modbus (holding 0))) readable writable (type float32) (static 2.5)
    (unit "m") (note "level the pump holds in auto mode (registers 0 and 1)"))
  (point "mode" (id (modbus (holding 2))) readable writable (type u16) (static 1)
    (range (min 0) (max 2)) (note "0 off, 1 auto, 2 manual"))
  (point "site-name" (id (modbus (holding 10))) readable (type string) (length 8) (static "NORTH-01")
    (note "8 registers of two characters, read-only"))
  (point "run-command" (id (modbus (coil 0))) readable writable
    (note "starts and stops the pump in manual mode"))
  (point "high-level-alarm" (id (modbus (discrete 0))) readable
    (note "set by the alarms machine"))
  (point "low-level-alarm" (id (modbus (discrete 1))) readable
    (note "set by the alarms machine"))
  (point "pump-running" (id (modbus (discrete 2))) readable
    (note "set by the pump machine"))

  ; Tank level and pump run time: the pump machine below writes them.
  (point "tank-level" (id (modbus (input 0))) readable (type float32) (static 2.5)
    (unit "m") (note "written by the pump machine"))
  (point "run-seconds" (id (modbus (input 10))) readable (type u32) (static 0)
    (unit "s") (note "written by the pump machine"))

  ; 40 plus or minus 6 over a two-minute period, with some random noise.
  (point "outflow" (id (modbus (input 2))) readable (type float32)
    (sine (offset 40) (amplitude 6) (period-ms 120000))
    (noise (amplitude 0.8) (every-ms 500) (distribution gaussian))
    (unit "m3/h"))

  ; Heads for 12.0 A (120) while "pump-running" is on and back to 0 when it is off, closing 63%
  ; of the gap every 1.5 seconds.
  (point "motor-current" (id (modbus (input 4))) readable (type u16)
    (lag (target (discrete 2)) (tau-ms 1500) (gain 120))
    (noise (amplitude 2) (every-ms 250))
    (note "tenths of an ampere"))

  (point "wall-clock" (id (modbus (input 20))) readable (type u32) (clock unix)
    (note "registers 20 and 21"))

  ; The pump. The tank gains 2 cm per second while the pump is stopped and loses 4 cm per
  ; second while it runs. (elapsed-ms) is the time since the machine last ran.
  (machine pump
    (initial stopped)
    (var seconds 0)

    (state stopped
      (on-enter (set! (discrete 2) #f))                 ; pump-running
      (on-tick (set! (input 0)                          ; tank-level
                     (min 5 (+ (input 0) (/ (* 0.02 (elapsed-ms)) 1000))))))
    (state running
      (on-enter (set! (discrete 2) #t))
      (on-tick (set! (input 0) (max 0 (- (input 0) (/ (* 0.04 (elapsed-ms)) 1000))))
               (set! seconds (+ seconds (/ (elapsed-ms) 1000)))
               (set! (input 10) seconds)))              ; run-seconds

    ; Start: auto mode (mode 1) and the level above setpoint + 0.3 m, or manual mode (mode 2)
    ; and the run command on. Here (holding 2) is mode, (holding 0) level-setpoint, (input 0)
    ; tank-level and (coil 0) run-command.
    (transition stopped running
      (when (or (and (= (holding 2) 1) (> (input 0) (+ (holding 0) 0.3)))
                (and (= (holding 2) 2) (coil 0)))))
    ; Stop: mode off, or auto mode and the level below setpoint - 0.3 m, or manual mode and
    ; the run command off.
    (transition running stopped
      (when (or (= (holding 2) 0)
                (and (= (holding 2) 1) (< (input 0) (- (holding 0) 0.3)))
                (and (= (holding 2) 2) (not (coil 0)))))))

  ; The alarms: high above 4 m, low below 1 m.
  (machine alarms
    (initial watching)
    (state watching
      (on-tick (set! (discrete 0) (> (input 0) 4))      ; high-level-alarm, tank-level
               (set! (discrete 1) (< (input 0) 1)))))  ; low-level-alarm
  ; One answer in fifty arrives 800 ms late, like a busy PLC.
  (fault (kind delay) (delay-ms 800) (percent 2)))
