/**
 * @file
 * @brief Public C API: devices, points, values, hooks, file records, FIFOs, CANopen objects and function codes.
 */
#include "api/elk_internal.h"

elk_result_t
device_add_empty(elk_t* ctx, const char* name, const elk_id_t* ids, size_t count)
{
	device_t*	dev = NULL;
	const char*	error = ids_check(ids, count);
	const elk_id_t*	unit = ids_find(ids, count, ELK_PROTOCOL_MODBUS);
	const elk_id_t*	mqtt = ids_find(ids, count, ELK_PROTOCOL_MQTT);
	LOCK(ctx);

	if (error)
		return fail(ctx, ELK_ERR_INVALID, "%s", error);
	if (unit &&
	    unit->address > 255)
		return fail(ctx, ELK_ERR_INVALID, "a device's Modbus unit id is 0-255");
	if (mqtt &&
	    mqtt->mqtt &&
	    mqtt->mqtt[0] &&
	    !device_mqtt_prefix_ok(mqtt->mqtt))
		return fail(ctx, ELK_ERR_INVALID, "the mqtt prefix must be at most %d bytes without '+' or '#'",
			    DEVICE_MQTT_PREFIX_MAX - 1);
	if (ctx->device_count >= ENDPOINT_MAX_DEVICES)
		return fail(ctx, ELK_ERR_INVALID, "too many devices (max %d per context)", ENDPOINT_MAX_DEVICES);
	if (!name ||
	    !name_ok(name, DEVICE_NAME_MAX))
		return fail(ctx, ELK_ERR_INVALID, "the device name must be 1 to %d lowercase letters, digits or '-'",
			    DEVICE_NAME_MAX - 1);
	if (find_device_named(ctx, name))
		return fail(ctx, ELK_ERR_INVALID, "device name '%s' is already used", name);
	if (ctx->spare_count)
	{
		dev = ctx->spare[--ctx->spare_count];
		device_reset(dev, os_now_ms());
	}
	else
		dev = device_new(ctx->arena, os_now_ms());
	if (!dev)
		return fail(ctx, ELK_ERR_NOMEM, "out of memory while creating a device");
	dev->has_unit_id = unit != NULL;
	dev->unit_id     = unit ? (u8)unit->address : 0;
	if (mqtt &&
	    mqtt->mqtt)
		strcpy(dev->mqtt_prefix, mqtt->mqtt);
	strcpy(dev->name, name);
	device_adopt(ctx, dev);
	return ELK_OK;
}

elk_result_t
elk_device_add_endpoint(elk_t* ctx, const char* device, const char* id)
{
	u32		count;
	const char*	error;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	count = dev->endpoint_count;
	error = device_add_endpoint(dev, id);
	if (error)
		return fail(ctx, ELK_ERR_INVALID, "%s", error);
	if (dev->endpoint_count != count &&
	    !dev->has_unit_id)
	{
		dev->endpoint_count = count;
		return fail(ctx, ELK_ERR_INVALID, "device '%s' has no unit id, so endpoint '%s' cannot serve it",
			    dev->name, id);
	}
	if (dev->endpoint_count != count)
	{
		/* Another device with this unit id may already be served by `id`. */
		device_t* other = device_find_unit_conflict(ctx->devices, ctx->device_count, dev);

		if (other)
		{
			dev->endpoint_count = count;
			return fail(ctx, ELK_ERR_INVALID,
				    "unit id %u of device '%s' is already used by device '%s' on endpoint '%s'",
				    dev->unit_id, dev->name, other->name, id);
		}
		device_t* clash = dev->any_unit ?
			device_find_any_unit_clash(ctx->devices, ctx->device_count, dev) : NULL;

		if (clash)
		{
			dev->endpoint_count = count;
			return fail(ctx, ELK_ERR_INVALID,
				    "devices '%s' and '%s' both answer every unit id on endpoint '%s'",
				    clash->name, dev->name, id);
		}
	}
	return ELK_OK;
}

elk_result_t
elk_device_remove_endpoint(elk_t* ctx, const char* device, const char* id)
{
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!dev ||
	    !id)
		return ELK_ERR_INVALID;
	if (!device_bound_to(dev, id))
		return fail(ctx, ELK_ERR_INVALID, "device '%s' is not assigned to endpoint '%s'", dev->name, id);
	for (u32 i = 0; i < ELK_MAX_ENDPOINTS; i++)
	{
		const api_endpoint_t*	endpoint = ctx->endpoints[i];

		for (u32 d = 0; endpoint && endpoint->in_use && d < endpoint->device_count; d++)
		{
			if (endpoint->devices[d] == dev &&
			    strcmp(endpoint->strings.id, id) == 0)
				return fail(ctx, ELK_ERR_INVALID,
					    "endpoint '%s' serves device '%s'; remove the endpoint first", id, dev->name);
		}
	}
	device_remove_endpoint(dev, id);
	return ELK_OK;
}

/** @brief Puts @p name at position @p n of the list when the buffer has room, and returns n + 1. */
static size_t
list_put(const elk_list_t* out, size_t n, const char* name)
{
	if (n < out->cap)
		out->names[n] = name;
	return n + 1;
}

elk_result_t
elk_list(elk_t* ctx, elk_object_kind_t what, const char* of, elk_list_t* out)
{
	size_t	n = 0;
	LOCK(ctx);

	if (!out ||
	    (out->cap && !out->names))
		return fail(ctx, ELK_ERR_INVALID, "the list needs a buffer");
	switch (what) {
	case ELK_OBJECT_DEVICE: {
		if (of)
		{
			/* The devices the endpoint serves. */
			const api_endpoint_t*	endpoint = find_endpoint_named(ctx, of);

			if (!endpoint ||
			    !endpoint->in_use)
				return fail(ctx, ELK_ERR_INVALID, "no endpoint is named '%s'", of);
			for (u32 i = 0; i < endpoint->device_count; i++)
				n = list_put(out, n, endpoint->devices[i]->name);
		}
		else
		{
			for (u32 i = 0; i < ctx->device_count; i++)
				n = list_put(out, n, ctx->devices[i]->name);
		}
	} break;
	case ELK_OBJECT_POINT:
	case ELK_OBJECT_CUSTOM_FAULT: {
		const device_t*	dev = of ? find_device_named(ctx, of) : NULL;

		if (!dev)
			return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", of ? of : "(null)");
		if (what == ELK_OBJECT_POINT)
		{
			/* Every point has a name (elk_device_add_point() requires one); a config names its own. */
			for (u32 i = 0; i < dev->point_count; i++)
			{
				if (dev->points[i].name)
					n = list_put(out, n, dev->points[i].name);
			}
		}
		else
		{
			for (u32 i = 0; i < dev->custom_faults.count; i++)
				n = list_put(out, n, dev->custom_faults.faults[i].name);
		}
	} break;
	case ELK_OBJECT_ENDPOINT: {
		if (of)
		{
			/* The ids of the endpoints the device is assigned to. */
			const device_t*	dev = find_device_named(ctx, of);

			if (!dev)
				return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", of);
			for (u32 i = 0; i < dev->endpoint_count; i++)
				n = list_put(out, n, dev->endpoints[i]);
		}
		else
		{
			for (u32 i = 0; i < ELK_MAX_ENDPOINTS; i++)
			{
				if (ctx->endpoints[i] &&
				    ctx->endpoints[i]->in_use)
					n = list_put(out, n, ctx->endpoints[i]->strings.id);
			}
		}
	} break;
	case ELK_OBJECT_REMOTE: {
		if (of)
			return fail(ctx, ELK_ERR_INVALID, "remotes are listed for the whole context only");
		for (u32 i = 0; i < remote_hub_live(&ctx->remotes); i++)
			n = list_put(out, n, remote_hub_nth(&ctx->remotes, i)->name);
	} break;
	default: {
		return fail(ctx, ELK_ERR_INVALID, "unknown object kind %d", (int)what);
	} break;
	}
	out->count = n;
	return ELK_OK;
}

