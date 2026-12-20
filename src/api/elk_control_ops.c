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

static proto_control_endpoint_t
ops_endpoint_state(void* user, const net_obs_t* from, const char* name)
{
	elk_t*	ctx = user;
	LOCK(ctx);
	api_endpoint_t*	endpoint = find_endpoint_named(ctx, name);

	if (!endpoint)
		return PROTO_ENDPOINT_NONE;
	return &endpoint->endpoint.obs == from ? PROTO_ENDPOINT_SELF : PROTO_ENDPOINT_OTHER;
}

/* The link and framing of a request, as the library takes them. */
static elk_link_options_t
link_of(const proto_control_link_t* in)
{
	elk_link_options_t	link = { .kind = in->udp ? ELK_LINK_UDP : ELK_LINK_TCP };

	if (in->udp)
	{
		link.udp.address = in->host;
		link.udp.port    = (uint16_t)in->port;
	}
	else
	{
		link.tcp.address = in->host;
		link.tcp.port    = (uint16_t)in->port;
	}
	return link;
}

static elk_framing_t
framing_of(const proto_control_link_t* in)
{
	return in->framing == 1 ? ELK_FRAMING_MODBUS_RTU :
	       in->framing == 2 ? ELK_FRAMING_MODBUS_ASCII :
	       in->framing == 3 ? ELK_FRAMING_MQTT : ELK_FRAMING_MODBUS_MBAP;
}

static bool
ops_add_endpoint(void* user, const proto_control_link_t* in)
{
	elk_t*		ctx = user;
	elk_endpoint_t	endpoint = { .name = in->name, .link = link_of(in), .framing = framing_of(in) };
	LOCK(ctx);

	return elk_add_endpoint(ctx, &endpoint) == ELK_OK;
}

static bool
ops_remove_endpoint(void* user, const char* name)
{
	elk_t*	ctx = user;
	LOCK(ctx);
	api_endpoint_t*	endpoint = find_endpoint_named(ctx, name);

	if (!endpoint)
		return fail(ctx, ELK_ERR_INVALID, "no endpoint is named '%s'", name) == ELK_OK;
	endpoint->remove_pending = true;
	return true;
}

static bool
ops_has_remote(void* user, const char* name)
{
	elk_t*	ctx = user;
	LOCK(ctx);

	return remote_hub_find(&ctx->remotes, name) != REMOTE_MAX;
}

static bool
ops_add_remote(void* user, const proto_control_link_t* in)
{
	elk_t*			ctx = user;
	elk_client_options_t	options = { .link = link_of(in), .framing = framing_of(in) };
	elk_id_t		device = ELK_MODBUS_UNIT(in->unit);
	LOCK(ctx);

	return elk_add_remote(ctx, in->name, &options, &device) == ELK_OK;
}

static bool
ops_remove_remote(void* user, const char* name)
{
	elk_t*	ctx = user;
	LOCK(ctx);

	return elk_remove_remote(ctx, name) == ELK_OK;
}

static bool
ops_modbus_object(void* user, u32 unit, proto_control_object_t kind, u32 a, u32 b, u32 c,
		  const u16* values, u32 count, bool add)
{
	elk_t*	ctx = user;
	LOCK(ctx);
	device_t*	dev = find_device(ctx, (u8)unit);
	elk_result_t	result = ELK_OK;

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device has unit id %u", unit) == ELK_OK;
	switch (kind)
	{
	case PROTO_OBJECT_FIFO:
	{
		elk_modbus_fifo_t	fifo = { .address = (uint16_t)a, .count = (uint16_t)count, .values = values };

		result = add ? elk_modbus_device_add_fifo(ctx, dev->name, &fifo) :
			       elk_modbus_device_remove_fifo(ctx, dev->name, &fifo);
	} break;
	case PROTO_OBJECT_FILE:
	{
		elk_modbus_file_record_t	record = { .file = (uint16_t)a, .record = (uint16_t)b, .count = (uint16_t)count,
							   .values = values };

		result = add ? elk_modbus_device_add_file_record(ctx, dev->name, &record) :
			       elk_modbus_device_remove_file_record(ctx, dev->name, &record);
	} break;
	case PROTO_OBJECT_CANOPEN:
	{
		uint8_t				bytes[238];
		elk_modbus_canopen_object_t	object = { .node = (uint8_t)a, .index = (uint16_t)b, .subindex = (uint8_t)c,
							   .size = (uint16_t)count, .data = bytes };

		for (u32 i = 0; i < count && i < sizeof(bytes); i++)
			bytes[i] = (uint8_t)values[i];
		result = add ? elk_modbus_device_add_canopen_object(ctx, dev->name, &object) :
			       elk_modbus_device_remove_canopen_object(ctx, dev->name, &object);
	} break;
	default: { INVALID_CODE_PATH; } break;
	}
	return result == ELK_OK;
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
		.modbus_object = ops_modbus_object,
		.endpoint_state = ops_endpoint_state,
		.add_endpoint  = ops_add_endpoint,
		.remove_endpoint = ops_remove_endpoint,
		.has_remote    = ops_has_remote,
		.add_remote    = ops_add_remote,
		.remove_remote = ops_remove_remote,
		.add_point     = ops_add_point,
		.add_function  = ops_add_function,
		.remove_function = ops_remove_function,
		.remove_point  = ops_remove_point,
		.error         = ops_error,
	};
}
