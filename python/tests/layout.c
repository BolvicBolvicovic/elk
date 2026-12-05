/* Prints "<struct>.<field> <offset> <size>" for the structs the Python package mirrors with ctypes.
 * `make python-tests` builds and runs it; test_layout compares the output with ctypes. */
#include "mogbus.h"
#include <stddef.h>
#include <stdio.h>

#define SIZE(T)		printf(#T " %zu\n", sizeof(T))
#define F(T, name)	printf(#T "." #name " %zu %zu\n", offsetof(T, name), sizeof(((T*)0)->name))

int
main(void)
{
	typedef mogbus_server_options_t O;
	typedef mogbus_rs485_options_t RS;
	typedef mogbus_point_t P;
	typedef mogbus_device_info_t I;
	typedef mogbus_access_t A;
	typedef mogbus_frame_t FR;
	typedef mogbus_action_t AC;
	typedef mogbus_connection_t CN;
	typedef mogbus_client_options_t CO;
	typedef mogbus_poll_fd_t PF;
	typedef mogbus_client_file_record_t CF;
	typedef mogbus_request_t RQ;
	typedef mogbus_fault_t FL;
	typedef mogbus_fault_effect_t FE;
	typedef mogbus_custom_fault_t CU;
	typedef mogbus_remote_info_t RI;

	SIZE(O);
	F(O, mode); F(O, bind_address); F(O, port); F(O, path); F(O, fd); F(O, seed);
	F(O, idle_timeout_ms); F(O, frame_gap_ms); F(O, baud); F(O, strict_t15);
	F(O, broadcast_execute); F(O, data_bits); F(O, parity); F(O, stop_bits); F(O, tls_enabled);
	F(O, tls_handshake_timeout_ms); F(O, tls_certificate); F(O, tls_private_key);
	F(O, tls_ca_certificate); F(O, tls_require_client_certificate); F(O, tls_min_version);
	F(O, tls_ciphers_1_2); F(O, tls_ciphersuites_1_3); F(O, http_bind_address); F(O, http_port); F(O, http_control); F(O, http_ui); F(O, http_allowed_hosts); F(O, id); F(O, show_registers_ms); F(O, char_timing);
	SIZE(RS);
	F(RS, mode); F(RS, rts_active_low); F(RS, rts_delay_before_us); F(RS, rts_delay_after_us);
	F(RS, set_rts); F(RS, set_rts_user);
	F(O, rs485);

	SIZE(P);
	F(P, space); F(P, address); F(P, type); F(P, word_order); F(P, kind); F(P, value); F(P, ramp);
	F(P, ramp.from); F(P, ramp.to); F(P, ramp.step); F(P, ramp.every_ms); F(P, ramp.mode);
	F(P, byte_order); F(P, length); F(P, text); F(P, read_only); F(P, clock_field); F(P, clock_utc); F(P, note);
	F(P, sine); F(P, lag); F(P, noise); F(P, degradation);
	F(P, sine.offset); F(P, sine.amplitude); F(P, sine.period_ms); F(P, sine.phase_deg);
	F(P, lag.target_is_point); F(P, lag.target); F(P, lag.target_space); F(P, lag.target_address);
	F(P, lag.tau_ms); F(P, lag.has_initial); F(P, lag.initial); F(P, lag.gain); F(P, lag.offset);
	F(P, noise.amplitude); F(P, noise.every_ms); F(P, noise.gaussian);
	F(P, degradation.after_ms); F(P, degradation.drift_per_hour); F(P, degradation.noise_growth_per_hour);
	F(P, degradation.has_stuck); F(P, degradation.stuck_after_ms); F(P, degradation.has_fail);
	F(P, degradation.fail_after_ms);

	SIZE(I);
	F(I, name); F(I, unit_id); F(I, any_unit); F(I, point_count); F(I, faults); F(I, custom_fc_count);
	F(I, custom_fcs); F(I, gateway); F(I, gateway_unit);
	F(I, faults[0].present); F(I, faults[0].scheduled); F(I, faults[0].percent);
	F(I, faults[0].delay_ms); F(I, faults[0].code);
	F(I, custom_fcs[0].code); F(I, custom_fcs[0].name);
	SIZE(A);
	F(A, kind); F(A, space); F(A, address); F(A, count); F(A, values); F(A, function_code);
	F(A, target); F(A, file); F(A, node); F(A, subindex); F(A, index); F(A, data); F(A, data_len);
	SIZE(FR);
	F(FR, direction); F(FR, mode); F(FR, peer); F(FR, data); F(FR, len); F(FR, capacity);
	SIZE(AC);
	F(AC, space); F(AC, address); F(AC, on_write); F(AC, name); F(AC, param_count); F(AC, params);
	F(AC, params[0].name); F(AC, params[0].is_bool); F(AC, params[0].flag); F(AC, params[0].number);
	SIZE(CN);
	F(CN, connected); F(CN, id); F(CN, mode); F(CN, peer); F(CN, reason);
	SIZE(CO);
	F(CO, mode); F(CO, host); F(CO, port); F(CO, path); F(CO, baud); F(CO, data_bits); F(CO, parity);
	F(CO, stop_bits); F(CO, tls_enabled); F(CO, timeout_ms); F(CO, retries);
	SIZE(PF);
	F(PF, fd); F(PF, events);
	F(CO, byte_timeout_ms); F(CO, tls_ca_file); F(CO, tls_cert_file); F(CO, tls_key_file);
	F(CO, tls_server_name); F(CO, tls_verify);
	F(CO, rs485);
	SIZE(CF);
	F(CF, file); F(CF, record); F(CF, length); F(CF, values);
	SIZE(RQ);
	F(RQ, unit); F(RQ, function_code); F(RQ, data); F(RQ, data_len); F(RQ, reply); F(RQ, reply_cap); F(RQ, reply_len);
	SIZE(FL);
	F(FL, percent); F(FL, delay_ms); F(FL, code); F(FL, mode); F(FL, schedule_count); F(FL, schedule);
	F(FL, schedule[0].after_ms); F(FL, schedule[0].count);
	printf("fault_steps %d\n", MOGBUS_FAULT_MAX_STEPS);
	SIZE(FE);
	F(FE, kind); F(FE, a); F(FE, b);
	SIZE(CU);
	F(CU, name); F(CU, percent); F(CU, every); F(CU, fire); F(CU, schedule_count); F(CU, schedule);
	F(CU, schedule[0].after_ms); F(CU, schedule[0].count); F(CU, fc_count); F(CU, fcs);
	F(CU, address_filter); F(CU, address_first); F(CU, address_last); F(CU, effect_count); F(CU, effects);
	printf("custom_fault_max %d %d %d %d\n", MOGBUS_CUSTOM_FAULT_MAX, MOGBUS_CUSTOM_FAULT_NAME_MAX,
	       MOGBUS_CUSTOM_FAULT_MAX_EFFECTS, MOGBUS_CUSTOM_FAULT_MAX_FCS);
	printf("effect_count %d\n", MOGBUS_EFFECT_COUNT);
	SIZE(RI);
	F(RI, name); F(RI, endpoint); F(RI, unit_id); F(RI, ok); F(RI, has_replied); F(RI, age_ms); F(RI, sent);
	F(RI, replied); F(RI, failed); F(RI, dropped); F(RI, queued); F(RI, last_error);
	printf("faults_count %d\n", MOGBUS_FAULT_KIND_COUNT);
	printf("space_count %d\n", MOGBUS_SPACE_COUNT);
	return 0;
}