elk_result_t
elk_remove_device(elk_t* ctx, const char* device)
{
	u32	index = 0;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!dev ||
	    !ctx)
		return ELK_ERR_INVALID;
	while (index < ctx->device_count &&
	       ctx->devices[index] != dev)
		index++;
	if (index == ctx->device_count)
		return fail(ctx, ELK_ERR_INVALID, "the device is not (or no longer) in the context");
	for (u32 i = 0; i < ELK_MAX_ENDPOINTS; i++)
	{
		const api_endpoint_t*	endpoint = ctx->endpoints[i];

		for (u32 d = 0; endpoint && endpoint->in_use && d < endpoint->device_count; d++)
		{
			if (endpoint->devices[d] == dev)
				return fail(ctx, ELK_ERR_INVALID,
					    "device '%s' is served by an open endpoint; remove the endpoint first",
					    dev->name);
		}
	}
	remote_hub_forget_device(&ctx->remotes, dev);
	for (u32 i = index + 1; i < ctx->device_count; i++)
		ctx->devices[i - 1] = ctx->devices[i];
	ctx->devices[--ctx->device_count] = NULL;
	/* The devices after the removed one moved up, so their indexes changed. */
	name_map_clear(ctx->device_names);
	for (u32 i = 0; i < ctx->device_count; i++)
		name_map_put(ctx->device_names, ctx->devices[i]->name, i);
	if (ctx->spare_count < ENDPOINT_MAX_DEVICES)
		ctx->spare[ctx->spare_count++] = dev;
	return ELK_OK;
}

elk_result_t
elk_device_info(elk_t* ctx, const char* device, elk_device_info_t* out)
{
	u32	n = 0;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!out)
		return fail(ctx, ELK_ERR_INVALID, "the device info needs somewhere to go");
	memset(out, 0, sizeof(*out));
	out->name    = dev->name;
	if (dev->has_unit_id)
		out->ids[n++] = (elk_id_t){ .protocol = ELK_PROTOCOL_MODBUS, .address = dev->unit_id };
	if (dev->mqtt_prefix[0])
		out->ids[n++] = (elk_id_t){ .protocol = ELK_PROTOCOL_MQTT, .mqtt = dev->mqtt_prefix };
	out->any_unit = dev->any_unit;
	for (u32 i = 0; i < dev->point_count; i++)
	{
		if (dev->points[i].space != SPACE_NONE)
			out->point_count[dev->points[i].space]++;
	}
	for (u32 i = 0; i < FAULT_KIND_COUNT; i++)
	{
		const fault_t*	fault = &dev->faults.by_kind[i];
		elk_fault_kind_t	kind = fault_kind_to_public((fault_kind_t)i, fault->corrupt_mode);

		if ((dev->faults.present & FAULT_BIT(i)) == 0)
			continue;
		out->faults[kind].present        = true;
		out->faults[kind].scheduled      = fault->schedule_id != 0;
		out->faults[kind].percent        = fault->percent;
		out->faults[kind].delay_ms       = i == FAULT_DELAY ? fault->delay_ms : 0;
		out->faults[kind].down_ms        = i == FAULT_RESTART ? fault->delay_ms : 0;
		out->faults[kind].code           = fault->error_code;
	}
	out->function_count = dev->function_count;
	for (u32 i = 0; i < dev->function_count; i++)
	{
		out->functions[i].id.modbus = dev->functions[i].modbus_code;
		out->functions[i].name = dev->functions[i].name;
	}
	if (dev->gateway &&
	    dev->owner &&
	    dev->gateway_remote < dev->owner->remotes.count)
	{
		out->gateway      = dev->owner->remotes.remotes[dev->gateway_remote]->name;
		out->gateway_unit = dev->gateway_unit;
	}
	return ELK_OK;
}

/** @brief A point's callback and its user pointer, the `user` of the trampoline. */
struct point_hook_t
{
	elk_point_fn	fn;
	void*		user;
};

/* Device-level callback: maps the layer-neutral access onto the public one. */
static void
point_trampoline(void* user, device_t* dev, const device_access_t* in)
{
	const struct point_hook_t*	hook   = user;
	elk_access_t			access = {
		.kind          = in->write ? ELK_ACCESS_WRITE : ELK_ACCESS_READ,
		.space         = (elk_space_t)in->space,
		.address       = in->address,
		.count         = in->count,
		.values        = in->values,
		.function_code = in->function_code,
		.target        = (elk_access_target_t)in->target,
		.file          = in->file_no,
		.node          = in->node_id,
		.subindex      = in->subindex,
		.index         = in->index,
		.data          = in->data,
		.data_len      = in->data_len,
	};

	hook->fn(hook->user, dev->owner, dev->name, &access);
}

/**
 * @brief Installs (or, with @p fn NULL, removes) one point callback, keeping the holder across
 *        replacements and the device's point_hooks counter in step. The context lock is held.
 */
static elk_result_t
point_hook_install(device_t* dev, device_point_fn* slot_fn, void** slot_user,
		   elk_point_fn fn, void* user)
{
	struct point_hook_t*	hook = NULL;

	if (!fn)
	{
		/* The holder stays in the slot, unused, for the next install: the arena never frees. */
		if (*slot_fn)
			dev->point_hooks--;
		*slot_fn = NULL;
		return ELK_OK;
	}
	hook = *slot_user ? *slot_user
		: ARENA_PUSH_ARRAY_ALIGNED(dev->arena, struct point_hook_t, 1, _Alignof(struct point_hook_t));
	if (!hook)
		return fail(dev->owner, ELK_ERR_NOMEM, "out of memory while installing the callback");
	hook->fn   = fn;
	hook->user = user;
	if (!*slot_fn)
		dev->point_hooks++;
	*slot_fn   = point_trampoline;
	*slot_user = hook;
	return ELK_OK;
}

/**
 * @brief Sets or clears the on-read or on-write callback of the point that starts at
 *        @p address; the context lock is held.
 */
