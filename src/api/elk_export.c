/**
 * @file
 * @brief Describes a loaded device again as an elk_device_t: what elk_load_config() hands back.
 */
#include "api/elk_internal.h"
#include "device/action.h"
#include <string.h>

/** @brief Allocates `count` entries of `size` bytes for the options; NULL for none, or when memory is out. */
#define EXPORT_ARRAY(ctx, T, count) \
	((count) ? ARENA_PUSH_ARRAY_ALIGNED((ctx)->arena, T, (count), 16) : NULL)

elk_result_t
api_export_faults(elk_t* ctx, const fault_set_t* set, const elk_fault_t** out, u32* count)
{
	elk_fault_t*	faults = ARENA_PUSH_ARRAY_ALIGNED(ctx->arena, elk_fault_t, ELK_FAULT_KIND_COUNT, 16);
	u32		n = 0;

	*out = NULL;
	*count = 0;
	if (!faults)
		return fail(ctx, ELK_ERR_NOMEM, "out of memory keeping the faults of the config");
	for (elk_fault_kind_t kind = 0; kind < ELK_FAULT_KIND_COUNT; kind++)
	{
		fault_corrupt_mode_t	mode;
		fault_kind_t		inner;

		/* One entry per stored fault: the corrupt kinds share one slot, whose mode names the public kind. */
		if (kind == ELK_FAULT_CORRUPT_REGISTER ||
		    kind == ELK_FAULT_CORRUPT_CHECKSUM)
			continue;
		inner = fault_kind_from_public(kind, &mode);
		if (set->present & FAULT_BIT(inner))
			faults[n++] = fault_to_public(inner, &set->by_kind[inner]);
	}
	*out = n ? faults : NULL;
	*count = n;
	return ELK_OK;
}

/** @brief The names of the scripts of one kind, for counting. */
static u32
count_scripts(const device_t* dev, device_script_kind_t kind)
{
	u32	n = 0;

	for (u32 i = 0; i < dev->script_count; i++)
		n += dev->scripts[i].kind == kind;
	return n;
}

/** @brief Describes the data tables and identity of the Modbus device: files, FIFOs, CANopen objects, identification. */
static elk_result_t
export_modbus_data(elk_t* ctx, const device_t* dev, elk_modbus_device_options_t* out)
{
	u32	records = 0;
	u32	ids = 0;
	elk_modbus_file_record_t*	file_records;
	elk_modbus_fifo_t*		fifos;
	elk_modbus_canopen_object_t*	objects;
	elk_modbus_id_object_t*		id_objects;

	for (u32 f = 0; f < dev->file_count; f++)
		records += dev->files[f].segment_count;
	for (u32 i = 0; i < DEVICE_ID_STANDARD_COUNT; i++)
		ids += dev->device_id[i][0] != '\0';
	ids += dev->extended_id_count;
	file_records = EXPORT_ARRAY(ctx, elk_modbus_file_record_t, records);
	fifos        = EXPORT_ARRAY(ctx, elk_modbus_fifo_t, dev->fifo_count);
	objects      = EXPORT_ARRAY(ctx, elk_modbus_canopen_object_t, dev->canopen_object_count);
	id_objects   = EXPORT_ARRAY(ctx, elk_modbus_id_object_t, ids);
	if ((records && !file_records) ||
	    (dev->fifo_count && !fifos) ||
	    (dev->canopen_object_count && !objects) ||
	    (ids && !id_objects))
		return fail(ctx, ELK_ERR_NOMEM, "out of memory keeping the data of a device of the config");
	records = 0;
	for (u32 f = 0; f < dev->file_count; f++)
	{
		for (u32 s = 0; s < dev->files[f].segment_count; s++)
		{
			const file_segment_t*	segment = &dev->files[f].segments[s];

			file_records[records++] = (elk_modbus_file_record_t){ .file = dev->files[f].file_no,
				.record = segment->record, .count = segment->length, .values = segment->values };
		}
	}
	for (u32 i = 0; i < dev->fifo_count; i++)
		fifos[i] = (elk_modbus_fifo_t){ .address = dev->fifos[i].address, .count = dev->fifos[i].count,
						.values = dev->fifos[i].values };
	for (u32 i = 0; i < dev->canopen_object_count; i++)
		objects[i] = (elk_modbus_canopen_object_t){ .node = dev->canopen_objects[i].node_id,
			.subindex = dev->canopen_objects[i].subindex, .index = dev->canopen_objects[i].index,
			.size = dev->canopen_objects[i].length, .data = dev->canopen_objects[i].data };
	ids = 0;
	for (u32 i = 0; i < DEVICE_ID_STANDARD_COUNT; i++)
	{
		if (dev->device_id[i][0])
			id_objects[ids++] = (elk_modbus_id_object_t){ .id = (u8)i, .value = dev->device_id[i] };
	}
	for (u32 i = 0; i < dev->extended_id_count; i++)
		id_objects[ids++] = (elk_modbus_id_object_t){ .id = dev->extended_id[i].id, .value = dev->extended_id[i].value };
	out->file_records = file_records;
	out->file_record_count = records;
	out->fifos = fifos;
	out->fifo_count = dev->fifo_count;
	out->canopen_objects = objects;
	out->canopen_object_count = dev->canopen_object_count;
	out->device_id_objects = id_objects;
	out->device_id_object_count = ids;
	out->server_id_additional_data = dev->server_id_additional_data_size ? dev->server_id_additional_data : NULL;
	out->server_id_additional_data_size = dev->server_id_additional_data_size;
	out->com_event_log = dev->com_event_log_count ? dev->com_events : NULL;
	out->com_event_log_count = dev->com_event_log_count;
	out->server_id = dev->server_id;
	out->has_run_indicator = dev->run_indicator != 0xFF;
	out->run_indicator = dev->run_indicator;
	out->exception_status = dev->exception_status;
	out->com_status = dev->com_status;
	return ELK_OK;
}

