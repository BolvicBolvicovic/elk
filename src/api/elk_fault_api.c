/**
 * @file
 * @brief Public C API: device, endpoint and custom faults.
 */
#include "api/elk_internal.h"

/* Maps the public fault onto a fault_t and its internal kind, checking what does not depend on a transport. */
static elk_result_t
fault_from_public(elk_t* ctx, const elk_fault_t* in, fault_kind_t* kind, fault_t* fault)
{
	fault_corrupt_mode_t	mode;

	*kind = fault_kind_from_public(in->kind, &mode);
	if (*kind == FAULT_KIND_COUNT)
		return fail(ctx, ELK_ERR_INVALID, "invalid fault kind");
	if (in->kind != ELK_FAULT_DELAY &&
	    in->delay_ms != 0)
		return fail(ctx, ELK_ERR_INVALID, "delay_ms is only valid for kind delay");
	if (in->kind != ELK_FAULT_RESTART &&
	    in->down_ms != 0)
		return fail(ctx, ELK_ERR_INVALID, "down_ms is only valid for kind restart");
	if (in->kind != ELK_FAULT_ERROR &&
	    in->modbus_exception != 0)
		return fail(ctx, ELK_ERR_INVALID, "code is only valid for kind error");
	if (in->schedule_count > ELK_MAX_FAULT_STEPS)
		return fail(ctx, ELK_ERR_INVALID, "a schedule has at most %d steps", ELK_MAX_FAULT_STEPS);
	if (in->schedule_count != 0 &&
	    in->percent != 0)
		return fail(ctx, ELK_ERR_INVALID, "percent cannot be combined with a schedule");
	*fault = (fault_t){ 0 };
	fault->delay_ms       = in->kind == ELK_FAULT_RESTART ? in->down_ms : in->delay_ms;
	fault->error_code     = in->modbus_exception;
	fault->percent        = in->schedule_count != 0 || in->percent == 0 ? 100 : in->percent;
	fault->corrupt_mode   = mode;
	for (u32 i = 0; i < in->schedule_count; i++)
	{
		if (in->schedule[i].after_ms > 86400000 ||
		    in->schedule[i].count < 1 ||
		    in->schedule[i].count > 1000000)
			return fail(ctx, ELK_ERR_INVALID,
				    "schedule step %u: after_ms must be 0-86400000 and count 1-1000000", i + 1);
		fault->schedule[i] = (trigger_step_t){
			.after_ms = in->schedule[i].after_ms,
			.count    = in->schedule[i].count,
		};
	}
	if (in->schedule_count != 0)
	{
		fault->schedule_count = (u8)in->schedule_count;
		fault->schedule_id    = trigger_schedule_hash(fault->schedule_count, fault->schedule);
	}
	return ELK_OK;
}

elk_fault_t
fault_to_public(fault_kind_t kind, const fault_t* fault)
{
	elk_fault_t out = {
		.kind           = fault_kind_to_public(kind, fault->corrupt_mode),
		.percent        = fault->schedule_count ? 0 : fault->percent,
		.delay_ms       = kind == FAULT_DELAY ? fault->delay_ms : 0,
		.down_ms        = kind == FAULT_RESTART ? fault->delay_ms : 0,
		.modbus_exception = kind == FAULT_ERROR ? fault->error_code : 0,
		.schedule_count = fault->schedule_count,
	};

	for (u32 i = 0; i < fault->schedule_count; i++)
	{
		out.schedule[i].after_ms = fault->schedule[i].after_ms;
		out.schedule[i].count    = fault->schedule[i].count;
	}
	return out;
}

static elk_result_t
device_set_fault(elk_t* ctx, const char* device, const elk_fault_t* in)
{
	fault_t		fault = { 0 };
	fault_kind_t	kind;
	const char*	error = NULL;
	bool		any_endpoint = false;
	elk_result_t	result;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!in)
		return fail(ctx, ELK_ERR_INVALID, "a fault is required");
	result = fault_from_public(ctx, in, &kind, &fault);
	if (result != ELK_OK)
		return result;
	for (u32 i = 0; i < ELK_MAX_ENDPOINTS; i++)
	{
		const api_endpoint_t*	endpoint = ctx->endpoints[i];
		transport_t		mode;
		bool			serves = false;

		if (!endpoint ||
		    !endpoint->in_use)
			continue;
		for (u32 d = 0; d < endpoint->device_count; d++)
			serves = serves || endpoint->devices[d] == dev;
		if (!serves)
			continue;
		mode = endpoint->endpoint.transport;
		any_endpoint = true;
		error = fault_check(kind, &fault,
				    transport_is(mode, TRANSPORT_TCP), transport_is(mode, TRANSPORT_MBAP), false);
		if (error)
			return fail(ctx, ELK_ERR_INVALID, "%s", error);
	}
	if (!any_endpoint)
	{
		error = fault_check(kind, &fault, true, false, false);
		if (error)
			return fail(ctx, ELK_ERR_INVALID, "%s", error);
	}
	fault_set_install(&dev->faults, &dev->fault_runtime, kind, &fault);
	return ELK_OK;
}