static elk_result_t
point_on_event(elk_t* ctx, const char* device, const char* point,
	       action_event_t event, elk_point_fn fn, void* user)
{
	u32	index = 0;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");
	if (!point)
		return fail(ctx, ELK_ERR_INVALID, "a point name is required");
	index = device_find_point_named(dev, point);
	if (index == DEVICE_MAX_POINTS)
		return fail(ctx, ELK_ERR_INVALID, "no point is named '%s'", point);
	if (event == ACTION_ON_READ)
		return point_hook_install(dev, &dev->points[index].on_read,
					  &dev->points[index].on_read_user, fn, user);
	return point_hook_install(dev, &dev->points[index].on_write,
				  &dev->points[index].on_write_user, fn, user);
}

elk_result_t
elk_point_info(elk_t* ctx, const char* device, const char* name, elk_point_t* out)
{
	const point_t*	point;
	u32		n = 0;
	u32		index;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");
	if (!out ||
	    !name)
		return fail(ctx, ELK_ERR_INVALID, "a point name and somewhere to put it are required");
	index = device_find_point_named(dev, name);
	if (index == DEVICE_MAX_POINTS)
		return fail(ctx, ELK_ERR_INVALID, "no point is named '%s'", name);
	point = &dev->points[index];
	memset(out, 0, sizeof(*out));
	if (point->space != SPACE_NONE)
		out->ids[n++] = ELK_MODBUS_POINT((elk_space_t)point->space, point->address);
	if (point->mqtt_topic)
		out->ids[n++] = ELK_MQTT(point->mqtt_topic);
	out->type        = (elk_value_type_t)point->type;
	out->word_order  = (elk_word_order_t)point->order;
	if (point->has_range)
	{
		/* The start is the static value; a point with its own start (ramp, sine, lag) reports 0. */
		f64	min   = point->range_min;
		f64	max   = point->range_max;
		f64	start = point->kind == POINT_STATIC ||
				(point->kind == POINT_MODEL &&
				 point->model.shape == MODEL_BASE) ? point->static_value : 0;

		out->type = (elk_value_type_t)((unsigned)out->type | ELK_RANGED);
		switch (point->type)
		{
		case VT_U16: { out->range.as_u16 = (__typeof__(out->range.as_u16)){ (uint16_t)min, (uint16_t)max, (uint16_t)start }; } break;
		case VT_S16: { out->range.as_s16 = (__typeof__(out->range.as_s16)){ (int16_t)min, (int16_t)max, (int16_t)start }; } break;
		case VT_U32: { out->range.as_u32 = (__typeof__(out->range.as_u32)){ (uint32_t)min, (uint32_t)max, (uint32_t)start }; } break;
		case VT_S32: { out->range.as_s32 = (__typeof__(out->range.as_s32)){ (int32_t)min, (int32_t)max, (int32_t)start }; } break;
		case VT_F32: { out->range.as_f32 = (__typeof__(out->range.as_f32)){ (float)min, (float)max, (float)start }; } break;
		case VT_F64: { out->range.as_f64 = (__typeof__(out->range.as_f64)){ min, max, start }; } break;
		case VT_U64: { out->range.as_u64 = (__typeof__(out->range.as_u64)){ (uint64_t)min, (uint64_t)max, (uint64_t)start }; } break;
		case VT_S64: { out->range.as_s64 = (__typeof__(out->range.as_s64)){ (int64_t)min, (int64_t)max, (int64_t)start }; } break;
		case VT_BOOL:
		case VT_STRING: break;
		default: { INVALID_CODE_PATH; } break;
		}
	}
	out->byte_order  = (elk_byte_order_t)point->byte_order;
	switch (point->kind)
	{
	case POINT_RAMP: { out->kind = ELK_POINT_RAMP; } break;
	case POINT_CLOCK: { out->kind = ELK_POINT_CLOCK; } break;
	case POINT_MACHINE: { out->kind = ELK_POINT_MACHINE; } break;
	case POINT_MODEL:
	{
		out->kind = point->model.shape == MODEL_SINE ? ELK_POINT_SINE :
			    point->model.shape == MODEL_LAG  ? ELK_POINT_LAG : ELK_POINT_MODEL;
	} break;
	default: { out->kind = ELK_POINT_STATIC; } break;
	}
	if (point->model.shape == MODEL_SINE)
	{
		out->sine.offset    = point->model.offset;
		out->sine.amplitude = point->model.amplitude;
		out->sine.period_ms = point->model.period_ms;
		out->sine.phase_deg = point->model.phase_deg;
	}
	if (point->model.shape == MODEL_LAG)
	{
		out->lag.target          = point->model.target_value;
		if (point->model.target_is_point)
		{
			u32 followed = device_find_point(dev, (space_kind_t)point->model.target_space,
							 point->model.target_address);

			out->lag.target_point = followed == DEVICE_MAX_POINTS ? NULL : dev->points[followed].name;
		}
		out->lag.tau_ms          = point->model.tau_ms;
		out->lag.has_initial     = point->model.has_initial;
		out->lag.initial         = point->model.initial;
		out->lag.gain            = point->model.gain;
		out->lag.offset          = point->model.offset;
	}
	out->noise.amplitude = point->model.noise.amplitude;
	out->noise.every_ms  = point->model.noise.every_ms;
	out->noise.gaussian  = point->model.noise.gaussian;
	out->degradation.after_ms              = point->model.degradation.after_ms;
	out->degradation.drift_per_hour        = point->model.degradation.drift_per_hour;
	out->degradation.noise_growth_per_hour = point->model.degradation.noise_growth_per_hour;
	out->degradation.has_stuck             = point->model.degradation.has_stuck;
	out->degradation.stuck_after_ms        = point->model.degradation.stuck_after_ms;
	out->degradation.has_fail              = point->model.degradation.has_fail;
	out->degradation.fail_after_ms         = point->model.degradation.fail_after_ms;
	out->length      = point->length;
	out->read_only   = point->read_only;
	out->clock_field = (elk_clock_field_t)point->clock_field;
	out->clock_utc   = point->clock_utc;
	out->note        = point->note;
	out->unit        = point->unit;
	out->name        = point->name;
	out->readable    = point->readable;
	if (point->on_read)
	{
		const struct point_hook_t* hook = point->on_read_user;

		out->on_read      = hook->fn;
		out->on_read_user = hook->user;
	}
	if (point->on_write)
	{
		const struct point_hook_t* hook = point->on_write_user;

		out->on_write      = hook->fn;
		out->on_write_user = hook->user;
	}
	return ELK_OK;
}

bool
elk_device_action_at(elk_t* ctx, const char* device, uint32_t index, elk_action_t* out)
{
	const action_instance_t* inst;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		{ fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)"); return false; }

	inst = device_action_at(dev, index);

	if (!inst || !out)
		return false;
	memset(out, 0, sizeof(*out));
	out->space       = (elk_space_t)inst->space;
	out->address     = inst->address;
	out->on_write    = inst->event == ACTION_ON_WRITE;
	out->name        = inst->name;
	out->param_count = inst->param_count;
	for (u32 i = 0; i < inst->param_count && i < ARRAY_COUNT(out->params); i++)
	{
		out->params[i].name    = inst->defs[i].name;
		out->params[i].is_bool = inst->vars[i].type == VAL_BOOL;
		out->params[i].flag    = inst->vars[i].b;
		out->params[i].number  = inst->vars[i].n;
	}
	return true;
}

