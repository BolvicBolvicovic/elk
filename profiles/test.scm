; This is a profile where I test the config format. Content will vary over time.
(endpoint (id "default-tcp") (mode tcp)) ; Testing defaults
; (endpoint "default tcp" (protocol modbus) (mode tcp)) ; This is the future default for modbus tcp
; (endpoint "default mqtt" (protocol mqtt)) ; This is the future default for mqtt. It is not the broker, just the endpoint.
; (endpoint "default mqtt-broker" (protocol mqtt) (mqtt-broker)) ; This is the future default for mqtt broker.

(define-action test-action ; why is this not (define-action "test-action" ...) again, there should be one way to name things and using a string is good. It does not mean that when a user will be using that action, it has to use a string too, just for naming.
	       (param step 1) ; same here (param "step" 1)
	       (param limit 100)
	       (var seen 0)
	       (set! seen (+ seen 1))
	       (set! self (if (>= (+ self step) limit) 0 (+ self step)))
) 


(device ; "Test Device" writting the name right after the entity for endpoint, device and fault would be great. Basically do the same as it is done with (remote ...) Avoid unecessary text and common convention for the whole framework.
  (name "Test Device")
  (unit-id 1)
  (endpoints "default-tcp")
  (server-id 69) ; Isn't this supposed to be set in endpoint?
  (holding 0 (static 0) (on-read (test-action))) ; why in the C/Python code, the callback are not named `on_read` and `on_write` just like in the config? I like the config naming and I would concepts to be name the same way whether it is in the config file or in the code.
  ; why (on-read test-action) does not work? The error message is not obvious either if we don't want this
  (coil 1 (static on) (note "A test coil")) ; In the future, when it becomes protocol independent, this should look like: (point "My point name" (bool on) readable writable (modbus (coil 1)) (note "A test point"))
  (function-code #x41 (name "Test FC") ; Should be (function-code #x41 "Test FC" ...) I don't think naming should be optional. Forcing the user to put a name forces maintainability.
	(on "01" (reply "69 96")))
  ; why can't a user defined FC with some kind of machine statement that is forced to returns one of the defined actions? (on "01" (set! (coil 1) #t) (reply "69 96"))
)