/* A corrupt fault of another mode than @p kind names is not the one to clear or read. */
static bool
fault_slot_is(const fault_set_t* set, elk_fault_kind_t kind)
{
	fault_corrupt_mode_t	mode;
	fault_kind_t		internal = fault_kind_from_public(kind, &mode);

	if (internal == FAULT_KIND_COUNT ||
	    (set->present & FAULT_BIT(internal)) == 0)
		return false;
	return internal != FAULT_CORRUPT ||
	       fault_kind_to_public(internal, set->by_kind[internal].corrupt_mode) == kind;
}

static elk_result_t
device_clear_fault(elk_t* ctx, const char* device, elk_fault_kind_t kind)
{
	fault_corrupt_mode_t	mode;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if ((unsigned)kind >= ELK_FAULT_KIND_COUNT)
		return fail(ctx, ELK_ERR_INVALID, "a valid fault kind is required");
	if (!fault_slot_is(&dev->faults, kind) ||
	    !fault_set_remove(&dev->faults, &dev->fault_runtime, fault_kind_from_public(kind, &mode)))
		return fail(ctx, ELK_ERR_INVALID, "fault is not set");
	return ELK_OK;
}

/* Maps a public endpoint fault and checks it against the transport of the endpoint. */
elk_result_t
endpoint_fault_from_public(elk_t* ctx, transport_t transport, const elk_fault_t* in,
			   fault_kind_t* kind, fault_t* fault)
{
	const char*	error;
	elk_result_t	result;

	if (in->kind == ELK_FAULT_CORRUPT_REGISTER ||
	    in->kind == ELK_FAULT_CORRUPT_CHECKSUM)
		return fail(ctx, ELK_ERR_INVALID, "an endpoint fault corrupts bytes: only corrupt-pdu applies");
	result = fault_from_public(ctx, in, kind, fault);
	if (result != ELK_OK)
		return result;
	error = endpoint_check_fault(transport, *kind, fault);
	if (error)
		return fail(ctx, ELK_ERR_INVALID, "%s", error);
	return ELK_OK;
}

static elk_result_t
api_endpoint_set_fault(elk_t* ctx, const char* name, const elk_fault_t* in)
{
	api_endpoint_t*	endpoint;
	fault_t		fault = { 0 };
	fault_kind_t	kind = FAULT_KIND_COUNT;
	const char*	error;
	elk_result_t	result;
	LOCK(ctx);

	endpoint = find_endpoint_named(ctx, name);

	if (!endpoint ||
	    !endpoint->in_use ||
	    !in)
		return fail(ctx, ELK_ERR_INVALID, "a running endpoint and a fault are required");
	if ((unsigned)in->kind >= ELK_FAULT_KIND_COUNT)
		return fail(ctx, ELK_ERR_INVALID,
			    "an endpoint fault is one of delay, drop, disconnect, corrupt-pdu or restart");
	result = endpoint_fault_from_public(ctx, endpoint->endpoint.transport, in, &kind, &fault);
	if (result != ELK_OK)
		return result;
	error = endpoint_set_fault(&endpoint->endpoint, kind, &fault);
	if (error)
		return fail(ctx, ELK_ERR_INVALID, "%s", error);
	return ELK_OK;
}

static elk_result_t
api_endpoint_clear_fault(elk_t* ctx, const char* name, elk_fault_kind_t kind)
{
	api_endpoint_t*		endpoint;
	fault_corrupt_mode_t	mode;
	LOCK(ctx);

	endpoint = find_endpoint_named(ctx, name);

	if (!endpoint ||
	    !endpoint->in_use ||
	    (unsigned)kind >= ELK_FAULT_KIND_COUNT)
		return fail(ctx, ELK_ERR_INVALID, "a running endpoint and an endpoint fault kind are required");
	if (kind == ELK_FAULT_CORRUPT_REGISTER ||
	    kind == ELK_FAULT_CORRUPT_CHECKSUM ||
	    !endpoint_clear_fault(&endpoint->endpoint, fault_kind_from_public(kind, &mode)))
		return fail(ctx, ELK_ERR_INVALID, "endpoint fault is not set");
	return ELK_OK;
}