elk_result_t
elk_device_set_action_param(elk_t* ctx, const char* device, const char* point, bool on_write,
			    const char* name, double value)
{
	action_event_t	event = on_write ? ACTION_ON_WRITE : ACTION_ON_READ;
	val_t		current = { 0 };
	val_t		next = { 0 };
	u32		index;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!point ||
	    !name)
		return fail(ctx, ELK_ERR_INVALID, "a point name and a parameter name are required");
	index = device_find_point_named(dev, point);
	if (index == DEVICE_MAX_POINTS)
		return fail(ctx, ELK_ERR_INVALID, "no point is named '%s'", point);
	if (!device_action_param_get(dev, dev->points[index].space, dev->points[index].address, event, name, &current))
	{
		return fail(ctx, ELK_ERR_INVALID, "no parameter '%s' on the %s action of point '%s'", name,
			    on_write ? "on-write" : "on-read", point);
	}
	if (!isfinite(value))
		return fail(ctx, ELK_ERR_INVALID, "parameter value must be a finite number");
	next.type = current.type;
	if (current.type == VAL_BOOL)
	{
		if (value != 0 &&
		    value != 1)
			return fail(ctx, ELK_ERR_INVALID, "boolean parameter '%s' takes 0 or 1", name);
		next.b = value != 0;
	}
	else
		next.n = value;
	device_action_param_set(dev, dev->points[index].space, dev->points[index].address, event, name, &next);
	return ELK_OK;
}

elk_result_t
elk_device_get_action_param(elk_t* ctx, const char* device, const char* point, bool on_write,
			    const char* name, double* out)
{
	val_t		v = { 0 };
	u32		index;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!point ||
	    !name ||
	    !out)
		return fail(ctx, ELK_ERR_INVALID, "a point name, a parameter name and an output are required");
	index = device_find_point_named(dev, point);
	if (index == DEVICE_MAX_POINTS)
		return fail(ctx, ELK_ERR_INVALID, "no point is named '%s'", point);
	if (!device_action_param_get(dev, dev->points[index].space, dev->points[index].address,
				     on_write ? ACTION_ON_WRITE : ACTION_ON_READ, name, &v))
	{
		return fail(ctx, ELK_ERR_INVALID, "no parameter '%s' on the %s action of point '%s'", name,
			    on_write ? "on-write" : "on-read", point);
	}
	*out = v.type == VAL_BOOL ? (v.b ? 1 : 0) : v.n;
	return ELK_OK;
}

/* Fails when a point of @p dev with @p topic would publish, under @p prefix, where a point of
 * another device of the context does. device_add_point() checks the points of @p dev itself. */
static elk_result_t
mqtt_topic_clash(elk_t* ctx, const device_t* dev, const char* prefix, const char* topic)
{
	char		path[DEVICE_MQTT_PATH_MAX];
	const device_t*	owner;
	u32		index = 0;

	if (!prefix[0])
		return ELK_OK;
	device_mqtt_path(prefix, topic, path);
	owner = device_mqtt_find(ctx->devices, ctx->device_count, path, dev, &index);
	if (owner)
		return fail(ctx, ELK_ERR_INVALID, "devices '%s' and '%s' would publish the same mqtt topic '%s'",
			    owner->name, dev->name, path);
	return ELK_OK;
}

elk_result_t
elk_device_add_point(elk_t* ctx, const char* device, const elk_point_t* in)
{
	point_t		point = { 0 };
	lag_follow_t	follow = { 0 };
	bool		follows = false;
	const char*	error = NULL;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!dev ||
	    !in)
		return fail(ctx, ELK_ERR_INVALID, "device and point are required");
	if (dev->gateway)
		return fail(ctx, ELK_ERR_INVALID, "device '%s' is a gateway, it has no points", dev->name);
	if (!ids_find(in->ids, ELK_PROTOCOL_COUNT, ELK_PROTOCOL_MODBUS) &&
	    (in->on_read ||
	     in->on_write))
		return fail(ctx, ELK_ERR_INVALID,
			    "on_read and on_write need a Modbus mapping: no client can read or write an unmapped point");
	if (!in->name)
		return fail(ctx, ELK_ERR_INVALID, "point name must be 1 to %d lowercase letters, digits or '-'",
			    DEVICE_POINT_NAME_MAX - 1);
	if (in->kind == ELK_POINT_LAG &&
	    in->lag.target_point)
	{
		u32 followed = strcmp(in->lag.target_point, in->name) == 0 ?
			DEVICE_MAX_POINTS : device_find_point_named(dev, in->lag.target_point);

		if (followed == DEVICE_MAX_POINTS ||
		    dev->points[followed].space == SPACE_NONE)
			return fail(ctx, ELK_ERR_INVALID,
				    "lag target '%s' is not a mapped point already defined on the device (define it first; a point cannot follow itself)",
				    in->lag.target_point);
		follow = (lag_follow_t){ .space = dev->points[followed].space, .address = dev->points[followed].address };
		follows = true;
	}
	error = point_from_public(in, follows ? &follow : NULL, &point);
	if (error)
		return fail(ctx, ELK_ERR_INVALID, "%s", error);
	if (point.mqtt_topic &&
	    point.mqtt_topic[0] &&
	    device_mqtt_topic_ok(point.mqtt_topic) &&
	    mqtt_topic_clash(ctx, dev, dev->mqtt_prefix, point.mqtt_topic) != ELK_OK)
		return ELK_ERR_INVALID;
	error = device_add_point(dev, &point);
	if (error)
		return fail(ctx, ELK_ERR_INVALID, "%s %u: %s", space_name(point.space),
			    point.address, error);
	if (in->on_read ||
	    in->on_write)
	{
		point_t*	stored = &dev->points[dev->point_count - 1];
		elk_result_t	result = point_hook_install(dev, &stored->on_read,
							    &stored->on_read_user,
							    in->on_read, in->on_read_user);

		if (result != ELK_OK)
			return result;
		return point_hook_install(dev, &stored->on_write, &stored->on_write_user,
					  in->on_write, in->on_write_user);
	}
	return ELK_OK;
}

elk_result_t
elk_device_read_registers(elk_t* ctx, const char* device, elk_space_t space, uint32_t address,
			  uint32_t count, uint16_t* out)
{
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if ((unsigned)space >= SPACE_COUNT ||
	    count == 0 ||
	    !out)
		return fail(ctx, ELK_ERR_INVALID, "invalid table, count or output buffer");
	device_tick(dev, os_now_ms());
	if (!device_read(dev, (space_kind_t)space, address, count, out))
		return fail(ctx, ELK_ERR_INVALID, "an address in %u..%u is undefined or out of range",
			    address, address + count - 1);
	return ELK_OK;
}

