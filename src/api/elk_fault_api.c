/**
 * @file
 * @brief Public C API: device, endpoint and custom faults.
 */
#include "api/elk_internal.h"

elk_fault_t
elk_fault_defaults(elk_fault_kind_t kind)
{
	(void)kind;
	return (elk_fault_t){ .percent = 100, .mode = ELK_CORRUPT_PDU };
}

/* Maps the public fault of one kind onto a fault_t, checking what does not depend on a mode. */
static elk_result_t
fault_from_public(elk_t* ctx, elk_fault_kind_t kind, const elk_fault_t* in, fault_t* fault)
{
	if (kind != ELK_FAULT_DELAY &&
	    kind != ELK_FAULT_RESTART &&
	    in->delay_ms != 0)
		return fail(ctx, ELK_ERR_INVALID, "delay_ms is only valid for kind delay and restart");
	if (kind != ELK_FAULT_ERROR &&
	    in->code != 0)
		return fail(ctx, ELK_ERR_INVALID, "code is only valid for kind error");
	if (in->schedule_count > ELK_FAULT_MAX_STEPS)
		return fail(ctx, ELK_ERR_INVALID, "a schedule has at most %d steps", ELK_FAULT_MAX_STEPS);
	if (in->schedule_count != 0 &&
	    in->percent != 0)
		return fail(ctx, ELK_ERR_INVALID, "percent cannot be combined with a schedule");
	if ((unsigned)in->mode > ELK_CORRUPT_CHECKSUM)
		return fail(ctx, ELK_ERR_INVALID, "invalid corrupt mode");
	*fault = (fault_t){ 0 };
	fault->delay_ms       = in->delay_ms;
	fault->error_code = in->code;
	fault->percent        = in->schedule_count != 0 ? 100 : in->percent;
	fault->corrupt_mode   = kind == ELK_FAULT_CORRUPT ? (fault_corrupt_mode_t)(in->mode + 1) :
				FAULT_CORRUPT_NONE;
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

elk_result_t
elk_device_set_fault(elk_t* ctx, const char* device, elk_fault_kind_t kind, const elk_fault_t* in)
{
	fault_t		fault = { 0 };
	const char*	error = NULL;
	bool		any_endpoint = false;
	elk_result_t	result;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!dev ||
	    !in ||
	    (unsigned)kind >= FAULT_KIND_COUNT)
		return fail(ctx, ELK_ERR_INVALID, "device, fault and a valid fault kind are required");
	result = fault_from_public(ctx, kind, in, &fault);
	if (result != ELK_OK)
		return result;
	for (u32 i = 0; i < ELK_MAX_ENDPOINTS; i++)
	{
		const api_endpoint_t*	endpoint = ctx->endpoints[i];
		elk_transport_t		mode;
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
		error = fault_check((fault_kind_t)kind, &fault,
				    transport_is(mode, TRANSPORT_TCP), transport_is(mode, TRANSPORT_MBAP), false);
		if (error)
			return fail(ctx, ELK_ERR_INVALID, "%s", error);
	}
	if (!any_endpoint)
	{
		error = fault_check((fault_kind_t)kind, &fault, true, false, false);
		if (error)
			return fail(ctx, ELK_ERR_INVALID, "%s", error);
	}
	fault_set_install(&dev->faults, &dev->fault_runtime, (fault_kind_t)kind, &fault);
	return ELK_OK;
}

elk_result_t
elk_device_clear_fault(elk_t* ctx, const char* device, elk_fault_kind_t kind)
{
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!dev ||
	    (unsigned)kind >= FAULT_KIND_COUNT)
		return fail(ctx, ELK_ERR_INVALID, "device and a valid fault kind are required");
	if (!fault_set_remove(&dev->faults, &dev->fault_runtime, (fault_kind_t)kind))
		return fail(ctx, ELK_ERR_INVALID, "fault is not set");
	return ELK_OK;
}

