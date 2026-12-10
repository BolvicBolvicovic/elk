; motor.scm - a motor driven by a scripted state machine.
; See docs/user/config/machines/machine.md.
;
; Bits:
;   coil 0     run command (client writes this)
;   coil 1     fault reset (client writes this)
;   discrete 0 running (machine writes this)
; Registers:
;   input 0    current speed (machine writes this)
;   holding 0  speed limit (client writes this)

(device
  "motor"
  (id (modbus 1))
  (point "coil-0" (id (modbus (coil 0))) readable writable)
  (point "coil-1" (id (modbus (coil 1))) readable writable)
  (point "discrete-0" (id (modbus (discrete 0))) readable)
  (point "input-0" (id (modbus (input 0))) readable (type u16))
  (point "holding-0" (id (modbus (holding 0))) readable writable (type u16) (static 1200))

  (machine motor
    (initial idle)
    (var speed 0)

    (state idle
      (on-enter (set! (discrete 0) #f) (set! speed 0) (set! (input 0) 0)))

    (state starting
      (on-tick (set! speed (min (holding 0) (+ speed (/ (* 40 (elapsed-ms)) 1000))))
               (set! (input 0) speed)))

    (state running
      (on-enter (set! (discrete 0) #t))
      (on-tick  (set! (input 0) (holding 0))))

    (state tripped
      (on-enter (set! (discrete 0) #f) (set! speed 0) (set! (input 0) 0)))

    (transition idle     starting (when (coil 0)))
    (transition starting running  (after-ms 3000))
    (transition running  idle     (when (not (coil 0))))
    (transition running  tripped  (after-ms (random 60000 600000)))
    (transition tripped  idle     (when (coil 1)))))