/** @brief Writes raw registers as a client write would; the lock is held and @p dev is a device of @p ctx. */
static elk_result_t
registers_write(elk_t* ctx, device_t* dev, elk_space_t space, uint32_t address, uint32_t count, const uint16_t* in)
{
	if ((unsigned)space >= SPACE_COUNT ||
	    count == 0 ||
	    !in)
		return fail(ctx, ELK_ERR_INVALID, "invalid table, count or input buffer");
	if (space_is_bit((space_kind_t)space))
	{
		for (u32 i = 0; i < count; i++)
		{
			if (in[i] > 1)
				return fail(ctx, ELK_ERR_INVALID, "bit tables accept only 0 or 1");
		}
	}
	device_tick(dev, os_now_ms());
	if (!device_write_in_limits(dev, (space_kind_t)space, address, count, in))
		return fail(ctx, ELK_ERR_INVALID, "the write takes a point in %u..%u outside its range",
			    address, address + count - 1);
	if (!device_write(dev, (space_kind_t)space, address, count, in))
		return fail(ctx, ELK_ERR_INVALID,
			    "an address in %u..%u is undefined, out of range or driven by a machine or the host",
			    address, address + count - 1);
	return ELK_OK;
}

elk_result_t
elk_device_write_registers(elk_t* ctx, const char* device, elk_space_t space, uint32_t address,
			   uint32_t count, const uint16_t* in)
{
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");
	return registers_write(ctx, dev, space, address, count, in);
}

/** @brief Sets the member of @p out that matches @p type to the number @p n, saturating 64-bit integers. */
static void
scalar_from_number(value_type_t type, f64 n, elk_scalar_t* out)
{
	switch (type)
	{
		case VT_BOOL: { out->as_bool = n != 0; } break;
		case VT_U16: { out->as_u16 = (u16)n; } break;
		case VT_S16: { out->as_s16 = (s16)n; } break;
		case VT_U32: { out->as_u32 = (u32)n; } break;
		case VT_S32: { out->as_s32 = (s32)n; } break;
		case VT_F32: { out->as_f32 = (float)n; } break;
		case VT_F64: { out->as_f64 = n; } break;
		case VT_U64: { out->as_u64 = n <= 0 ? 0 : (n >= 18446744073709551615.0 ? UINT64_MAX : (u64)n); } break;
		case VT_S64: { out->as_s64 = n >= 9223372036854775807.0 ? INT64_MAX : (n <= -9223372036854775808.0 ? INT64_MIN : (s64)n); } break;
		default: INVALID_CODE_PATH;
	}
}

/** @brief Reads point @p index into @p out, in the type of the point. */
static elk_result_t
point_get(elk_t* ctx, device_t* dev, u32 index, elk_value_t* out, const char* what)
{
	const point_t*	point = NULL;
	val_t		val;
	f64		n = 0;

	if (!dev || !out)
		return fail(ctx, ELK_ERR_INVALID, "a device and an output pointer are required");
	if (index == DEVICE_MAX_POINTS)
		return fail(ctx, ELK_ERR_INVALID, "no point %s", what);
	point = &dev->points[index];
	out->type = (elk_value_type_t)point->type;
	if (point->type == VT_STRING)
	{
		if (!device_get_string(dev, point->space, point->address, out->text, out->text_size))
			return fail(ctx, ELK_ERR_INVALID, "the text of the point %s does not fit in the buffer", what);
		return ELK_OK;
	}
	if (!device_get_point_at(dev, index, &val))
		return fail(ctx, ELK_ERR_INVALID, "no point %s", what);
	n = val.type == VAL_BOOL ? (val.b ? 1.0 : 0.0) : val.n;
	scalar_from_number((value_type_t)point->type, n, &out->value);
	return ELK_OK;
}

/** @brief Checks @p in against point @p index and converts a numeric value to the library's form. */
static elk_result_t
point_value(elk_t* ctx, device_t* dev, u32 index, const elk_value_t* in, val_t* out, const char* what)
{
	const f64	limit = 9007199254740992.0;
	f64		n = 0;

	if (!dev || !in)
		return fail(ctx, ELK_ERR_INVALID, "a device and a value are required");
	if (index == DEVICE_MAX_POINTS)
		return fail(ctx, ELK_ERR_INVALID, "no point %s", what);
	if (dev->points[index].type == VT_STRING)
	{
		if (((unsigned)in->type & ELK_TYPE_MASK) != ELK_TYPE_STRING ||
		    !in->text)
			return fail(ctx, ELK_ERR_INVALID, "the point %s holds text", what);
		return ELK_OK;
	}
	switch ((elk_value_type_t)((unsigned)in->type & ELK_TYPE_MASK))
	{
		case ELK_TYPE_BOOL: { n = in->value.as_bool ? 1.0 : 0.0; } break;
		case ELK_TYPE_U16: { n = in->value.as_u16; } break;
		case ELK_TYPE_S16: { n = in->value.as_s16; } break;
		case ELK_TYPE_U32: { n = in->value.as_u32; } break;
		case ELK_TYPE_S32: { n = in->value.as_s32; } break;
		case ELK_TYPE_F32: { n = in->value.as_f32; } break;
		case ELK_TYPE_F64: { n = in->value.as_f64; } break;
		case ELK_TYPE_U64:
		{
			if (in->value.as_u64 > (u64)limit)
				return fail(ctx, ELK_ERR_INVALID, "an integer above 2^53 does not fit the point %s", what);
			n = (f64)in->value.as_u64;
		} break;
		case ELK_TYPE_S64:
		{
			if (in->value.as_s64 > (s64)limit ||
			    in->value.as_s64 < -(s64)limit)
				return fail(ctx, ELK_ERR_INVALID, "an integer above 2^53 does not fit the point %s", what);
			n = (f64)in->value.as_s64;
		} break;
		case ELK_TYPE_STRING: { return fail(ctx, ELK_ERR_INVALID, "the point %s is not text", what); } break;
		default: return fail(ctx, ELK_ERR_INVALID, "unknown value type %d", (int)in->type);
	}
	if (dev->points[index].type == VT_BOOL)
	{
		out->type = VAL_BOOL;
		out->b    = n != 0;
		return ELK_OK;
	}
	if (!device_value_in_limits(dev, index, n))
		return fail(ctx, ELK_ERR_INVALID, "the value is outside the range of the point %s", what);
	out->type = VAL_NUM;
	out->n    = n;
	return ELK_OK;
}

elk_result_t
elk_device_read(elk_t* ctx, const char* device, const char* name, elk_value_t* out)
{
	char	what[DEVICE_POINT_NAME_MAX + 16];
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!dev ||
	    !name)
		return fail(ctx, ELK_ERR_INVALID, "a device and a point name are required");
	device_tick(dev, os_now_ms());
	snprintf(what, sizeof(what), "named '%s'", name);
	return point_get(ctx, dev, device_find_point_named(dev, name), out, what);
}