/**
 * @brief Adds what elk_point_info() leaves out of a point: the value it starts at, the text of a string
 *        and the parameters of a ramp, so that adding the point again gives the same point.
 */
static elk_result_t
export_point_definition(elk_t* ctx, const point_t* point, elk_point_t* out)
{
	if (point->kind == POINT_RAMP)
	{
		out->ramp.from     = point->ramp.from;
		out->ramp.to       = point->ramp.to;
		out->ramp.step     = point->ramp.step;
		out->ramp.every_ms = point->ramp.every_ms;
		out->ramp.mode     = (elk_ramp_mode_t)point->ramp.mode;
	}
	if (point->type == VT_STRING)
	{
		/* The device keeps exactly 2 * length bytes, padding included and with no terminator. */
		size_t	size = 2u * point->length;
		char*	text = ARENA_PUSH_ARRAY_ALIGNED(ctx->arena, char, (size + 8) & ~(size_t)7, 8);

		if (!text)
			return fail(ctx, ELK_ERR_NOMEM, "out of memory keeping a point of the config");
		memcpy(text, point->text, size);
		text[size] = '\0';
		out->text = text;
		return ELK_OK;
	}
	if (out->kind != ELK_POINT_STATIC ||
	    point->has_range)
		return ELK_OK;
	switch (point->type)
	{
	case VT_BOOL: { out->value.as_bool = point->static_value != 0; } break;
	case VT_U16: { out->value.as_u16 = (uint16_t)point->static_value; } break;
	case VT_S16: { out->value.as_s16 = (int16_t)point->static_value; } break;
	case VT_U32: { out->value.as_u32 = (uint32_t)point->static_value; } break;
	case VT_S32: { out->value.as_s32 = (int32_t)point->static_value; } break;
	case VT_F32: { out->value.as_f32 = (float)point->static_value; } break;
	case VT_F64: { out->value.as_f64 = point->static_value; } break;
	case VT_U64: { out->value.as_u64 = point->static_exact ? point->static_raw : (uint64_t)point->static_value; } break;
	case VT_S64: { out->value.as_s64 = point->static_exact ? (int64_t)point->static_raw : (int64_t)point->static_value; } break;
	case VT_STRING: break;
	default: { INVALID_CODE_PATH; } break;
	}
	return ELK_OK;
}

/**
 * @brief Describes point @p index as the next entry of @p points, after the point it follows (a `lag`
 *        needs its target point defined before it in a description, a config may name one later).
 */
static elk_result_t
export_point(elk_t* ctx, const device_t* dev, u32 index, u8* done, elk_point_t* points, u32* count)
{
	const point_t*		point = &dev->points[index];
	elk_point_info_t	info;
	elk_result_t		result;

	if (done[index])
		return ELK_OK;
	done[index] = 1;
	if (point->kind == POINT_MODEL &&
	    point->model.shape == MODEL_LAG &&
	    point->model.target_is_point)
	{
		u32	target = device_find_point(dev, (space_kind_t)point->model.target_space,
						   point->model.target_address);

		if (target != DEVICE_MAX_POINTS)
		{
			result = export_point(ctx, dev, target, done, points, count);
			if (result != ELK_OK)
				return result;
		}
	}
	api_point_info(dev, index, &info);
	points[*count] = info.point;
	result = export_point_definition(ctx, point, &points[*count]);
	(*count)++;
	return result;
}