static elk_result_t
api_endpoint_get_fault(elk_t* ctx, const char* name, elk_fault_kind_t kind, elk_fault_t* out)
{
	api_endpoint_t*		endpoint;
	fault_t			fault = { 0 };
	fault_corrupt_mode_t	mode;
	LOCK(ctx);

	endpoint = find_endpoint_named(ctx, name);

	if (!endpoint ||
	    !endpoint->in_use)
		return fail(ctx, ELK_ERR_INVALID, "no endpoint is named '%s'", name ? name : "(null)");
	if ((unsigned)kind >= ELK_FAULT_KIND_COUNT ||
	    kind == ELK_FAULT_CORRUPT_REGISTER ||
	    kind == ELK_FAULT_CORRUPT_CHECKSUM ||
	    !proto_control_endpoint_fault(&endpoint->endpoint.obs.link, fault_kind_from_public(kind, &mode), &fault))
		return fail(ctx, ELK_ERR_INVALID, "endpoint fault is not set");
	*out = fault_to_public(fault_kind_from_public(kind, &mode), &fault);
	return ELK_OK;
}

static elk_result_t
device_get_fault(elk_t* ctx, const char* name, elk_fault_kind_t kind, elk_fault_t* out)
{
	fault_corrupt_mode_t	mode;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, name);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", name ? name : "(null)");
	if ((unsigned)kind >= ELK_FAULT_KIND_COUNT ||
	    !fault_slot_is(&dev->faults, kind))
		return fail(ctx, ELK_ERR_INVALID, "fault is not set");
	fault_kind_t	internal = fault_kind_from_public(kind, &mode);

	*out = fault_to_public(internal, &dev->faults.by_kind[internal]);
	return ELK_OK;
}

elk_result_t
elk_set_fault(elk_t* ctx, const elk_fault_owner_t* owner, const elk_fault_t* fault)
{
	LOCK(ctx);

	if (!owner)
		return fail(ctx, ELK_ERR_INVALID, "a fault owner is required");
	switch (owner->kind)
	{
	case ELK_OBJECT_DEVICE:		{ return device_set_fault(ctx, owner->name, fault); }
	case ELK_OBJECT_ENDPOINT:	{ return api_endpoint_set_fault(ctx, owner->name, fault); }
	default:			{ return fail(ctx, ELK_ERR_INVALID, "a fault belongs to a device or an endpoint"); }
	}
}

elk_result_t
elk_clear_fault(elk_t* ctx, const elk_fault_owner_t* owner, elk_fault_kind_t kind)
{
	LOCK(ctx);

	if (!owner)
		return fail(ctx, ELK_ERR_INVALID, "a fault owner is required");
	switch (owner->kind)
	{
	case ELK_OBJECT_DEVICE:		{ return device_clear_fault(ctx, owner->name, kind); }
	case ELK_OBJECT_ENDPOINT:	{ return api_endpoint_clear_fault(ctx, owner->name, kind); }
	default:			{ return fail(ctx, ELK_ERR_INVALID, "a fault belongs to a device or an endpoint"); }
	}
}

elk_result_t
elk_get_fault(elk_t* ctx, const elk_fault_owner_t* owner, elk_fault_kind_t kind, elk_fault_t* out)
{
	LOCK(ctx);

	if (!owner ||
	    !out)
		return fail(ctx, ELK_ERR_INVALID, "a fault owner and an output are required");
	switch (owner->kind)
	{
	case ELK_OBJECT_DEVICE:		{ return device_get_fault(ctx, owner->name, kind, out); }
	case ELK_OBJECT_ENDPOINT:	{ return api_endpoint_get_fault(ctx, owner->name, kind, out); }
	default:			{ return fail(ctx, ELK_ERR_INVALID, "a fault belongs to a device or an endpoint"); }
	}
}

/** @brief The host's handler and user pointer of one custom fault, the `user` of its trampoline. */
struct custom_fault_holder_t
{
	elk_fault_fn	fn;
	void*		user;
};

