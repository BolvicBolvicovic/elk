/**
 * @file
 * @brief What the HTTP control API may change in a context: adding and removing devices and
 *        what serves them, through the public calls.
 */
#include "api/elk_internal.h"
#include "proto/proto_control.h"

static bool
ops_has_unit(void* user, u32 unit)
{
	elk_t*	ctx = user;
	LOCK(ctx);

	return unit <= 255 &&
	       find_device(ctx, (u8)unit) != NULL;
}

static bool
ops_add_device(void* user, u32 unit, const char* name)
{
	elk_t*		ctx = user;
	char		fallback[32];
	elk_device_t	d = { .ids = { ELK_MODBUS_UNIT(unit) } };
	LOCK(ctx);

	snprintf(fallback, sizeof(fallback), "unit-%u", unit);
	d.name = name && name[0] ? name : fallback;
	return elk_add_device(ctx, &d) == ELK_OK;
}

static bool
ops_remove_device(void* user, u32 unit)
{
	elk_t*	ctx = user;
	LOCK(ctx);
	device_t*	dev = find_device(ctx, (u8)unit);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device has unit id %u", unit) == ELK_OK;
	return elk_remove_device(ctx, dev->name) == ELK_OK;
}

static bool
ops_serve_by(void* user, u32 unit, const char* endpoint, bool serve)
{
	elk_t*	ctx = user;
	LOCK(ctx);
	device_t*	dev = find_device(ctx, (u8)unit);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device has unit id %u", unit) == ELK_OK;
	return (serve ? elk_device_add_endpoint(ctx, dev->name, endpoint) :
			elk_device_remove_endpoint(ctx, dev->name, endpoint)) == ELK_OK;
}

static const char*
ops_error(void* user)
{
	return elk_last_error(user);
}

void
api_control_ops_init(elk_t* ctx)
{
	ctx->control_ops = (proto_control_ops_t){
		.user          = ctx,
		.has_unit      = ops_has_unit,
		.add_device    = ops_add_device,
		.remove_device = ops_remove_device,
		.serve_by      = ops_serve_by,
		.error         = ops_error,
	};
}