/* Maps a public endpoint fault and checks it against the transport of the endpoint. */
elk_result_t
endpoint_fault_from_public(elk_t* ctx, elk_transport_t transport, elk_fault_kind_t kind,
			   const elk_fault_t* in, fault_t* fault)
{
	const char*	error;
	elk_result_t	result;

	if (in->mode != ELK_CORRUPT_PDU)
		return fail(ctx, ELK_ERR_INVALID, "an endpoint fault corrupts bytes: only corrupt mode pdu applies");
	result = fault_from_public(ctx, kind, in, fault);
	if (result != ELK_OK)
		return result;
	error = endpoint_check_fault(transport, (fault_kind_t)kind, fault);
	if (error)
		return fail(ctx, ELK_ERR_INVALID, "%s", error);
	return ELK_OK;
}

elk_result_t
elk_endpoint_set_fault(elk_t* ctx, const char* name, elk_fault_kind_t kind, const elk_fault_t* in)
{
	api_endpoint_t*	endpoint;
	fault_t		fault = { 0 };
	const char*	error;
	elk_result_t	result;
	LOCK(ctx);

	endpoint = find_endpoint_named(ctx, name);

	if (!endpoint ||
	    !endpoint->in_use ||
	    !in)
		return fail(ctx, ELK_ERR_INVALID, "a running endpoint and a fault are required");
	if ((unsigned)kind >= FAULT_KIND_COUNT)
		return fail(ctx, ELK_ERR_INVALID,
			    "an endpoint fault is one of delay, drop, disconnect, corrupt or restart");
	result = endpoint_fault_from_public(ctx, endpoint->endpoint.transport, kind, in, &fault);
	if (result != ELK_OK)
		return result;
	error = endpoint_set_fault(&endpoint->endpoint, (fault_kind_t)kind, &fault);
	if (error)
		return fail(ctx, ELK_ERR_INVALID, "%s", error);
	return ELK_OK;
}

elk_result_t
elk_endpoint_clear_fault(elk_t* ctx, const char* name, elk_fault_kind_t kind)
{
	api_endpoint_t*	endpoint;
	LOCK(ctx);

	endpoint = find_endpoint_named(ctx, name);

	if (!endpoint ||
	    !endpoint->in_use ||
	    (unsigned)kind >= FAULT_KIND_COUNT)
		return fail(ctx, ELK_ERR_INVALID, "a running endpoint and an endpoint fault kind are required");
	if (!endpoint_clear_fault(&endpoint->endpoint, (fault_kind_t)kind))
		return fail(ctx, ELK_ERR_INVALID, "endpoint fault is not set");
	return ELK_OK;
}

bool
elk_endpoint_fault(elk_t* ctx, const char* name, elk_fault_kind_t kind, elk_fault_t* out)
{
	api_endpoint_t*	endpoint;
	fault_t		fault = { 0 };
	LOCK(ctx);

	endpoint = find_endpoint_named(ctx, name);

	if (!endpoint ||
	    !endpoint->in_use ||
	    !out ||
	    (unsigned)kind >= FAULT_KIND_COUNT)
		return false;
	if (!proto_control_endpoint_fault(&endpoint->endpoint.obs.link, (fault_kind_t)kind, &fault))
		return false;
	*out = (elk_fault_t){
		.percent        = fault.schedule_count ? 0 : fault.percent,
		.delay_ms       = fault.delay_ms,
		.mode           = ELK_CORRUPT_PDU,
		.schedule_count = fault.schedule_count,
	};
	for (u32 i = 0; i < fault.schedule_count; i++)
	{
		out->schedule[i].after_ms = fault.schedule[i].after_ms;
		out->schedule[i].count    = fault.schedule[i].count;
	}
	return true;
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
	elk_fault_target_t			target;
	elk_access_t				access;

	if (holder == NULL ||
	    holder->fn == NULL ||
	    in_target == NULL ||
	    request == NULL)
		return false;
	target = (elk_fault_target_t){ .kind = (elk_fault_target_kind_t)in_target->kind };
	access = (elk_access_t){
		.kind          = ELK_ACCESS_READ,
		.space         = (elk_space_t)request->space,
		.address    = request->address,
		.count         = request->has_range ? request->count : 0,
		.function_code = request->fc,
		.target        = ELK_TARGET_TABLE,
	};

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
		access.space   = ELK_COIL;
		access.address = 0;
	}
	if (in_target->kind == FAULT_TARGET_POINT)
	{
		u32 index = device_find_point(dev, (space_kind_t)in_target->space, in_target->address);

		target.point.name = index == DEVICE_MAX_POINTS ? NULL : dev->points[index].name;
	}
	return holder->fn(holder->user, dev->owner, dev->name, &target, &access, fired) == ELK_OK;
}