/* Internal handler of a fault set through the API: maps the request onto the public types. */
static bool
custom_fault_trampoline(void* user, device_t* dev, const fault_target_t* in_target,
			const fault_request_t* request, bool fired)
{
	const struct custom_fault_holder_t*	holder = user;
	const char*				point = NULL;
	elk_access_t				access;

	if (holder == NULL ||
	    holder->fn == NULL ||
	    in_target == NULL ||
	    request == NULL)
		return false;
	access = (elk_access_t){
		.kind          = ELK_ACCESS_READ,
		.target        = ELK_TARGET_TABLE,
		.function_code = request->fc,
		.protocol      = ELK_PROTOCOL_MODBUS,
	};
	access.payload.table.space   = (elk_modbus_space_t)request->space;
	access.payload.table.address = request->address;
	access.payload.table.count   = request->has_range ? request->count : 0;

	switch (request->fc)
	{
	case FC_WRITE_SINGLE_COIL:
	case FC_WRITE_SINGLE_REGISTER:
	case FC_WRITE_MULTIPLE_COILS:
	case FC_WRITE_MULTIPLE_REGISTERS:
	case FC_MASK_WRITE_REGISTER:
	{
		access.kind = ELK_ACCESS_WRITE;
	} break;
	default: {} break;
	}
	if (!request->has_range)
	{
		access.payload.table.space   = ELK_MODBUS_COIL;
		access.payload.table.address = 0;
	}
	if (in_target->kind == FAULT_TARGET_POINT)
	{
		u32 index = device_find_point(dev, (space_kind_t)in_target->space, in_target->address);

		point = index == DEVICE_MAX_POINTS ? NULL : dev->points[index].name;
	}
	return holder->fn(holder->user, dev->owner, dev->name, point, &access, fired) == ELK_OK;
}

elk_result_t
elk_set_custom_fault(elk_t* ctx, const char* device, const elk_custom_fault_t* in)
{
	fault_custom_t			fault  = fault_custom_defaults();
	struct custom_fault_holder_t*	pool;
	struct custom_fault_holder_t*	holder = NULL;
	const char*			error;
	bool				replaces = false;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!dev ||
	    !in)
		return fail(ctx, ELK_ERR_INVALID, "device and custom fault are required");
	if (dev->custom_running)
		return fail(ctx, ELK_ERR_INVALID, "custom faults cannot be changed from a custom fault handler");
	if ((in->fn == NULL) == (in->script == NULL))
		return fail(ctx, ELK_ERR_INVALID, "a custom fault needs a handler: set fn or script, not both");
	if (in->else_script &&
	    !in->script)
		return fail(ctx, ELK_ERR_INVALID, "else_script needs a script");
	if (in->schedule_count > ELK_MAX_FAULT_STEPS ||
	    in->modbus.fc_count > ELK_MAX_CUSTOM_FAULT_FCS)
		return fail(ctx, ELK_ERR_INVALID, "too many schedule steps or function codes");
	if (!in->name ||
	    strlen(in->name) >= sizeof(fault.name))
		return fail(ctx, ELK_ERR_INVALID, "a custom fault name is 1 to %d characters",
			    (int)sizeof(fault.name) - 1);
	memcpy(fault.name, in->name, strlen(in->name) + 1);
	fault.percent        = in->percent == 0 ? 100 : in->percent;
	fault.every          = in->every;
	fault.fire           = in->fire == 0 ? 1 : in->fire;
	fault.schedule_count = (u8)in->schedule_count;
	for (u32 i = 0; i < in->schedule_count; i++)
	{
		if (in->schedule[i].after_ms > 86400000 ||
		    in->schedule[i].count < 1 ||
		    in->schedule[i].count > 1000000)
			return fail(ctx, ELK_ERR_INVALID,
				    "schedule step %u: after_ms must be 0-86400000 and count 1-1000000", i + 1);
		fault.schedule[i] = (trigger_step_t){
			.after_ms = in->schedule[i].after_ms,
			.count    = in->schedule[i].count,
		};
	}
	fault.fc_count = (u8)in->modbus.fc_count;
	memcpy(fault.fcs, in->modbus.fcs, sizeof(fault.fcs));
	fault.address_filter = in->modbus.address_filter;
	fault.address_first  = in->modbus.address_first;
	fault.address_last   = in->modbus.address_last;
	fault.target.kind    = in->point ? FAULT_TARGET_POINT : FAULT_TARGET_DEVICE;
	if (in->point)
	{
		u32 index = device_find_point_named(dev, in->point);

		if (index == DEVICE_MAX_POINTS ||
		    dev->points[index].space == SPACE_NONE)
			return fail(ctx, ELK_ERR_INVALID, "the custom fault target is not the name of a mapped point");
		fault.target.space   = (u8)dev->points[index].space;
		fault.target.address = dev->points[index].address;
	}
	fault.fn = custom_fault_trampoline;
	error = fault_custom_check(&fault);
	if (error)
		return fail(ctx, ELK_ERR_INVALID, "%s", error);
	if (fault.target.kind == FAULT_TARGET_POINT &&
	    device_find_point(dev, (space_kind_t)fault.target.space, fault.target.address) == DEVICE_MAX_POINTS)
		return fail(ctx, ELK_ERR_INVALID,
			    "the custom fault target is not the first address of a configured point");
	if (in->script)
		return api_script_fault(ctx, dev, &fault, in->script, in->else_script);
	for (u32 i = 0; i < dev->custom_faults.count; i++)
	{
		const fault_custom_t* old = &dev->custom_faults.faults[i];

		if (strncmp(old->name, fault.name, FAULT_CUSTOM_NAME_MAX) == 0)
		{
			replaces = true;
			holder   = old->fn == custom_fault_trampoline ? old->user : NULL;
		}
	}
	if (!replaces &&
	    dev->custom_faults.count >= FAULT_MAX_CUSTOM)
		return fail(ctx, ELK_ERR_INVALID, "a device can have at most %d custom faults",
			    (int)FAULT_MAX_CUSTOM);
	/* One holder per installable fault, allocated on first use and handed out again after a clear. */
	if (!dev->custom_holders)
		dev->custom_holders = ARENA_PUSH_ARRAY_ALIGNED(dev->arena, struct custom_fault_holder_t,
							       FAULT_MAX_CUSTOM,
							       _Alignof(struct custom_fault_holder_t));
	pool = dev->custom_holders;
	if (!pool)
		return fail(ctx, ELK_ERR_NOMEM, "out of memory while installing the custom fault");
	for (u32 i = 0; !holder && i < FAULT_MAX_CUSTOM; i++)
	{
		bool used = false;

		for (u32 f = 0; f < dev->custom_faults.count; f++)
			used = used || dev->custom_faults.faults[f].user == &pool[i];
		if (!used)
			holder = &pool[i];
	}
	if (!holder)
		return fail(ctx, ELK_ERR_NOMEM, "no handler slot left for the custom fault");
	holder->fn   = in->fn;
	holder->user = in->user;
	fault.user   = holder;
	if (!device_install_custom_fault(dev, &fault))
		return fail(ctx, ELK_ERR_INVALID, "cannot install the custom fault");
	return ELK_OK;
}

