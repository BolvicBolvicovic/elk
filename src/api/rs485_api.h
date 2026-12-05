/**
 * @file
 * @brief Conversions between the public mogbus_rs485_options_t and the internal os_rs485_t.
 */
#ifndef API_RS485_API_H
#define API_RS485_API_H

#include "mogbus.h"
#include "os/os_serial.h"

_Static_assert((int)MOGBUS_RS485_OFF == (int)RS485_OFF &&
	       (int)MOGBUS_RS485_KERNEL == (int)RS485_KERNEL &&
	       (int)MOGBUS_RS485_RTS == (int)RS485_RTS, "rs485 enum");

/** @brief Internal RS-485 settings from the public ones (the mode is not range-checked here). */
static inline os_rs485_t
rs485_from_public(const mogbus_rs485_options_t* in)
{
	return (os_rs485_t){
		.mode            = (rs485_t)in->mode,
		.rts_active_low  = in->rts_active_low,
		.delay_before_us = in->rts_delay_before_us,
		.delay_after_us  = in->rts_delay_after_us,
		.set_rts         = in->set_rts,
		.set_rts_user    = in->set_rts_user,
	};
}

/** @brief Public RS-485 settings from the internal ones. */
static inline mogbus_rs485_options_t
rs485_to_public(const os_rs485_t* in)
{
	return (mogbus_rs485_options_t){
		.mode                = (mogbus_rs485_t)in->mode,
		.rts_active_low      = in->rts_active_low,
		.rts_delay_before_us = in->delay_before_us,
		.rts_delay_after_us  = in->delay_after_us,
		.set_rts             = in->set_rts,
		.set_rts_user        = in->set_rts_user,
	};
}

#endif
