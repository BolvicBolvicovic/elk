/**
 * @file
 * @brief What the HTTP control API may change in a context: adding and removing devices and
 *        what serves them, through the public calls.
 */
#include "api/elk_internal.h"
#include "proto/proto_control.h"

/* Sets the range member that matches @p type. */
static void
set_range(elk_range_t* out, value_type_t type, f64 min, f64 max, f64 start)
{
	switch (type)
	{
	case VT_U16: { out->as_u16 = (__typeof__(out->as_u16)){ (u16)min, (u16)max, (u16)start }; } break;
	case VT_S16: { out->as_s16 = (__typeof__(out->as_s16)){ (s16)min, (s16)max, (s16)start }; } break;
	case VT_U32: { out->as_u32 = (__typeof__(out->as_u32)){ (u32)min, (u32)max, (u32)start }; } break;
	case VT_S32: { out->as_s32 = (__typeof__(out->as_s32)){ (s32)min, (s32)max, (s32)start }; } break;
	case VT_F32: { out->as_f32 = (__typeof__(out->as_f32)){ (float)min, (float)max, (float)start }; } break;
	case VT_F64: { out->as_f64 = (__typeof__(out->as_f64)){ min, max, start }; } break;
	case VT_U64: { out->as_u64 = (__typeof__(out->as_u64)){ (u64)min, (u64)max, (u64)start }; } break;
	case VT_S64: { out->as_s64 = (__typeof__(out->as_s64)){ (s64)min, (s64)max, (s64)start }; } break;
	case VT_BOOL:
	case VT_STRING:
	default: {} break;
	}
}

static bool
ops_has_unit(void* user, u32 unit)
{
	elk_t*	ctx = user;
	LOCK(ctx);

	return unit <= 255 &&
	       find_device(ctx, (u8)unit) != NULL;
}

static device_t*
ops_find_device(void* user, u32 unit)
{
	elk_t*	ctx = user;
	LOCK(ctx);

	return unit <= 255 ? find_device(ctx, (u8)unit) : NULL;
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

static bool
ops_add_point(void* user, u32 unit, const proto_control_point_t* in)
{
	elk_t*		ctx = user;
	elk_point_t	point = { .name = in->name, .type = (elk_value_type_t)in->type, .unit = in->unit };
	LOCK(ctx);
	device_t*	dev = find_device(ctx, (u8)unit);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device has unit id %u", unit) == ELK_OK;
	if (in->space != SPACE_NONE)
		point.ids[0] = ELK_MODBUS_POINT((elk_modbus_space_t)in->space, in->address);
	if (in->ranged)
	{
		point.ranged = true;
		set_range(&point.range, in->type, in->min, in->max, in->value);
	}
	else
		scalar_from_number(in->type, in->value, &point.value);
	return elk_device_add_point(ctx, dev->name, &point) == ELK_OK;
}

static bool
ops_remove_point(void* user, u32 unit, const char* name)
{
	elk_t*	ctx = user;
	LOCK(ctx);
	device_t*	dev = find_device(ctx, (u8)unit);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device has unit id %u", unit) == ELK_OK;
	return elk_device_remove_point(ctx, dev->name, name) == ELK_OK;
}

static bool
ops_add_function(void* user, u32 unit, const char* name, u32 code, const char* cases)
{
	elk_t*		ctx = user;
	elk_function_t	function = { .name = name, .id.modbus = (uint8_t)code, .cases = cases };
	LOCK(ctx);
	device_t*	dev = find_device(ctx, (u8)unit);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device has unit id %u", unit) == ELK_OK;
	if (code == 0 ||
	    code > 127)
		return fail(ctx, ELK_ERR_INVALID, "the function code must be 1 to 127") == ELK_OK;
	return elk_device_add_function(ctx, dev->name, &function) == ELK_OK;
}

static bool
ops_remove_function(void* user, u32 unit, const char* name)
{
	elk_t*	ctx = user;
	LOCK(ctx);
	device_t*	dev = find_device(ctx, (u8)unit);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device has unit id %u", unit) == ELK_OK;
	return elk_device_remove_function(ctx, dev->name, name) == ELK_OK;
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
		.find_device   = ops_find_device,
		.add_point     = ops_add_point,
		.add_function  = ops_add_function,
		.remove_function = ops_remove_function,
		.remove_point  = ops_remove_point,
		.error         = ops_error,
	};
}