elk_result_t
elk_clear_custom_fault(elk_t* ctx, const char* device, const char* name)
{
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!dev ||
	    !name)
		return fail(ctx, ELK_ERR_INVALID, "device and custom fault name are required");
	if (dev->custom_running)
		return fail(ctx, ELK_ERR_INVALID, "custom faults cannot be changed from a custom fault handler");
	if (!device_remove_custom_fault(dev, name))
		return fail(ctx, ELK_ERR_INVALID, "the device has no custom fault named '%s'", name);
	return ELK_OK;
}

void
api_custom_fault_info(const device_t* dev, const fault_custom_t* fault, elk_custom_fault_t* out)
{
	memset(out, 0, sizeof(*out));
	out->name           = fault->name;
	out->percent        = fault->percent;
	out->every          = fault->every;
	out->fire           = fault->fire;
	out->schedule_count = fault->schedule_count;
	for (u32 i = 0; i < fault->schedule_count; i++)
	{
		out->schedule[i].after_ms = fault->schedule[i].after_ms;
		out->schedule[i].count    = fault->schedule[i].count;
	}
	out->modbus.fc_count = fault->fc_count;
	memcpy(out->modbus.fcs, fault->fcs, sizeof(out->modbus.fcs));
	out->modbus.address_filter = fault->address_filter;
	out->modbus.address_first  = fault->address_first;
	out->modbus.address_last   = fault->address_last;
	if (fault->target.kind == FAULT_TARGET_POINT)
	{
		u32 at = device_find_point(dev, (space_kind_t)fault->target.space, fault->target.address);

		out->point = at == DEVICE_MAX_POINTS ? NULL : dev->points[at].name;
	}
	if (fault->fn == custom_fault_trampoline)
	{
		const struct custom_fault_holder_t* holder = fault->user;

		out->fn   = holder->fn;
		out->user = holder->user;
	}
}

elk_result_t
elk_custom_fault_info(elk_t* ctx, const char* device, const char* name, elk_custom_fault_t* out)
{
	const fault_custom_t*	fault = NULL;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");
	if (!out ||
	    !name)
		return fail(ctx, ELK_ERR_INVALID, "a custom fault name and somewhere to put it are required");
	for (u32 i = 0; i < dev->custom_faults.count && !fault; i++)
	{
		if (strcmp(dev->custom_faults.faults[i].name, name) == 0)
			fault = &dev->custom_faults.faults[i];
	}
	if (!fault)
		return fail(ctx, ELK_ERR_INVALID, "the device has no custom fault named '%s'", name);
	api_custom_fault_info(dev, fault, out);
	return ELK_OK;
}