elk_result_t
elk_device_write(elk_t* ctx, const char* device, const char* name, const elk_value_t* value,
		 elk_write_mode_t mode)
{
	val_t		val = { 0 };
	char		what[DEVICE_POINT_NAME_MAX + 16];
	u32		index = 0;
	elk_result_t	result = ELK_OK;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!name)
		return fail(ctx, ELK_ERR_INVALID, "a device and a point name are required");
	if (mode != ELK_WRITE_AS_CLIENT &&
	    mode != ELK_WRITE_HOST_OWNED)
		return fail(ctx, ELK_ERR_INVALID, "unknown write mode %d", (int)mode);
	device_tick(dev, os_now_ms());
	snprintf(what, sizeof(what), "named '%s'", name);
	index  = device_find_point_named(dev, name);
	result = point_value(ctx, dev, index, value, &val, what);
	if (result != ELK_OK)
		return result;
	if (mode == ELK_WRITE_AS_CLIENT)
	{
		const point_t*	point = &dev->points[index];
		uint16_t	regs[DEVICE_MAX_STRING_REGISTERS > 4 ? DEVICE_MAX_STRING_REGISTERS : 4];
		size_t		count = 4;
		elk_value_t	encoded = { .type = (elk_value_type_t)point->type };

		if (point->space == SPACE_NONE)
			return fail(ctx, ELK_ERR_INVALID,
				    "the point %s has no Modbus mapping, so it cannot be written as a client", what);
		if (point->type == VT_STRING)
		{
			encoded.text = value->text;
			count        = point->length;
		}
		else if (point->type == VT_BOOL)
		{
			regs[0] = val.b ? 1 : 0;
			count   = 1;
		}
		else
			scalar_from_number(point->type, val.n, &encoded.value);
		if (point->type != VT_BOOL &&
		    elk_value_to_registers(&encoded, (elk_word_order_t)point->order,
					   (elk_byte_order_t)point->byte_order, regs, &count) != ELK_OK)
			return fail(ctx, ELK_ERR_INVALID, "the value does not fit the registers of the point %s", what);
		return registers_write(ctx, dev, (elk_space_t)point->space, point->address, (uint32_t)count, regs);
	}
	if (dev->points[index].type == VT_STRING)
	{
		if (!device_set_string(dev, dev->points[index].space, dev->points[index].address, value->text))
			return fail(ctx, ELK_ERR_INVALID, "the text is longer than its registers (point %s)", what);
		return ELK_OK;
	}
	if (!device_set_point_at(dev, index, &val))
		return fail(ctx, ELK_ERR_INVALID, "no point %s", what);
	return ELK_OK;
}

/** @brief The host's hook and user pointer of one device, the `user` of its trampoline. */
struct access_hook_t
{
	elk_access_fn fn;
	void*		user;
};

/* Device-level hook: maps the layer-neutral access onto the public one. */
static u8
access_trampoline(void* user, device_t* dev, const device_access_t* in)
{
	const struct access_hook_t*	hook   = user;
	elk_access_t			access = {
		.kind          = in->write ? ELK_ACCESS_WRITE : ELK_ACCESS_READ,
		.space         = (elk_space_t)in->space,
		.address    = in->address,
		.count         = in->count,
		.values        = in->values,
		.function_code = in->function_code,
		.target        = (elk_access_target_t)in->target,
		.file          = in->file_no,
		.node          = in->node_id,
		.subindex      = in->subindex,
		.index         = in->index,
		.data          = in->data,
		.data_len      = in->data_len,
	};

	return hook->fn(hook->user, dev->owner, dev->name, &access);
}

/** @brief The host's post-write hook and user pointer of one device, the `user` of its trampoline. */
struct written_hook_t
{
	elk_written_fn fn;
	void*		user;
};

static void
written_trampoline(void* user, device_t* dev, const device_access_t* in)
{
	const struct written_hook_t*	hook   = user;
	elk_access_t			access = {
		.kind          = ELK_ACCESS_WRITE,
		.space         = (elk_space_t)in->space,
		.address    = in->address,
		.count         = in->count,
		.values        = in->values,
		.function_code = in->function_code,
		.target        = (elk_access_target_t)in->target,
		.file          = in->file_no,
	};

	hook->fn(hook->user, dev->owner, dev->name, &access);
}

elk_result_t
elk_device_add_file_record(elk_t* ctx, const char* device, uint16_t file, uint16_t record, uint16_t count,
			      const uint16_t* values)
{
	const char*	error = NULL;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!dev ||
	    !values)
		return fail(ctx, ELK_ERR_INVALID, "device and values are required");
	error = device_add_file_record(dev, file, record, count, values);
	return error ? fail(ctx, ELK_ERR_INVALID, "%s", error) : ELK_OK;
}

elk_result_t
elk_device_read_file_records(elk_t* ctx, const char* device, uint16_t file, uint16_t record, uint16_t count,
				uint16_t* out)
{
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");
	if (!dev ||
	    !out)
		return fail(ctx, ELK_ERR_INVALID, "device and output buffer are required");
	if (!device_read_file_records(dev, file, record, count, out))
		return fail(ctx, ELK_ERR_INVALID,
			    "file %u records %u..%u are not all defined", file, record, record + count - 1);
	return ELK_OK;
}

elk_result_t
elk_device_write_file_records(elk_t* ctx, const char* device, uint16_t file, uint16_t record, uint16_t count,
				 const uint16_t* values)
{
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");
	if (!dev ||
	    !values)
		return fail(ctx, ELK_ERR_INVALID, "device and values are required");
	if (!device_write_file_records(dev, file, record, count, values))
		return fail(ctx, ELK_ERR_INVALID,
			    "file %u records %u..%u are not all defined", file, record, record + count - 1);
	return ELK_OK;
}

elk_result_t
elk_device_add_fifo(elk_t* ctx, const char* device, uint16_t address, uint16_t count, const uint16_t* values)
{
	const char*	error = NULL;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!dev ||
	    (count > 0 && !values))
		return fail(ctx, ELK_ERR_INVALID, "device and values are required");
	error = device_add_fifo(dev, address, count, values);
	return error ? fail(ctx, ELK_ERR_INVALID, "%s", error) : ELK_OK;
}

elk_result_t
elk_device_set_fifo(elk_t* ctx, const char* device, uint16_t address, uint16_t count, const uint16_t* values)
{
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");
	if (!dev ||
	    (count > 0 && !values))
		return fail(ctx, ELK_ERR_INVALID, "device and values are required");
	if (!device_set_fifo(dev, address, count, values))
		return fail(ctx, ELK_ERR_INVALID,
			    "no FIFO is defined at address %u, or it cannot hold %u values", address, count);
	return ELK_OK;
}