elk_result_t
api_export_device(elk_t* ctx, const device_t* dev, const elk_remote_t* remotes, u32 remote_count,
		  elk_device_t* out)
{
	elk_device_info_t	info;
	elk_point_t*		points;
	const char**		endpoints;
	elk_function_t*		functions;
	elk_custom_fault_t*	custom_faults;
	const char**		machines;
	elk_point_action_t*	actions;
	u32			n;
	elk_result_t		result;

	*out = (elk_device_t){ 0 };
	api_device_info(dev, &info);
	out->name = dev->name;
	memcpy(out->ids, info.ids, sizeof(out->ids));
	out->modbus.any_unit = dev->any_unit;
	if (dev->gateway &&
	    dev->gateway_remote < remote_count)
	{
		out->modbus.gateway.remote = remotes[dev->gateway_remote].name;
		out->modbus.gateway.unit   = dev->gateway_unit;
	}

	points = EXPORT_ARRAY(ctx, elk_point_t, dev->point_count);
	endpoints = EXPORT_ARRAY(ctx, const char*, dev->endpoint_count);
	if ((dev->point_count && !points) ||
	    (dev->endpoint_count && !endpoints))
		return fail(ctx, ELK_ERR_NOMEM, "out of memory keeping a device of the config");
	{
		u8*	done = EXPORT_ARRAY(ctx, u8, dev->point_count);
		u32	n_points = 0;

		if (dev->point_count && !done)
			return fail(ctx, ELK_ERR_NOMEM, "out of memory keeping a device of the config");
		if (done)
			memset(done, 0, dev->point_count);
		for (u32 i = 0; i < dev->point_count; i++)
		{
			result = export_point(ctx, dev, i, done, points, &n_points);
			if (result != ELK_OK)
				return result;
		}
	}
	out->points = points;
	out->point_count = dev->point_count;
	for (u32 i = 0; i < dev->endpoint_count; i++)
		endpoints[i] = dev->endpoints[i];
	out->endpoints = endpoints;
	out->endpoint_count = dev->endpoint_count;
	result = api_export_faults(ctx, &dev->faults, &out->faults, &out->fault_count);
	if (result != ELK_OK)
		return result;

	n = 0;
	functions = EXPORT_ARRAY(ctx, elk_function_t, dev->function_count);
	if (dev->function_count && !functions)
		return fail(ctx, ELK_ERR_NOMEM, "out of memory keeping a device of the config");
	for (u32 i = 0; i < dev->function_count; i++)
	{
		const device_function_t*	function = &dev->functions[i];
		const device_script_t*		note = function->fn ? NULL :
			device_script_find(dev, DEVICE_SCRIPT_FUNCTION, 0, function->name);

		if (note)
			functions[n++] = (elk_function_t){ .name = function->name, .id.modbus = function->modbus_code,
							    .id.mqtt = function->mqtt_topic[0] ? function->mqtt_topic : NULL,
							    .cases = note->text };
	}
	out->functions = functions;
	out->function_count = n;

	n = 0;
	custom_faults = EXPORT_ARRAY(ctx, elk_custom_fault_t, dev->custom_faults.count);
	if (dev->custom_faults.count && !custom_faults)
		return fail(ctx, ELK_ERR_NOMEM, "out of memory keeping a device of the config");
	for (u32 i = 0; i < dev->custom_faults.count; i++)
	{
		const fault_custom_t*	fault = &dev->custom_faults.faults[i];
		const device_script_t*	note = fault_custom_is_script(fault) ?
			device_script_find(dev, DEVICE_SCRIPT_FAULT, 0, fault->name) : NULL;

		if (!note)
			continue;
		api_custom_fault_info(dev, fault, &custom_faults[n]);
		custom_faults[n].fn = NULL;
		custom_faults[n].user = NULL;
		custom_faults[n].script = note->text;
		custom_faults[n].else_script = note->other;
		n++;
	}
	out->custom_faults = custom_faults;
	out->custom_fault_count = n;

	machines = EXPORT_ARRAY(ctx, const char*, count_scripts(dev, DEVICE_SCRIPT_MACHINE));
	actions = EXPORT_ARRAY(ctx, elk_point_action_t, count_scripts(dev, DEVICE_SCRIPT_POINT_ACTION));
	if ((count_scripts(dev, DEVICE_SCRIPT_MACHINE) && !machines) ||
	    (count_scripts(dev, DEVICE_SCRIPT_POINT_ACTION) && !actions))
		return fail(ctx, ELK_ERR_NOMEM, "out of memory keeping a device of the config");
	for (u32 i = 0; i < dev->script_count; i++)
	{
		const device_script_t*	note = &dev->scripts[i];

		if (note->kind == DEVICE_SCRIPT_MACHINE)
			machines[out->machine_count++] = note->text;
		else if (note->kind == DEVICE_SCRIPT_POINT_ACTION)
			actions[out->point_action_count++] = (elk_point_action_t){ .point = note->name,
				.trigger = note->event == ACTION_ON_WRITE ? ELK_ACTION_ON_WRITE : ELK_ACTION_ON_READ,
				.body = note->text };
	}
	out->machines = machines;
	out->point_actions = actions;
	return export_modbus_data(ctx, dev, &out->modbus);
}
