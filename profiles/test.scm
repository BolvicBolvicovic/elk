; This is a profile where I test the config format. Content will vary over time.

; --- FIRST THOUGHT ITERATION ---
(endpoint (id "default-tcp") (mode tcp)) ; Testing defaults
; (endpoint "default-tcp" (protocol modbus) (mode tcp)) ; This is the future default for modbus tcp
; (endpoint "default-mqtt" (protocol mqtt)) ; This is the future default for mqtt. It is not the broker, just the endpoint.
; (endpoint "default-mqtt-broker" (protocol mqtt) (mqtt-broker)) ; This is the future default for mqtt broker.

(define-action test-action ; why is this not (define-action "test-action" ...) again, there should be one way to name things and using a string is good. It does not mean that when a user will be using that action, it has to use a string too, just for naming.
	       (param step 1)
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

; --- SECOND THOUGHT ITERATION ---

; About naming, I think there should be one way for users to name things in elk which means a string that is lowercase, separated by dashes such as (device "my-device" ...).

; (rand-seed 123821739012) ; I am thinking that this should be defined on its own, optionally and at the top of the file and that it could have an other name.

; Does the endpoint need to know if it is going to send mqtt or modbus or whatever? Since it is the transport layer, I think that this is not brillant.
; It should be something like this instead:
; (endpoint "default-tcp" (transport tcp))
; (endpoint "default-tcp-port" (transport tcp) (port 8000))
; (endpoint "special-udp" (transport udp) (address "212.330.122") (port 8080))
; (endpoint "faulty-tcp" (transport tcp) (port 6969) (fault (kind delay) (delay-ms 10) (percent 5))) ; delay between two packets.
; An endpoint can send any kind of application layer protocol by sending a payload.
; If an endpoint is supposed to be a broker aswell, maybe there should be a special (mqtt-broker ...) that has (endpoints ...).

; I was thinking that maybe a user has a special protocol that is not part of any standard and they need to define it. Since a device point should have some kind of point that has a standard elk-defined structure: (point "Point Name" (type f32) (static 3.14) (modbus 0) (mqtt "/point-name") (custom-protocol "-pointName") ...). Therefore something like this should exist:
; (define-protocol "my-protocol" (transports tcp udp rtu) (kind crud) (addressing "some kind of regex"))
; Note that this is just an idea and that it should be developped further.

; (device "test-device"
;	(endpoints "default-tcp" "special-udp" "faulty-tcp")
;	(fault (kind restart) (schedule (step (after-ms 60000) (count 1))))
;	(point "temperature" (type f32) (static 3.14) readable writable (modbus (holding 0)) (mqtt "/temperature") (my-protocol "-temperature")) ; Note that the type of modbus data is checked against the type of the point. Same about it being readable and/or writable. The thought is that (modbus ...) cannot overwrite a point's options. It should trigger an error. By default, a point is non readable and non writable. It must be mentioned. This can be discussed.
;	(point "pressure"
;		(type f32) (ramp (from 14.3) (to 3.14) (step -0.1) (every-ms 100))
;		(modbus (holding 1))
;		(on-write (log "WARNING")) ; since we have a logger, it could be used as a keyword by the user.
;		(fault (kind overflow) (percent 50)) ; ramp value goes over limit
; Making function something that is not application protocol dependent is a good thing I believe.
;	(function "health" (modbus #x41) (mqtt "/health")
;		(on (modbus "01") (mqtt "") (reply "03 14"))              ; for mqtt the path would be "127.0.0.1:1502/test-device/health"
;		(on (modbus "02") (mqtt "/temperature") (reply "14 03"))) ; for mqtt the path would be "127.0.0.1:1502/test-device/health/temperature"

; The flow for a user query/response would be:
; "(point ...) -> (endpoint ...) -> user" or "user -> (endpoint ..) -> (point ...)"
; (device ...) is only acting internally with its behaviours and as a router. However, it can be queried with (function ...).
; The thought is that we might want to give access to certain points via an application layer protocol and other points with an other protocol. Which means that when it comes to the data itself send over the network, devices are unrelated to it.
; Now, I don't know how the device can route a query properly to the right device. Maybe like in CAN, it broadcasts the query to all points and the points parse the response with their respective defined application protocol (selected when putting an address). If one answers positively, the query is successful, else error. Or (device ...) has a pool of each application protocol where each point is registered with an address (i.e. a vlib/swissmap that has address for key and pointer/index of a point as value).

; Note that I put 3 levels of faults, each related to their parent object. I think that is the best solution.

; --- What the previous more or less would look like in C in the playground ---

; void setup(elk_t* ctx)
; {
; 	elk_endpoint_t*      ep  = NULL;
; 	elk_device_t*        dev = NULL;
; 	// Note that I would like options to be ZII with 0 usually meaning nothing set.
; 	elk_endpoint_options_t ep_opt   = { // Or something like ELK_ENDPOINT_TCP_DEFAULTS(.name="default-tcp") similar to ARENA_ALLOC(...)
; 		.name      = "default-tcp",
; 		.transport = ELK_TRANSPORT_TCP,
;		.faults    = [{ .kind=ELK_FAULT_DELAY, .delay={ .ms=100, .percent=5 }],
; 	}; 
; 	elk_device_options_t    dev_opt = {
; 		.name      = "test-device",
; 		.endpoints = ["default-tcp"],
;		.faults    = [{ .kind=ELK_FAULT_RESTART, .restart=scheduler}], // scheduler is a callback
; 		.points    = [ // the type here can be elk_point_options_t[]
; 			{
; 				.name      = "temperature",
;				.note      = "A temperature sensor that is static."
; 				.type      = ELK_POINT_F32,
; 				.behaviour = ELK_POINT_STATIC,
;				.value     = 3.14,
; 				.readable  = true,
; 				.writable  = true,
; 				.modbus    = &(elk_point_addressing_t){ // Simple type that takes the addressing. Since it should be a tagged union, there should be a macro ELK_POINT_ADDR_MODBUS(kind, addr). Or propose something better. I am thinking that the information could also be in a bitflag and then .modbus does not need to be a pointer that we check if null or not. But I feel like this is more cubbersom for enduser, idk...
; 					.protocol = ELK_POINT_PROTOCOL_MODBUS,
; 					.space    = ELK_MODBUS_HOLDING,
; 					.address  = 0,
; 				},
; 				.mqtt      = &(elk_point_addressing_t){
; 					.protocol = ELK_POINT_ADDR_MQTT,
; 					.address  = "/temperature",
; 				},
; 			},
; 			{
; 				.name      = "pressure",
; 				.type      = ELK_POINT_F32,
; 				.behaviour = ELK_POINT_RAMP,
;				.ramp      = { .from=14.3, .to=3.14, step=-0.1, every_ms=100 } , // That should also be a tagged union (.behaviour is the tag)
;				.faults    = [{.kind=ELK_FAULT_OVERFLOW, .overflow={.percent=50}}], // Maybe there are more param we could give to overflow
; 				.modbus    = &(elk_point_addressing_t){
; 					.protocol=ELK_POINT_ADDR_MODBUS,
; 					.space=ELK_MODBUS_HOLDING,
; 					.address=1
; 				},
; 				.on_write  = on_write, // undefined in example, should be above setup
; 			},
; 		],
; 		.functions  = [
; 			{
; 				.name   = "health",
; 				.modbus = 0x41, ; not for param tho...
; 				.mqtt   = "/health" // Hit with path "/test-device/health",
; 				.handlers = [ handler_01, handler_02 ] // undefined in example, should be above setup
; 			},
; 		],
; 	};
; 	
; 	if (elk_add_endpoint(ctx, &ep, &ep_opt) != ELK_OK)
; 		printf("[setup]: %s\n", elk_last_error(ctx));
; 	if (elk_add_device(ctx, &dev, &dev_opt != ELK_OK)
; 		printf("[setup]: %s\n", elk_last_error(ctx));

;	// At runtime, I would do elk_add_fault(&dev, fault), elk_add_fault(&point, fault) or elk_add_fault(&endpoint, fault) thanks to the _Generic keyword.
; }


; Outside of this context, I think that disabling windows, openbsd and macos tests is the right think to do since it slows down dev so much and eats up my GitHub actions. These will be tested locally before creating a PR and when releasing.

; --- THIRD THOUGHT ITERATION ---

; For functions, which are triggered by a user querying in some way a device function (via FC for modbus for instance), there should be a better way to define handlers in C.
;void setup(elk_t* ctx)
;{
;	// ...
;	elk_device_options_t dev_opt = {
;		// ...
;		.functions = [
;			{
; 				.name   = "health",
; 				.modbus = 0x41,
; 				.mqtt   = "/health" // Hit with path "/test-device/health"
;				.handler = handler // Single handler which does the wireing in it with some kind of tagged enum: u8* (*handler)(union end_of_payload, enum kind_of_payload). Note that the naming of types is not the best here.
;			}
;		],
;	};
;	// ...
;}

; --- FOURTH THOUGHT ITERATION ---

; About the device id: the per-protocol device addresses should be grouped in one struct (or one
; config form) instead of loose top-level keys like (unit-id ...). The idea is that the path to the
; data always composes the same way: device prefix + point offset. In modbus the device prefix is
; the unit id, in mqtt it is the topic prefix, and a future protocol would just add its own kind of
; prefix. So:
;
; (device "boiler"
;	(id (modbus 5) (mqtt "/boiler"))
;	(point "temperature" (type f32) (static 3.14) readable writable (modbus (holding 0)) (mqtt "/temperature")))
;
; paths would be: modbus unit 5, register 0 -- mqtt /boiler/temperature.
;
; In C, the same idea as a small struct with one optional member per protocol (ZII: an unset member
; means the device is not served by that protocol, extensible for future protocols):
;
; typedef struct {
;	uint16_t modbus;    // unit id, e.g. 5
;	const char* mqtt;   // topic prefix, e.g. "/boiler"
; } elk_device_id_t;
;
; Not a tagged union, because a device is served by several protocols at once, so several members
; can be set together. The binding stays endpoint + device: the id struct is how the device is
; reached inside a protocol, not where it is served.
;
; Side note: (server-id ...) is not addressing at all, it is the byte returned by FC 17 Report
; Server ID, so it stays device data. The bare (unit-id ...) key would be replaced by the (id ...)
; form above.