elk_result_t
elk_device_add_canopen_object(elk_t* ctx, const char* device, uint8_t node, uint16_t index, uint8_t subindex,
				 uint16_t length, const uint8_t* data)
{
	const char*	error = NULL;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!dev ||
	    !data)
		return fail(ctx, ELK_ERR_INVALID, "device and data are required");
	error = device_add_canopen_object(dev, node, index, subindex, length, data);
	return error ? fail(ctx, ELK_ERR_INVALID, "%s", error) : ELK_OK;
}

elk_result_t
elk_device_read_canopen(elk_t* ctx, const char* device, uint8_t node, uint16_t index, uint8_t subindex,
			   uint16_t offset, uint16_t count, uint8_t* out)
{
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");
	if (!dev ||
	    !out)
		return fail(ctx, ELK_ERR_INVALID, "device and output buffer are required");
	if (!device_canopen_read(dev, node, index, subindex, offset, count, out))
		return fail(ctx, ELK_ERR_INVALID,
			    "CANopen object %u:%04X:%u does not exist or the range is outside its length",
			    node, index, subindex);
	return ELK_OK;
}

elk_result_t
elk_device_write_canopen(elk_t* ctx, const char* device, uint8_t node, uint16_t index, uint8_t subindex,
			    uint16_t offset, uint16_t count, const uint8_t* data)
{
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");
	if (!dev ||
	    !data)
		return fail(ctx, ELK_ERR_INVALID, "device and data are required");
	if (!device_canopen_write(dev, node, index, subindex, offset, count, data))
		return fail(ctx, ELK_ERR_INVALID,
			    "CANopen object %u:%04X:%u does not exist or the range is outside its length",
			    node, index, subindex);
	return ELK_OK;
}

elk_result_t
elk_device_set_gateway(elk_t* ctx, const char* device, const char* remote, uint8_t unit)
{
	u32		index = REMOTE_MAX;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!ctx)
		return fail(ctx, ELK_ERR_INVALID, "a device is required");
	if (!remote)
	{
		dev->gateway      = false;
		dev->gateway_unit = 0;
		return ELK_OK;
	}
	index = remote_hub_find(&ctx->remotes, remote);
	if (index == REMOTE_MAX)
		return fail(ctx, ELK_ERR_INVALID, "unknown remote '%s'", remote);
	if (ctx->remotes.remotes[index]->mqtt)
		return fail(ctx, ELK_ERR_INVALID, "remote '%s' is an mqtt publisher; a gateway needs a Modbus remote", remote);
	if (dev->point_count > 0 ||
	    dev->machines ||
	    dev->actions ||
	    dev->function_count > 0)
		return fail(ctx, ELK_ERR_INVALID,
			    "device '%s' has points, machines or functions, a gateway device has none", dev->name);
	dev->gateway        = true;
	dev->gateway_remote = (u8)index;
	dev->gateway_unit   = unit;
	return ELK_OK;
}

elk_result_t
elk_device_set_any_unit(elk_t* ctx, const char* device, bool on)
{
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!ctx)
		return fail(ctx, ELK_ERR_INVALID, "a device is required");
	if (on)
	{
		const device_t*	clash = device_find_any_unit_clash(ctx->devices, ctx->device_count, dev);

		if (clash)
			return fail(ctx, ELK_ERR_INVALID, "device '%s' of the same endpoint already answers every unit id",
				    clash->name);
	}
	dev->any_unit = on;
	return ELK_OK;
}

elk_result_t
elk_device_set_access_hook(elk_t* ctx, const char* device, elk_access_fn fn, void* user)
{
	struct access_hook_t*	hook = NULL;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!dev)
		return fail(NULL, ELK_ERR_INVALID, "a device is required");
	if (!fn)
	{
		dev->access_fn   = NULL;
		dev->access_user = NULL;
		return ELK_OK;
	}
	/* The holder is allocated once per device and reused by later calls. */
	hook = dev->access_fn == access_trampoline ? dev->access_user : ARENA_PUSH_ARRAY_ALIGNED(dev->arena, struct access_hook_t, 1, _Alignof(struct access_hook_t));
	if (!hook)
		return fail(ctx, ELK_ERR_NOMEM, "out of memory while installing the hook");
	hook->fn         = fn;
	hook->user       = user;
	dev->access_fn   = access_trampoline;
	dev->access_user = hook;
	return ELK_OK;
}

elk_result_t
elk_device_set_written_hook(elk_t* ctx, const char* device, elk_written_fn fn, void* user)
{
	struct written_hook_t*	hook = NULL;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!dev)
		return fail(NULL, ELK_ERR_INVALID, "a device is required");
	if (!fn)
	{
		dev->written_fn   = NULL;
		dev->written_user = NULL;
		return ELK_OK;
	}
	hook = dev->written_fn == written_trampoline ? dev->written_user : ARENA_PUSH_ARRAY_ALIGNED(dev->arena, struct written_hook_t, 1, _Alignof(struct written_hook_t));
	if (!hook)
		return fail(ctx, ELK_ERR_NOMEM, "out of memory while installing the hook");
	hook->fn          = fn;
	hook->user        = user;
	dev->written_fn   = written_trampoline;
	dev->written_user = hook;
	return ELK_OK;
}

elk_result_t
elk_point_on_read(elk_t* ctx, const char* device, const char* point, elk_point_fn fn, void* user)
{
	return point_on_event(ctx, device, point, ACTION_ON_READ, fn, user);
}

elk_result_t
elk_point_on_write(elk_t* ctx, const char* device, const char* point, elk_point_fn fn, void* user)
{
	return point_on_event(ctx, device, point, ACTION_ON_WRITE, fn, user);
}