elk_custom_fault_t
elk_custom_fault_defaults(void)
{
	elk_custom_fault_t out = { 0 };

	out.percent = 100;
	out.fire    = 1;
	return out;
}

elk_result_t
elk_device_set_custom_fault(elk_t* ctx, const char* device, const elk_custom_fault_t* in)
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
	if (!in->fn)
		return fail(ctx, ELK_ERR_INVALID, "a custom fault needs a handler");
	if (in->schedule_count > ELK_FAULT_MAX_STEPS ||
	    in->fc_count > ELK_CUSTOM_FAULT_MAX_FCS)
		return fail(ctx, ELK_ERR_INVALID, "too many schedule steps or function codes");
	if ((unsigned)in->target.kind >= ELK_FAULT_TARGET_COUNT)
		return fail(ctx, ELK_ERR_INVALID, "invalid custom fault target kind");
	memcpy(fault.name, in->name, sizeof(fault.name));
	fault.percent        = in->percent;
	fault.every          = in->every;
	fault.fire           = in->fire;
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
	fault.fc_count = (u8)in->fc_count;
	memcpy(fault.fcs, in->fcs, sizeof(fault.fcs));
	fault.address_filter = in->address_filter;
	fault.address_first  = in->address_first;
	fault.address_last   = in->address_last;
	fault.target.kind    = (fault_target_kind_t)in->target.kind;
	if (in->target.kind == ELK_FAULT_TARGET_POINT)
	{
		u32 index = in->target.point.name ? device_find_point_named(dev, in->target.point.name) : DEVICE_MAX_POINTS;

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
elk_device_clear_custom_fault(elk_t* ctx, const char* device, const char* name)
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

uint32_t
elk_device_custom_fault_count(elk_t* ctx, const char* device)
{
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return 0;

	return dev ? dev->custom_faults.count : 0;
}

bool
elk_device_custom_fault_at(elk_t* ctx, const char* device, uint32_t index, elk_custom_fault_t* out)
{
	const fault_custom_t*	fault;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		{ fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)"); return false; }

	if (!dev ||
	    !out ||
	    index >= dev->custom_faults.count)
		return false;
	fault = &dev->custom_faults.faults[index];
	memset(out, 0, sizeof(*out));
	memcpy(out->name, fault->name, sizeof(out->name));
	out->percent        = fault->percent;
	out->every          = fault->every;
	out->fire           = fault->fire;
	out->schedule_count = fault->schedule_count;
	for (u32 i = 0; i < fault->schedule_count; i++)
	{
		out->schedule[i].after_ms = fault->schedule[i].after_ms;
		out->schedule[i].count    = fault->schedule[i].count;
	}
	out->fc_count = fault->fc_count;
	memcpy(out->fcs, fault->fcs, sizeof(out->fcs));
	out->address_filter = fault->address_filter;
	out->address_first  = fault->address_first;
	out->address_last   = fault->address_last;
	out->target.kind    = (elk_fault_target_kind_t)fault->target.kind;
	if (fault->target.kind == FAULT_TARGET_POINT)
	{
		u32 at = device_find_point(dev, (space_kind_t)fault->target.space, fault->target.address);

		out->target.point.name = at == DEVICE_MAX_POINTS ? NULL : dev->points[at].name;
	}
	if (fault->fn == custom_fault_trampoline)
	{
		const struct custom_fault_holder_t* holder = fault->user;

		out->fn   = holder->fn;
		out->user = holder->user;
	}
	return true;
}