elk_result_t
elk_set_ids(elk_t* ctx, const char* device, const char* point, const elk_id_t* ids, size_t count,
	    elk_ids_merge_t merge)
{
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);
	const char*	error = ids_check(ids, count);
	const elk_id_t*	modbus = ids_find(ids, count, ELK_PROTOCOL_MODBUS);
	const elk_id_t*	mqtt   = ids_find(ids, count, ELK_PROTOCOL_MQTT);
	bool		keep   = merge == ELK_IDS_MERGE;
	const char*	topic  = NULL;

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");
	if (error)
		return fail(ctx, ELK_ERR_INVALID, "%s", error);
	if (merge != ELK_IDS_REPLACE &&
	    merge != ELK_IDS_MERGE)
		return fail(ctx, ELK_ERR_INVALID, "merge is ELK_IDS_REPLACE or ELK_IDS_MERGE");

	if (point)
	{
		u32		index = device_find_point_named(dev, point);
		point_t*	target = NULL;
		bool		same;
		char*		copy = NULL;

		if (index == DEVICE_MAX_POINTS)
			return fail(ctx, ELK_ERR_INVALID, "no point is named '%s'", point);
		target = &dev->points[index];
		/* A mapped point is placed in its table: moving it is not what this call does. */
		if (modbus)
			same = target->space != SPACE_NONE &&
			       (elk_space_t)target->space == modbus->space &&
			       target->address == modbus->address;
		else
			same = keep || target->space == SPACE_NONE;
		if (!same)
			return fail(ctx, ELK_ERR_INVALID,
				    "the Modbus id of point '%s' cannot change: add the point again", point);
		topic = mqtt ? (mqtt->mqtt ? mqtt->mqtt : "") : keep ? (target->mqtt_topic ? target->mqtt_topic : "") : "";
		if (topic[0] &&
		    !device_mqtt_topic_ok(topic))
			return fail(ctx, ELK_ERR_INVALID, "the mqtt topic must be 1 to %d bytes without '+' or '#'",
				    DEVICE_MQTT_TOPIC_MAX - 1);
		if (topic[0] &&
		    mqtt_topic_clash(ctx, dev, dev->mqtt_prefix, topic) != ELK_OK)
			return ELK_ERR_INVALID;
		if (topic[0] &&
		    (!target->mqtt_topic ||
		     strcmp(topic, target->mqtt_topic) != 0))
		{
			copy = ARENA_PUSH_ARRAY(dev->arena, char, strlen(topic) + 1);
			if (!copy)
				return fail(ctx, ELK_ERR_NOMEM, "out of memory while setting an mqtt topic");
			strcpy(copy, topic);
			target->mqtt_topic = copy;
		}
		else if (!topic[0])
			target->mqtt_topic = NULL;
		return ELK_OK;
	}

	{
		bool		has_unit = modbus ? true : keep ? dev->has_unit_id : false;
		u8		unit     = modbus ? (u8)modbus->address : keep ? dev->unit_id : 0;
		const char*	prefix   = mqtt ? (mqtt->mqtt ? mqtt->mqtt : "") : keep ? dev->mqtt_prefix : "";
		bool		was_unit = dev->has_unit_id;
		u8		was      = dev->unit_id;

		if (modbus &&
		    modbus->address > 255)
			return fail(ctx, ELK_ERR_INVALID, "a device's Modbus unit id is 0-255");
		if (!has_unit &&
		    dev->endpoint_count)
			return fail(ctx, ELK_ERR_INVALID,
				    "device '%s' is served by an endpoint, so it needs a unit id", dev->name);
		if (!device_mqtt_prefix_ok(prefix))
			return fail(ctx, ELK_ERR_INVALID,
				    "mqtt prefix must be at most %d bytes without '+' or '#'", DEVICE_MQTT_PREFIX_MAX - 1);
		dev->has_unit_id = has_unit;
		dev->unit_id     = unit;
		{
			device_t*	other = device_find_unit_conflict(ctx->devices, ctx->device_count, dev);

			if (other)
			{
				dev->has_unit_id = was_unit;
				dev->unit_id     = was;
				return fail(ctx, ELK_ERR_INVALID,
					    "unit id %u of device '%s' is already used by device '%s' on a shared endpoint",
					    unit, dev->name, other->name);
			}
		}
		{
			u32		clash_point = 0;
			u32		other_point = 0;
			const device_t*	owner = device_find_mqtt_clash(ctx->devices, ctx->device_count, dev, prefix,
									       &clash_point, &other_point);

			if (owner)
			{
				char	path[DEVICE_MQTT_PATH_MAX];

				device_mqtt_path(prefix, dev->points[clash_point].mqtt_topic, path);
				dev->has_unit_id = was_unit;
				dev->unit_id     = was;
				return fail(ctx, ELK_ERR_INVALID,
					    "devices '%s' and '%s' would publish the same mqtt topic '%s'",
					    owner->name, dev->name, path);
			}
		}
		if (prefix != dev->mqtt_prefix)
			snprintf(dev->mqtt_prefix, sizeof(dev->mqtt_prefix), "%s", prefix);
	}
	return ELK_OK;
}

/** @brief The host's callback, user pointer and name of one function. */
struct function_hook_t
{
	elk_function_fn fn;
	void*		user;
	char		name[DEVICE_NAME_MAX];
};

/* Adapts the device layer's Modbus-shaped callback to the tagged call and reply of the public one. */
static int
function_trampoline(void* user, device_t* dev, u8 unit, u8 code, const u8* data, u32 len,
		    u8* reply, u32 cap, u32* reply_len)
{
	const struct function_hook_t*	hook  = user;
	elk_call_t			call  = {
		.kind     = ELK_CALL_MODBUS,
		.function = hook->name,
		.payload.modbus = { .unit_id = unit, .function_code = code, .data = data, .len = len },
	};
	elk_reply_t			out   = { .data = reply, .cap = cap };

	hook->fn(hook->user, dev->owner, dev->name, &call, &out);
	switch (out.kind)
	{
	case ELK_REPLY_DATA:
	{
		*reply_len = out.len > cap ? cap + 1 : (u32)out.len;
		return 0;
	} break;
	case ELK_REPLY_EXCEPTION: { return out.code ? out.code : EXC_SLAVE_DEVICE_FAILURE; } break;
	case ELK_REPLY_NONE: { return DEVICE_FUNCTION_NO_RESPONSE; } break;
	default: { return -2; } break;	/* a broken callback: the device layer answers exception 04 */
	}
}

elk_result_t
elk_device_add_function(elk_t* ctx, const char* device, const elk_function_t* function)
{
	struct function_hook_t*	hook = NULL;
	device_function_t	entry = { 0 };
	const char*		error = NULL;
	LOCK(ctx);
	device_t*	dev = find_device_named(ctx, device);

	if (!dev)
		return fail(ctx, ELK_ERR_INVALID, "no device is named '%s'", device ? device : "(null)");

	if (!dev ||
	    !function ||
	    !function->fn)
		return fail(ctx, ELK_ERR_INVALID, "a function needs a device and a callback");
	if (!function->name ||
	    !name_ok(function->name, sizeof(entry.name)))
		return fail(ctx, ELK_ERR_INVALID, "the function name must be 1 to %u lowercase letters, digits or '-'",
			    (u32)sizeof(entry.name) - 1);
	if (function->id.modbus == 0)
		return fail(ctx, ELK_ERR_INVALID, "function '%s' needs an id: set id.modbus", function->name);
	if (function->id.modbus > 127 ||
	    modbus_fc_is_builtin(function->id.modbus))
		return fail(ctx, ELK_ERR_INVALID, "function '%s': function code %u must be 1-127 and not built in",
			    function->name, function->id.modbus);
	if (dev->gateway)
		return fail(ctx, ELK_ERR_INVALID, "device '%s' is a gateway, it has no functions", dev->name);
	hook = ARENA_PUSH_ARRAY_ALIGNED(dev->arena, struct function_hook_t, 1, _Alignof(struct function_hook_t));
	if (!hook)
		return fail(ctx, ELK_ERR_NOMEM, "out of memory while adding the function");
	hook->fn   = function->fn;
	hook->user = function->user;
	strcpy(hook->name, function->name);
	strcpy(entry.name, function->name);
	entry.modbus_code = function->id.modbus;
	entry.fn          = function_trampoline;
	entry.user        = hook;
	error = device_add_function(dev, &entry);
	return error ? fail(ctx, ELK_ERR_INVALID, "%s", error) : ELK_OK;
}

