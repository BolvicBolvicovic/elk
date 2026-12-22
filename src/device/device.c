/**
 * @file
 * @brief Simulated device: data tables, points, reads and writes, file records, FIFOs, identification.
 */
#include "device/device.h"
#include "device/action.h"
#include "device/machine.h"
#include "os/os_time.h"
#include "util/name.h"
#include "util/name_map.h"
#include <math.h>
#include <string.h>

bool
space_is_bit(space_kind_t space)
{
	return space == SPACE_COIL || space == SPACE_DISCRETE;
}

static const char* const SPACE_NAMES[SPACE_COUNT + 1] = {
	[SPACE_COIL]     = "coil",
	[SPACE_DISCRETE] = "discrete",
	[SPACE_INPUT]    = "input",
	[SPACE_HOLDING]  = "holding",
	[SPACE_NONE]     = "none",
};

const char*
space_name(space_kind_t space)
{
	return SPACE_NAMES[space];
}

const char*
device_add_endpoint(device_t* dev, const char* id)
{
	if (!id ||
	    !id[0])
		return "endpoint name must not be empty";
	if (strlen(id) >= DEVICE_ENDPOINT_NAME_MAX)
		return "endpoint name is too long";
	if (device_bound_to(dev, id))
		return NULL;
	if (dev->endpoint_count >= DEVICE_MAX_ENDPOINTS)
		return "a device can be assigned to at most 8 endpoints";
	strcpy(dev->endpoints[dev->endpoint_count++], id);
	return NULL;
}

bool
device_remove_endpoint(device_t* dev, const char* id)
{
	for (u32 i = 0; i < dev->endpoint_count; i++)
	{
		if (strcmp(dev->endpoints[i], id) != 0)
			continue;
		for (u32 j = i + 1; j < dev->endpoint_count; j++)
			strcpy(dev->endpoints[j - 1], dev->endpoints[j]);
		dev->endpoint_count--;
		return true;
	}
	return false;
}

bool
device_bound_to(const device_t* dev, const char* id)
{
	for (u32 i = 0; i < dev->endpoint_count; i++)
	{
		if (strcmp(dev->endpoints[i], id) == 0)
			return true;
	}
	return false;
}

bool
device_shares_endpoint(const device_t* a, const device_t* b, device_endpoint_fn counts, void* user)
{
	for (u32 i = 0; i < a->endpoint_count; i++)
	{
		if (device_bound_to(b, a->endpoints[i]) &&
		    (!counts || counts(user, a->endpoints[i])))
			return true;
	}
	return false;
}

device_t*
device_find_unit_conflict(device_t* const* devices, u32 count, const device_t* dev, device_endpoint_fn counts,
			  void* user)
{
	for (u32 i = 0; i < count; i++)
	{
		if (devices[i] != dev &&
		    devices[i]->has_unit_id &&
		    dev->has_unit_id &&
		    devices[i]->unit_id == dev->unit_id &&
		    device_shares_endpoint(devices[i], dev, counts, user))
			return devices[i];
	}
	return NULL;
}

device_t*
device_find_any_unit_clash(device_t* const* devices, u32 count, const device_t* dev, device_endpoint_fn counts,
			   void* user)
{
	for (u32 i = 0; i < count; i++)
	{
		if (devices[i] != dev &&
		    devices[i]->any_unit &&
		    device_shares_endpoint(devices[i], dev, counts, user))
			return devices[i];
	}
	return NULL;
}

u32
device_arena_bytes(u32 points)
{
	u64	bytes = sizeof(device_t);

	points = points > DEVICE_MAX_POINTS ? DEVICE_MAX_POINTS : points;

	bytes += (u64)DEVICE_MAX_POINTS * sizeof(point_t);
	bytes += (u64)DEVICE_MAX_FILES * sizeof(device_file_t);
	bytes += (u64)DEVICE_MAX_FIFOS * sizeof(device_fifo_t);
	bytes += (u64)DEVICE_MAX_CANOPEN_OBJECTS * sizeof(device_canopen_object_t);
	/* device_add_point() copies each name, note, unit and MQTT topic. */
	bytes += (u64)points * (DEVICE_POINT_NAME_MAX + DEVICE_NOTE_MAX + DEVICE_UNIT_MAX + DEVICE_MQTT_TOPIC_MAX);
	return (u32)bytes;
}

/* Sets what a new device starts with; the device is zeroed and has its arena and tables. */
static void
device_init(device_t* dev, u64 start_ms)
{
	dev->unit_id          = 1;
	dev->has_unit_id      = true;
	dev->run_indicator    = 0xFF;
	dev->start_ms         = start_ms;
	dev->now_ms           = start_ms;
	strcpy(dev->device_id[DEVICE_ID_VENDOR_NAME], "elk");
	strcpy(dev->device_id[DEVICE_ID_PRODUCT_CODE], "elk");
	strcpy(dev->device_id[DEVICE_ID_MAJOR_MINOR_REVISION], "1.0");
}

device_t*
device_new(arena_t* arena, u64 start_ms)
{
	device_t*	dev = ARENA_PUSH_ARRAY_ALIGNED(arena, device_t, 1, _Alignof(device_t));

	if (!dev)
		return NULL;

	dev->arena = arena;

	dev->points = ARENA_PUSH_ARRAY_ALIGNED(arena, point_t, DEVICE_MAX_POINTS, _Alignof(point_t));
	if (!dev->points)
		return NULL;

	dev->point_names = name_map_new(arena, DEVICE_MAX_POINTS);
	if (!dev->point_names)
		return NULL;

	dev->files = ARENA_PUSH_ARRAY_ALIGNED(arena, device_file_t, DEVICE_MAX_FILES, _Alignof(device_file_t));
	if (!dev->files)
		return NULL;

	dev->fifos = ARENA_PUSH_ARRAY_ALIGNED(arena, device_fifo_t, DEVICE_MAX_FIFOS, _Alignof(device_fifo_t));
	if (!dev->fifos)
		return NULL;

	dev->canopen_objects = ARENA_PUSH_ARRAY_ALIGNED(arena, device_canopen_object_t,
						DEVICE_MAX_CANOPEN_OBJECTS, _Alignof(device_canopen_object_t));
	if (!dev->canopen_objects)
		return NULL;

	device_init(dev, start_ms);
	return dev;
}

const char*
device_remove_point(device_t* dev, const char* name)
{
	u32		index = device_find_point_named(dev, name);
	const point_t*	point = NULL;
	u32		width = 0;

	if (index == DEVICE_MAX_POINTS)
		return "no point has that name on this device";
	point = &dev->points[index];
	width = point_width(point);
	if (point->kind == POINT_MACHINE)
		return "a machine drives the point";
	if (dev->machines ||
	    dev->actions)
		return "the device has machines or point actions, which name points by address";
	for (u32 i = 0; i < dev->point_count; i++)
	{
		const point_t*	other = &dev->points[i];

		if (i != index &&
		    model_needs_target(&other->model) &&
		    other->model.target_space == (u8)point->space &&
		    other->model.target_address == point->address)
			return "another point follows this one";
	}
	if (point->on_read)
		dev->point_hooks--;
	if (point->on_write)
		dev->point_hooks--;
	if (point->space != SPACE_NONE)
	{
		for (u32 i = 0; i < width; i++)
			dev->spaces[point->space].owner[point->address + i] = 0;
	}
	memmove(&dev->points[index], &dev->points[index + 1], (dev->point_count - index - 1) * sizeof(dev->points[0]));
	dev->point_count--;
	for (u32 s = 0; s < SPACE_COUNT; s++)
	{
		for (u32 a = 0; a < ADDRESS_SPACE_SIZE; a++)
		{
			if (dev->spaces[s].owner[a] > index + 1)
				dev->spaces[s].owner[a]--;
		}
	}
	name_map_clear(dev->point_names);
	for (u32 i = 0; i < dev->point_count; i++)
	{
		if (dev->points[i].name)
			name_map_put(dev->point_names, dev->points[i].name, i);
	}
	dev->generation++;
	return NULL;
}

void
device_reset(device_t* dev, u64 start_ms)
{
	/* What the device keeps: the arena and the storage it took from it (a device is 1 MB, not a stack copy). */
	struct
	{
		u32				generation;
		arena_t*			arena;
		point_t*			points;
		name_map*			point_names;
		device_file_t*			files;
		device_fifo_t*			fifos;
		device_canopen_object_t*	canopen_objects;
		device_function_t*		functions;
		struct machine_system_t*	machines;
		struct action_system_t*		actions;
		void*				custom_holders;
	} keep = { dev->generation + 1, dev->arena, dev->points, dev->point_names, dev->files, dev->fifos, dev->canopen_objects, dev->functions,
		   dev->machines, dev->actions, dev->custom_holders };

	/* Tables and the storage allocated on first use are zeroed again, so they hold what new ones do. */
	memset(dev->points, 0, (size_t)DEVICE_MAX_POINTS * sizeof(*dev->points));
	memset(dev->files, 0, (size_t)DEVICE_MAX_FILES * sizeof(*dev->files));
	memset(dev->fifos, 0, (size_t)DEVICE_MAX_FIFOS * sizeof(*dev->fifos));
	memset(dev->canopen_objects, 0, (size_t)DEVICE_MAX_CANOPEN_OBJECTS * sizeof(*dev->canopen_objects));
	if (dev->functions)
		memset(dev->functions, 0, (size_t)DEVICE_MAX_FUNCTIONS * sizeof(*dev->functions));
	if (dev->machines)
		memset(dev->machines, 0, sizeof(*dev->machines));
	if (dev->actions)
		memset(dev->actions, 0, sizeof(*dev->actions));
	memset(dev, 0, sizeof(*dev));
	dev->generation      = keep.generation;
	dev->arena           = keep.arena;
	dev->points          = keep.points;
	dev->point_names     = keep.point_names;
	name_map_clear(dev->point_names);
	dev->files           = keep.files;
	dev->fifos           = keep.fifos;
	dev->canopen_objects = keep.canopen_objects;
	dev->functions      = keep.functions;
	dev->machines        = keep.machines;
	dev->actions         = keep.actions;
	dev->custom_holders  = keep.custom_holders;
	device_init(dev, start_ms);
}

bool
device_install_custom_fault(device_t* dev, const fault_custom_t* fault)
{
	fault_custom_t entry;

	if (dev == NULL ||
	    fault == NULL ||
	    fault_custom_check(fault) != NULL)
		return false;
	entry = *fault;
	if (entry.target.kind == FAULT_TARGET_POINT)
	{
		u32 index = device_find_point(dev, (space_kind_t)entry.target.space, entry.target.address);

		if (index == DEVICE_MAX_POINTS)
			return false;
		entry.target.width = point_width(&dev->points[index]);
	}
	return fault_set_install_custom(&dev->custom_faults, &dev->fault_runtime, &entry);
}

bool
device_remove_custom_fault(device_t* dev, const char* name)
{
	if (dev == NULL)
		return false;
	return fault_set_remove_custom(&dev->custom_faults, &dev->fault_runtime, name);
}

bool
point_is_timed(const point_t* point)
{
	return point->kind == POINT_RAMP ||
	       point->kind == POINT_MODEL ||
	       point->kind == POINT_CLOCK;
}

u32
point_width(const point_t* point)
{
	return point->type == VT_STRING ? point->length : value_width(point->type);
}

static inline void
wall_refresh(device_t* dev)
{
	dev->wall_ms = dev->wall_fixed_ms != 0 ? dev->wall_fixed_ms : os_wall_ms();
}

/** @brief The clock field of `point` at `wall_ms`; 0 if the calendar cannot be read. */
static f64
clock_value(const point_t* point, s64 wall_ms)
{
	s64		secs = wall_ms >= 0 ? wall_ms / 1000 : -((-wall_ms + 999) / 1000);
	os_civil_t	c;

	if (point->clock_field == CLOCKF_UNIX)
		return (f64)secs;
	if (!os_civil_from_unix(secs, point->clock_utc, &c))
		return 0;
	switch (point->clock_field)
	{
	case CLOCKF_YEAR: { return c.year; } break;
	case CLOCKF_MONTH: { return c.month; } break;
	case CLOCKF_DAY: { return c.day; } break;
	case CLOCKF_WEEKDAY: { return c.weekday; } break;
	case CLOCKF_HOUR: { return c.hour; } break;
	case CLOCKF_MINUTE: { return c.min; } break;
	case CLOCKF_SECOND: { return c.sec; } break;
	default: { return 0; } break;
	}
}

/** @brief Computes the point's current value and stores it in its address(es). */
static void
point_apply(device_t* dev, u32 index, u64 now_ms)
{
	point_t*	point = &dev->points[index];
	f64		value = point->static_value;
	f64		target = 0;
	u16		words[DEVICE_MAX_STRING_REGISTERS] = { 0 };
	u32		width = 0;

	if (point->type == VT_STRING)
	{
		u16*	store = point->space == SPACE_NONE ? point->words :
				dev->spaces[point->space].value + point->address;

		encode_string(point->byte_order, (const u8*)point->text, point->length, words);
		memcpy(store, words, point->length * sizeof(u16));
		return;
	}

	if (point->kind == POINT_RAMP)
		value = ramp_value(&point->ramp, dev->start_ms, now_ms);

	if (point->kind == POINT_CLOCK)
		value = clock_value(point, dev->wall_ms);
	else if (point_is_timed(point))
	{
		if (model_needs_target(&point->model))
		{
			val_t	t = { 0 };

			/* A missing target is a load-time error; 0 only covers API-built points. */
			if (device_get_point(dev, (space_kind_t)point->model.target_space,
					     point->model.target_address, &t))
				target = t.type == VAL_BOOL ? (t.b ? 1.0 : 0.0) : t.n;
		}
		value = model_value(&point->model, value, target, dev->start_ms, now_ms,
				    ((u64)dev->unit_id << 32) | index);
	}

	/* The model's output, noise and drift included, saturates at the limits like a real sensor's span. */
	if (point->has_range &&
	    point->kind != POINT_CLOCK &&
	    !(point->static_exact &&
	      point->kind == POINT_STATIC))
		value = value < point->range_min ? point->range_min : value > point->range_max ? point->range_max : value;

	if (point->static_exact &&
	    point->kind == POINT_STATIC)
	{
		width = value_width(point->type);
		encode_bits(width, point->order, point->byte_order, point->static_raw, words);
	}
	else
		width = encode_value(point->type, point->order, point->byte_order, value, words);
	if (point->space == SPACE_NONE)
	{
		memcpy(point->words, words, width * sizeof(u16));
		return;
	}
	for (u32 i = 0; i < width; i++)
		dev->spaces[point->space].value[point->address + i] = words[i];
}

static const char* const SPACE_TYPE_ERRORS[SPACE_COUNT] = {
	[SPACE_COIL]     = "coils need type bool (on/off)",
	[SPACE_DISCRETE] = "discrete inputs need type bool (on/off)",
	[SPACE_INPUT]    = "input registers cannot be bool: bool is for coils and discrete inputs",
	[SPACE_HOLDING]  = "holding registers cannot be bool: bool is for coils and discrete inputs",
};

static const char*
validate_point(const device_t* dev, const point_t* point)
{
	u32		width = point_width(point);
	bool		mapped = point->space != SPACE_NONE;
	const space_t*	space = mapped ? &dev->spaces[point->space] : NULL;
	f64		steps = 0;

	if (point->name &&
	    !name_ok(point->name, DEVICE_POINT_NAME_MAX))
		return "point name must be 1 to 63 lowercase letters, digits or '-'";

	if (mapped &&
	    space_is_bit(point->space) != (point->type == VT_BOOL))
		return SPACE_TYPE_ERRORS[point->space];

	if (point->read_only &&
	    point->space != SPACE_COIL &&
	    point->space != SPACE_HOLDING &&
	    mapped)
		return "only coils, holding registers and points without a Modbus id can refuse client writes (access read-only or private)";

	if (point->byte_order != BYTES_BIG &&
	    point->byte_order != BYTES_LITTLE)
		return "invalid byte order";

	if (point->type == VT_STRING)
	{
		if (point->length < 1 ||
		    point->length > DEVICE_MAX_STRING_REGISTERS)
			return "string length must be between 1 and 123 registers";

		if (point->kind != POINT_STATIC ||
		    point->model.noise.amplitude != 0 ||
		    model_has_degradation(&point->model))
			return "strings are static: no ramp, model, noise or degradation";

		if (point->text &&
		    strlen(point->text) > 2u * point->length)
			return "string text is longer than its registers";
	}

	if (point->note &&
	    strlen(point->note) >= DEVICE_NOTE_MAX)
		return "note is longer than 127 bytes";

	if (point->unit &&
	    point->unit[0])
	{
		if (strlen(point->unit) >= DEVICE_UNIT_MAX)
			return "unit is longer than 15 bytes";
		if (point->type == VT_BOOL ||
		    point->type == VT_STRING ||
		    point->kind == POINT_CLOCK)
			return "a unit needs a numeric point (not bool, string or clock)";
	}

	if (point->has_range)
	{
		f64	min = point->range_min;
		f64	max = point->range_max;

		if (point->type == VT_BOOL ||
		    point->type == VT_STRING ||
		    point->kind == POINT_CLOCK)
			return "a range needs a numeric point (not bool, string or clock)";
		if (!isfinite(min) ||
		    !isfinite(max) ||
		    min > max)
			return "range needs finite limits with min <= max";
		if ((point->kind == POINT_STATIC ||
		     (point->kind == POINT_MODEL &&
		      point->model.shape == MODEL_BASE)) &&
		    (point->static_value < min ||
		     point->static_value > max))
			return "the start value is outside the range";
		if (point->kind == POINT_RAMP &&
		    (point->ramp.from < min || point->ramp.from > max ||
		     point->ramp.to < min || point->ramp.to > max))
			return "ramp from and to must lie inside the range";
		if (point->kind == POINT_MODEL &&
		    point->model.shape == MODEL_SINE &&
		    (point->model.offset - fabs(point->model.amplitude) < min ||
		     point->model.offset + fabs(point->model.amplitude) > max))
			return "sine offset +- amplitude must lie inside the range";
		if (point->kind == POINT_MODEL &&
		    point->model.shape == MODEL_LAG)
		{
			f64	goal = point->model.gain * point->model.target_value + point->model.offset;

			if (point->model.has_initial &&
			    (point->model.initial < min ||
			     point->model.initial > max))
				return "lag initial must lie inside the range";
			if (!point->model.target_is_point &&
			    (goal < min ||
			     goal > max))
				return "the lag goal gain * target + offset must lie inside the range";
		}
	}

	if (point->mqtt_topic &&
	    !device_mqtt_topic_ok(point->mqtt_topic))
		return "mqtt topic must be 1 to 255 bytes without '+' or '#'";

	if (mapped &&
	    (point->address >= ADDRESS_SPACE_SIZE ||
	    width > ADDRESS_SPACE_SIZE - point->address))
		return "point does not fit before address 65535";

	if (mapped &&
	    model_needs_target(&point->model) &&
	    point->model.target_space == (u32)point->space &&
	    point->model.target_address == point->address)
		return "a lag cannot follow itself";

	if (dev->point_count >= DEVICE_MAX_POINTS)
		return "too many points on one device (max 8192)";

	if (point->name &&
	    name_map_get(dev->point_names, point->name))
		return "another point of the device has this name";

	/* Topics are compared as published: "/t" and "t" are one topic. */
	char	path[DEVICE_MQTT_PATH_MAX];
	char	other_path[DEVICE_MQTT_PATH_MAX];

	if (point->mqtt_topic)
		device_mqtt_path(NULL, point->mqtt_topic, path);
	for (u32 i = 0; i < dev->point_count; i++)
	{
		const point_t*	other = &dev->points[i];

		if (!point->mqtt_topic ||
		    !other->mqtt_topic)
			continue;
		device_mqtt_path(NULL, other->mqtt_topic, other_path);
		if (strcmp(other_path, path) == 0)
			return "another point of the device publishes this mqtt topic";
	}

	if (mapped)
	{
		for (u32 i = 0; i < width; i++)
		{
			if (space->owner[point->address + i] != 0)
				return "address is already used by another point";
		}
	}

	if (point->kind == POINT_CLOCK)
	{
		if (space_is_bit(point->space) ||
		    point->type == VT_F32 ||
		    point->type == VT_F64 ||
		    point->type == VT_STRING)
			return "clock points need an integer register type (u16, s16, u32, s32, u64 or s64)";

		if ((unsigned)point->clock_field > CLOCKF_UNIX)
			return "invalid clock field";

		if (point->clock_field == CLOCKF_UNIX &&
		    (point->type == VT_U16 || point->type == VT_S16))
			return "clock unix needs a 32-bit or 64-bit type (u32, s32, u64 or s64)";

		if (point->model.noise.amplitude != 0 ||
		    model_has_degradation(&point->model))
			return "clock points cannot have noise or degradation";
	}

	if (point->kind == POINT_MODEL ||
	    point->model.noise.amplitude != 0 ||
	    model_has_degradation(&point->model))
	{
		const model_t*	m = &point->model;

		if (space_is_bit(point->space) &&
		    (m->shape != MODEL_BASE || m->noise.amplitude != 0))
			return "coils and discrete inputs cannot have a model or noise";

		if (space_is_bit(point->space) &&
		    (m->degradation.drift_per_hour != 0 || m->degradation.noise_growth_per_hour != 0))
			return "coils and discrete inputs cannot have degradation drift or noise growth";

		if (!isfinite(m->degradation.drift_per_hour) ||
		    !isfinite(m->degradation.noise_growth_per_hour) ||
		    m->degradation.noise_growth_per_hour < 0)
			return "degradation drift must be finite and noise growth finite and 0 or more";

		if (!isfinite(m->noise.amplitude) ||
		    m->noise.amplitude < 0)
			return "noise amplitude must be a finite number, 0 or more";

		if (m->noise.amplitude > 0 &&
		    (m->noise.every_ms == 0 || m->noise.every_ms > 86400000))
			return "noise every-ms must be between 1 and 86400000";

		if (m->shape == MODEL_SINE &&
		    (m->period_ms == 0 || m->period_ms > 86400000 ||
		     !isfinite(m->offset) || !isfinite(m->amplitude) || !isfinite(m->phase_deg)))
			return "sine needs finite numbers and a period-ms between 1 and 86400000";

		if (m->shape == MODEL_LAG &&
		    (m->tau_ms == 0 || m->tau_ms > 86400000 ||
		     !isfinite(m->offset) || !isfinite(m->gain) || !isfinite(m->initial) ||
		     !isfinite(m->target_value)))
			return "lag needs finite numbers and a tau-ms between 1 and 86400000";
	}

	if (point->kind != POINT_RAMP)
		return NULL;

	if (!isfinite(point->ramp.from) ||
	    !isfinite(point->ramp.to) ||
	    !isfinite(point->ramp.step))
		return "ramp numbers must be finite";

	if (point->ramp.step <= 0)
		return "ramp step must be greater than 0";

	if (point->ramp.every_ms == 0)
		return "ramp every-ms must be greater than 0";

	/* ramp_value() stores the step count in u64 and bounce doubles it. Leave room for both. */
	steps = fabs(point->ramp.to - point->ramp.from) / point->ramp.step + 1e-9;
	if (!isfinite(steps) || steps >= 0x1p63)
		return "ramp range is too large for the step";

	return NULL;
}

bool
device_mqtt_topic_ok(const char* topic)
{
	size_t	len = topic ? strlen(topic) : 0;

	return len > 0 &&
	       len < DEVICE_MQTT_TOPIC_MAX &&
	       strcspn(topic, "+#") == len;
}

bool
device_mqtt_prefix_ok(const char* prefix)
{
	size_t	len = prefix ? strlen(prefix) : 0;

	return prefix &&
	       len < DEVICE_MQTT_PREFIX_MAX &&
	       strcspn(prefix, "+#") == len;
}

u32
device_mqtt_path(const char* prefix, const char* topic, char out[DEVICE_MQTT_PATH_MAX])
{
	const char*	parts[2] = { prefix ? prefix : "", topic ? topic : "" };
	u32		n = 0;

	for (u32 i = 0; i < 2; i++)
	{
		const char*	p = parts[i];

		while (*p == '/')
			p++;
		if (!*p)
			continue;
		if (n > 0 &&
		    out[n - 1] != '/')
			out[n++] = '/';
		while (*p &&
		       n < DEVICE_MQTT_PATH_MAX - 1)
			out[n++] = *p++;
	}
	out[n] = '\0';
	return n;
}

const device_t*
device_mqtt_find(device_t* const* devices, u32 count, const char* path,
		 const device_t* skip, u32* index)
{
	char	other[DEVICE_MQTT_PATH_MAX];

	for (u32 d = 0; d < count; d++)
	{
		const device_t*	dev = devices[d];

		if (dev == skip ||
		    !dev->mqtt_prefix[0])
			continue;
		for (u32 i = 0; i < dev->point_count; i++)
		{
			if (!dev->points[i].mqtt_topic)
				continue;
			device_mqtt_path(dev->mqtt_prefix, dev->points[i].mqtt_topic, other);
			if (strcmp(other, path) != 0)
				continue;
			*index = i;
			return dev;
		}
	}
	return NULL;
}

const device_t*
device_find_mqtt_clash(device_t* const* devices, u32 count, const device_t* dev, const char* prefix,
		       u32* point, u32* other_point)
{
	for (u32 p = 0; prefix[0] && p < dev->point_count; p++)
	{
		char		path[DEVICE_MQTT_PATH_MAX];
		const device_t*	other;

		if (!dev->points[p].mqtt_topic)
			continue;
		device_mqtt_path(prefix, dev->points[p].mqtt_topic, path);
		other = device_mqtt_find(devices, count, path, dev, other_point);
		if (other)
		{
			*point = p;
			return other;
		}
	}
	return NULL;
}

u32
device_find_lag_without_target(const device_t* dev, u32 first)
{
	for (u32 i = first; i < dev->point_count; i++)
	{
		const point_t*	point = &dev->points[i];

		if (model_needs_target(&point->model) &&
		    device_find_point(dev, (space_kind_t)point->model.target_space,
				      point->model.target_address) == DEVICE_MAX_POINTS)
			return i;
	}
	return DEVICE_MAX_POINTS;
}

u32
device_find_topic_without_prefix(const device_t* dev)
{
	for (u32 i = 0; !dev->mqtt_prefix[0] && i < dev->point_count; i++)
	{
		if (dev->points[i].mqtt_topic &&
		    dev->points[i].mqtt_topic[0])
			return i;
	}
	return DEVICE_MAX_POINTS;
}

const char*
device_add_point(device_t* dev, const point_t* point)
{
	const char*	error = validate_point(dev, point);
	u32		width = point_width(point);
	u32		index = dev->point_count;
	bool		mapped = point->space != SPACE_NONE;
	char*		name = NULL;
	char*		text = NULL;
	char*		note = NULL;
	char*		unit_text = NULL;

	if (error)
		return error;

	if (point->name &&
	    point->name[0])
	{
		size_t	len = strlen(point->name) + 1;

		name = ARENA_PUSH_ARRAY(dev->arena, char, len);
		if (!name)
			return "out of memory while storing a point name";
		memcpy(name, point->name, len);
	}

	if (point->type == VT_STRING)
	{
		size_t	len = point->text ? strlen(point->text) : 0;

		/* Rounded up to 8 so that the next arena struct stays aligned. */
		text = ARENA_PUSH_ARRAY_ALIGNED(dev->arena, char, (2u * point->length + 7) & ~7u, 8);
		if (!text)
			return "out of memory while storing a string";
		memset(text, point->padding, 2u * point->length);
		if (len)
			memcpy(text, point->text, len);
	}

	if (point->note &&
	    point->note[0])
	{
		size_t	len = strlen(point->note) + 1;

		note = ARENA_PUSH_ARRAY(dev->arena, char, len);
		if (!note)
			return "out of memory while storing a note";
		memcpy(note, point->note, len);
	}

	if (point->unit &&
	    point->unit[0])
	{
		size_t	len = strlen(point->unit) + 1;

		unit_text = ARENA_PUSH_ARRAY(dev->arena, char, len);
		if (!unit_text)
			return "out of memory while storing a unit";
		memcpy(unit_text, point->unit, len);
	}

	char*	mqtt_topic = NULL;

	if (point->mqtt_topic &&
	    point->mqtt_topic[0])
	{
		size_t	len = strlen(point->mqtt_topic) + 1;

		mqtt_topic = ARENA_PUSH_ARRAY(dev->arena, char, len);
		if (!mqtt_topic)
			return "out of memory while storing an mqtt topic";
		memcpy(mqtt_topic, point->mqtt_topic, len);
	}

	u16*	words = NULL;

	if (point->space == SPACE_NONE)
	{
		/* Rounded up to 4 so that the next arena struct stays aligned. */
		words = ARENA_PUSH_ARRAY_ALIGNED(dev->arena, u16, (width + 3u) & ~3u, 8);
		if (!words)
			return "out of memory while storing a point value";
		memset(words, 0, ((width + 3u) & ~3u) * sizeof(u16));
	}

	wall_refresh(dev);
	dev->points[index] = *point;
	dev->points[index].name = name;
	dev->points[index].text = text;
	dev->points[index].note = note;
	dev->points[index].unit = unit_text;
	dev->points[index].mqtt_topic = mqtt_topic;
	dev->points[index].words = words;
	dev->points[index].configured_kind = point->kind;
	dev->point_count++;
	if (name)
		name_map_put(dev->point_names, name, index);

	if (mapped)
	{
		for (u32 i = 0; i < width; i++)
			dev->spaces[point->space].owner[point->address + i] = (u16)(index + 1);
	}

	point_apply(dev, index, dev->start_ms);
	return NULL;
}

void
device_tick(device_t* dev, u64 now_ms)
{
	dev->now_ms = now_ms;
	wall_refresh(dev);
	for (u32 i = 0; i < dev->point_count; i++)
	{
		if (!point_is_timed(&dev->points[i]))
			continue;
		point_apply(dev, i, now_ms);
	}
	device_machines_advance(dev, now_ms);
}

void
device_reset_models_from(device_t* dev, u32 first, u64 now_ms)
{
	for (u32 i = first; i < dev->point_count; i++)
	{
		if (point_is_timed(&dev->points[i]))
			model_reset(&dev->points[i].model);
	}
	for (u32 i = first; i < dev->point_count; i++)
	{
		if (point_is_timed(&dev->points[i]))
			point_apply(dev, i, now_ms);
	}
}

void
device_reset_models(device_t* dev, u64 now_ms)
{
	device_reset_models_from(dev, 0, now_ms);
}

bool
device_range_failed(const device_t* dev, space_kind_t space, u32 address, u32 count)
{
	const space_t*	table = &dev->spaces[space];
	u64		elapsed = dev->now_ms > dev->start_ms ? dev->now_ms - dev->start_ms : 0;

	for (u32 i = 0; i < count && address + i < ADDRESS_SPACE_SIZE; i++)
	{
		u16			owner = table->owner[address + i];
		const struct model_degradation_t*	deg = NULL;

		if (owner == 0 ||
		    (u32)owner > dev->point_count)
			continue;

		deg = &dev->points[owner - 1].model.degradation;
		if (deg->has_fail &&
		    elapsed >= deg->fail_after_ms)
			return true;
	}
	return false;
}

void
device_restart(device_t* dev, u64 now_ms)
{
	dev->start_ms = now_ms;
	dev->now_ms   = now_ms;
	wall_refresh(dev);
	for (u32 i = 0; i < dev->point_count; i++)
	{
		point_t*	point = &dev->points[i];
		point_kind_t	kind  = point->configured_kind;

		if (point->pinned)
		{
			if (point->kind_before_pin == POINT_MACHINE)
				kind = POINT_MACHINE;
			point->pinned = false;
		}
		else if (point->kind == POINT_MACHINE)
			kind = POINT_MACHINE;
		point->kind = kind;
		point_apply(dev, i, now_ms);
	}
	device_reset_models(dev, now_ms);
	device_machines_restart(dev, now_ms);
	device_actions_restart(dev);
	/* Reboot re-arms every fault schedule from the new start time. The restart
	 * kind keeps its own progress so a scheduled restart advances through its
	 * steps and stops instead of re-arming itself forever; an overlay restart
	 * fault follows the machine's fresh activation time for the same reason. */
	{
		trigger_state_t restart_state = dev->fault_runtime.by_kind[FAULT_RESTART];
		fault_set_t effective = device_effective_faults(dev);

		if ((effective.present & FAULT_BIT(FAULT_RESTART)) != 0 &&
		    effective.by_kind[FAULT_RESTART].source == restart_state.source)
			restart_state.origin_ms = effective.by_kind[FAULT_RESTART].origin_ms;
		dev->fault_runtime = (fault_runtime_t){ 0 };
		dev->fault_runtime.by_kind[FAULT_RESTART] = restart_state;
	}
}

u32
device_find_point(const device_t* dev, space_kind_t space, u32 address)
{
	const point_t*	point = NULL;
	u16		owner = 0;

	if (space >= SPACE_COUNT || address >= ADDRESS_SPACE_SIZE)
		return DEVICE_MAX_POINTS;

	owner = dev->spaces[space].owner[address];
	if (owner == 0 || (u32)owner > dev->point_count)
		return DEVICE_MAX_POINTS;

	point = &dev->points[owner - 1];
	if (point->space != space || point->address != address)
		return DEVICE_MAX_POINTS;
	return owner - 1;
}

/** @brief True when [address, address+qty) is inside the table and fully defined. */
static inline bool
range_is_defined(const space_t* space, u32 address, u32 qty)
{
	if (qty == 0 ||
	    address >= ADDRESS_SPACE_SIZE ||
	    qty > ADDRESS_SPACE_SIZE - address)
		return false;

	for (u32 i = 0; i < qty; i++)
	{
		if (space->owner[address + i] == 0)
			return false;
	}
	return true;
}

bool
device_read(const device_t* dev, space_kind_t space, u32 address, u32 qty, u16* out)
{
	const space_t*	table = &dev->spaces[space];

	if (!range_is_defined(table, address, qty))
		return false;

	for (u32 i = 0; i < qty; i++)
		out[i] = table->value[address + i];
	return true;
}

bool
device_range_readable(const device_t* dev, space_kind_t space, u32 address, u32 qty)
{
	const space_t*	table = &dev->spaces[space];

	for (u32 i = 0; i < qty && address + i < ADDRESS_SPACE_SIZE; i++)
	{
		u16	owner = table->owner[address + i];

		if (owner != 0 &&
		    !dev->points[owner - 1].readable)
			return false;
	}
	return true;
}

bool
device_client_read(const device_t* dev, space_kind_t space, u32 address, u32 qty, u16* out)
{
	return device_range_readable(dev, space, address, qty) &&
	       device_read(dev, space, address, qty, out);
}

bool
device_write(device_t* dev, space_kind_t space, u32 address, u32 qty, const u16* in)
{
	space_t* table = &dev->spaces[space];

	if (!range_is_defined(table, address, qty))
		return false;
	for (u32 i = 0; i < qty; i++)
	{
		u16 owner = table->owner[address + i];

		if (dev->points[owner - 1].kind == POINT_MACHINE)
			return false;
	}

	for (u32 i = 0; i < qty; i++)
	{
		u16 owner = table->owner[address + i];

		table->value[address + i] = in[i];
		if (dev->points[owner - 1].kind != POINT_MACHINE)
			dev->points[owner - 1].kind = POINT_STATIC;
	}
	device_machines_on_write(dev, space, address, qty, dev->now_ms);
	return true;
}

bool
device_range_writable(const device_t* dev, space_kind_t space, u32 address, u32 qty)
{
	const space_t*	table = &dev->spaces[space];

	for (u32 i = 0; i < qty && address + i < ADDRESS_SPACE_SIZE; i++)
	{
		u16 owner = table->owner[address + i];

		if (owner != 0 &&
		    (dev->points[owner - 1].read_only ||
		     dev->points[owner - 1].kind == POINT_MACHINE))
			return false;
	}
	return true;
}

bool
device_client_write(device_t* dev, space_kind_t space, u32 address, u32 qty, const u16* in)
{
	return device_range_writable(dev, space, address, qty) &&
	       device_write(dev, space, address, qty, in);
}

/** @brief The words that hold a point's value: its table cells, or its own words when unmapped. */
static u16*
point_store(const device_t* dev, const point_t* point)
{
	return point->space == SPACE_NONE ? point->words : (u16*)dev->spaces[point->space].value + point->address;
}

bool
device_write_in_limits(const device_t* dev, space_kind_t space, u32 address, u32 qty, const u16* in)
{
	const space_t*	table = &dev->spaces[space];

	for (u32 i = 0; i < qty && address + i < ADDRESS_SPACE_SIZE; i++)
	{
		u16		owner = table->owner[address + i];
		const point_t*	point = owner ? &dev->points[owner - 1] : NULL;
		u16		words[4];
		u32		width;

		/* A point is checked once: at its first cell, or at the first cell the write touches. */
		if (!point ||
		    !point->has_range ||
		    point->space != space ||
		    point->read_only ||
		    point->kind == POINT_MACHINE ||
		    (point->address != address + i && i != 0))
			continue;
		width = point_width(point);
		for (u32 j = 0; j < width; j++)
		{
			u32	cell = point->address + j;

			words[j] = cell >= address && cell < address + qty ? in[cell - address] : table->value[cell];
		}
		if (!device_value_in_limits(dev, (u32)(point - dev->points),
					    decode_value(point->type, point->order, point->byte_order, words)))
			return false;
	}
	return true;
}

bool
device_value_in_limits(const device_t* dev, u32 index, f64 value)
{
	const point_t*	point = index < dev->point_count ? &dev->points[index] : NULL;

	return !point ||
	       !point->has_range ||
	       (value >= point->range_min && value <= point->range_max);
}

u32
device_find_point_named(const device_t* dev, const char* name)
{
	const u32*	index = name ? name_map_get(dev->point_names, name) : NULL;

	return index ? *index : DEVICE_MAX_POINTS;
}

bool
device_get_point_at(const device_t* dev, u32 index, val_t* out)
{
	const point_t*	point = NULL;

	if (index >= dev->point_count ||
	    !out ||
	    dev->points[index].type == VT_STRING)
		return false;

	point = &dev->points[index];
	if (point->type == VT_BOOL)
	{
		out->type = VAL_BOOL;
		out->b    = point_store(dev, point)[0] != 0;
		out->n    = 0;
	}
	else
	{
		out->type = VAL_NUM;
		out->n    = decode_value(point->type, point->order, point->byte_order,
					 point_store(dev, point));
		out->b    = false;
	}
	return true;
}

bool
device_get_point(const device_t* dev, space_kind_t space, u32 address, val_t* out)
{
	u32	index = device_find_point(dev, space, address);

	return index != DEVICE_MAX_POINTS &&
	       device_get_point_at(dev, index, out);
}

static bool
set_point_at(device_t* dev, u32 index, const val_t* in, bool machine)
{
	point_t*	point = NULL;
	u16		words[4] = { 0 };
	u16*		store = NULL;
	f64		value = 0;

	if (index >= dev->point_count ||
	    !in ||
	    dev->points[index].type == VT_STRING)
		return false;
	point = &dev->points[index];
	if (in->type != (point->type == VT_BOOL ? VAL_BOOL : VAL_NUM))
		return false;

	value = in->type == VAL_BOOL ? (in->b ? 1.0 : 0.0) : in->n;
	encode_value(point->type, point->order, point->byte_order, value, words);
	store = point_store(dev, point);
	for (u32 i = 0; i < value_width(point->type); i++)
		store[i] = words[i];

	if (machine)
		point->kind = POINT_MACHINE;
	else if (point->kind != POINT_MACHINE)
		point->kind = POINT_STATIC;
	return true;
}

static bool
set_point(device_t* dev, space_kind_t space, u32 address, const val_t* in, bool machine)
{
	u32	index = device_find_point(dev, space, address);

	return index != DEVICE_MAX_POINTS &&
	       set_point_at(dev, index, in, machine);
}

bool
device_set_point_at(device_t* dev, u32 index, const val_t* in)
{
	point_kind_t	before = index < dev->point_count ? dev->points[index].kind : POINT_STATIC;
	bool		was    = index < dev->point_count && dev->points[index].pinned;

	if (!set_point_at(dev, index, in, true))
		return false;
	if (!was)
		dev->points[index].kind_before_pin = before;
	dev->points[index].pinned = true;
	return true;
}

bool
device_release_point_at(device_t* dev, u32 index, u64 now_ms)
{
	point_t*	point = index < dev->point_count ? &dev->points[index] : NULL;

	if (!point ||
	    !point->pinned)
		return false;
	point->pinned = false;
	point->kind   = point->kind_before_pin == POINT_MACHINE ? POINT_MACHINE : point->configured_kind;
	if (point->kind != POINT_MACHINE)
		point_apply(dev, index, now_ms);
	return true;
}

bool
device_set_point(device_t* dev, space_kind_t space, u32 address, const val_t* in)
{
	return set_point(dev, space, address, in, true);
}

client_write_t
device_client_write_check(const device_t* dev, u32 index, const val_t* in, u32 text_len)
{
	const point_t*	point = index < dev->point_count ? &dev->points[index] : NULL;

	if (!point ||
	    point->read_only ||
	    point->space == SPACE_DISCRETE ||
	    point->space == SPACE_INPUT)
		return CLIENT_WRITE_NOT_WRITABLE;
	if (point->kind == POINT_MACHINE)
		return CLIENT_WRITE_MACHINE;
	if (point->type == VT_STRING)
		return in || text_len > 2u * point->length ? CLIENT_WRITE_INVALID : CLIENT_WRITE_OK;
	if (!in ||
	    in->type != (point->type == VT_BOOL ? VAL_BOOL : VAL_NUM))
		return CLIENT_WRITE_INVALID;
	return device_value_in_limits(dev, index, in->type == VAL_BOOL ? (in->b ? 1.0 : 0.0) : in->n)
		? CLIENT_WRITE_OK : CLIENT_WRITE_OUT_OF_RANGE;
}

bool
device_client_write_point(device_t* dev, u32 index, const val_t* in)
{
	const point_t*	point = index < dev->point_count ? &dev->points[index] : NULL;

	if (device_client_write_check(dev, index, in, 0) != CLIENT_WRITE_OK ||
	    point->type == VT_STRING ||
	    !set_point_at(dev, index, in, false))
		return false;
	if (point->space != SPACE_NONE)
		device_machines_on_write(dev, point->space, point->address, point_width(point), dev->now_ms);
	return true;
}

bool
device_client_write_text(device_t* dev, u32 index, const char* text, u32 len)
{
	const point_t*	point = index < dev->point_count ? &dev->points[index] : NULL;
	u8		bytes[2 * DEVICE_MAX_STRING_REGISTERS];
	u16		words[DEVICE_MAX_STRING_REGISTERS];

	if (!text ||
	    device_client_write_check(dev, index, NULL, len) != CLIENT_WRITE_OK ||
	    point->type != VT_STRING)
		return false;
	memset(bytes, point->padding, 2u * point->length);
	memcpy(bytes, text, len);
	encode_string(point->byte_order, bytes, point->length, words);
	memcpy(point_store(dev, point), words, point->length * sizeof(u16));
	if (point->space != SPACE_NONE)
		device_machines_on_write(dev, point->space, point->address, point->length, dev->now_ms);
	return true;
}

bool
device_set_point_host(device_t* dev, space_kind_t space, u32 address, const val_t* in)
{
	return set_point(dev, space, address, in, false);
}

bool
device_get_string(const device_t* dev, space_kind_t space, u32 address, char* out, size_t size)
{
	const point_t*	point = NULL;
	u8		bytes[2 * DEVICE_MAX_STRING_REGISTERS];
	u32		index = device_find_point(dev, space, address);
	size_t		len = 0;

	if (index == DEVICE_MAX_POINTS ||
	    dev->points[index].type != VT_STRING ||
	    !out ||
	    size == 0)
		return false;

	point = &dev->points[index];
	decode_string(point->byte_order, &dev->spaces[space].value[address], point->length, bytes);
	while (len < 2u * point->length &&
	       bytes[len] != 0)
		len++;
	if (len >= size)
		return false;
	memcpy(out, bytes, len);
	out[len] = '\0';
	return true;
}

bool
device_set_string(device_t* dev, space_kind_t space, u32 address, const char* text)
{
	const point_t*	point = NULL;
	u8		bytes[2 * DEVICE_MAX_STRING_REGISTERS] = { 0 };
	u16		words[DEVICE_MAX_STRING_REGISTERS];
	u32		index = device_find_point(dev, space, address);
	size_t		len = text ? strlen(text) : 0;

	if (index == DEVICE_MAX_POINTS ||
	    dev->points[index].type != VT_STRING ||
	    !text ||
	    len > 2u * dev->points[index].length)
		return false;

	point = &dev->points[index];
	memcpy(bytes, text, len);
	encode_string(point->byte_order, bytes, point->length, words);
	memcpy(&dev->spaces[space].value[address], words, point->length * sizeof(u16));
	return true;
}

static inline device_file_t*
find_file(const device_t* dev, u16 file_no)
{
	for (u32 i = 0; i < dev->file_count; i++)
	{
		if (dev->files[i].file_no == file_no)
			return &dev->files[i];
	}
	return NULL;
}

const char*
device_add_file_record(device_t* dev, u16 file_no, u16 record, u16 length,
		       const u16* values)
{
	device_file_t*		file = find_file(dev, file_no);
	file_segment_t*		seg  = NULL;
	u16*			copy = NULL;
	u32			end  = (u32)record + length;

	if (file_no < 0x0001)
		return "file number must be between 1 and 65535";

	if (length == 0)
		return "file record length must be at least 1";

	if (length > DEVICE_MAX_RECORD_VALUES)
		return "too many record values";

	if (end - 1 > 0x270F)
		return "file record does not fit before record 9999";

	if (!file)
	{
		if (dev->file_count >= DEVICE_MAX_FILES)
			return "too many files on one device";
		file = &dev->files[dev->file_count++];
		file->file_no = file_no;
	}

	for (u32 i = 0; i < file->segment_count; i++)
	{
		u32	seg_end = (u32)file->segments[i].record + file->segments[i].length;

		if ((u32)record < seg_end && end > file->segments[i].record)
			return "file record range overlaps another record";
	}

	if (file->segment_count >= DEVICE_MAX_FILE_SEGMENTS)
		return "too many records in one file";

	copy = ARENA_PUSH_ARRAY(dev->arena, u16, length);
	if (!copy)
		return "out of memory while storing file records";

	for (u32 i = 0; i < length; i++)
		copy[i] = values[i];

	seg = &file->segments[file->segment_count++];
	seg->record = record;
	seg->length = length;
	seg->values = copy;
	return NULL;
}

const char*
device_remove_file_record(device_t* dev, u16 file_no, u16 record)
{
	device_file_t*	file = find_file(dev, file_no);

	if (!file)
		return "no such file";
	for (u32 i = 0; i < file->segment_count; i++)
	{
		if (file->segments[i].record != record)
			continue;
		memmove(&file->segments[i], &file->segments[i + 1], (file->segment_count - i - 1) * sizeof(file->segments[0]));
		file->segment_count--;
		if (file->segment_count == 0)
		{
			u32	at = (u32)(file - dev->files);

			memmove(&dev->files[at], &dev->files[at + 1], (dev->file_count - at - 1) * sizeof(dev->files[0]));
			dev->file_count--;
		}
		return NULL;
	}
	return "no file record starts at that record number";
}

static bool
file_records_defined(const device_file_t* file, u16 record, u16 length)
{
	if (!file || length == 0)
		return false;

	for (u32 i = 0; i < length; i++)
	{
		u32	want  = (u32)record + i;
		bool	found = false;

		for (u32 s = 0; s < file->segment_count; s++)
		{
			const file_segment_t*	seg = &file->segments[s];

			if (want < seg->record || want >= (u32)seg->record + seg->length)
				continue;
			found = true;
			break;
		}
		if (!found)
			return false;
	}
	return true;
}

bool
device_can_write_file_records(const device_t* dev, u16 file_no, u16 record, u16 length)
{
	return file_records_defined(find_file(dev, file_no), record, length);
}

bool
device_read_file_records(const device_t* dev, u16 file_no, u16 record, u16 length,
			 u16* out)
{
	const device_file_t*	file = find_file(dev, file_no);

	if (!file_records_defined(file, record, length))
		return false;

	for (u32 i = 0; i < length; i++)
	{
		u32	want = (u32)record + i;

		for (u32 s = 0; s < file->segment_count; s++)
		{
			const file_segment_t*	seg = &file->segments[s];

			if (want < seg->record || want >= (u32)seg->record + seg->length)
				continue;
			out[i] = seg->values[want - seg->record];
			break;
		}
	}
	return true;
}

bool
device_write_file_records(device_t* dev, u16 file_no, u16 record, u16 length,
			  const u16* in)
{
	device_file_t*	file = find_file(dev, file_no);

	if (!file_records_defined(file, record, length))
		return false;

	for (u32 i = 0; i < length; i++)
	{
		u32	want = (u32)record + i;

		for (u32 s = 0; s < file->segment_count; s++)
		{
			file_segment_t*	seg = &file->segments[s];

			if (want < seg->record || want >= (u32)seg->record + seg->length)
				continue;
			seg->values[want - seg->record] = in[i];
			break;
		}
	}
	return true;
}

static inline device_fifo_t*
find_fifo(const device_t* dev, u16 address)
{
	for (u32 i = 0; i < dev->fifo_count; i++)
	{
		if (dev->fifos[i].address == address)
			return &dev->fifos[i];
	}
	return NULL;
}

const device_function_t*
device_find_function(const device_t* dev, u8 code)
{
	for (u32 i = 0; i < dev->function_count; i++)
	{
		if (code != 0 &&
		    dev->functions[i].modbus_code == code)
			return &dev->functions[i];
	}
	return NULL;
}

const char*
device_add_function(device_t* dev, const device_function_t* fc)
{
	for (u32 i = 0; i < dev->function_count; i++)
	{
		if (strcmp(dev->functions[i].name, fc->name) == 0)
			return "a function with that name is already defined on this device";
		if (fc->mqtt_topic[0] &&
		    strcmp(dev->functions[i].mqtt_topic, fc->mqtt_topic) == 0)
			return "a function with that MQTT topic is already defined on this device";
	}
	if (device_find_function(dev, fc->modbus_code))
		return "a function with that Modbus function code is already defined on this device";
	if (dev->function_count >= DEVICE_MAX_FUNCTIONS)
		return "too many functions on one device (max 8)";
	if (!dev->functions)
	{
		dev->functions = ARENA_PUSH_ARRAY_ALIGNED(dev->arena, device_function_t, DEVICE_MAX_FUNCTIONS, _Alignof(device_function_t));
		if (!dev->functions)
			return "out of memory while storing a function";
	}
	dev->functions[dev->function_count++] = *fc;
	return NULL;
}

const char*
device_remove_function(device_t* dev, const char* name)
{
	for (u32 i = 0; i < dev->function_count; i++)
	{
		if (strcmp(dev->functions[i].name, name) != 0)
			continue;
		memmove(&dev->functions[i], &dev->functions[i + 1], (dev->function_count - i - 1) * sizeof(dev->functions[0]));
		dev->function_count--;
		return NULL;
	}
	return "no function has that name on this device";
}

const char*
device_add_fifo(device_t* dev, u16 address, u16 count, const u16* values)
{
	device_fifo_t*	fifo = NULL;
	u16*		copy = NULL;

	if (count > DEVICE_MAX_FIFO_VALUES)
		return "FIFO queue can have at most 31 values";

	if (find_fifo(dev, address))
		return "FIFO address is already defined";

	if (dev->fifo_count >= DEVICE_MAX_FIFOS)
		return "too many FIFO queues on one device";

	/* Full capacity, so device_set_fifo() never needs the arena. */
	copy = ARENA_PUSH_ARRAY(dev->arena, u16, DEVICE_MAX_FIFO_VALUES);
	if (!copy)
		return "out of memory while storing FIFO queue values";
	for (u32 i = 0; i < count; i++)
		copy[i] = values[i];

	fifo = &dev->fifos[dev->fifo_count++];
	fifo->address = address;
	fifo->count   = count;
	fifo->values  = copy;
	return NULL;
}

const char*
device_remove_fifo(device_t* dev, u16 address)
{
	device_fifo_t*	fifo = find_fifo(dev, address);
	u32		at;

	if (!fifo)
		return "no FIFO is defined at that address";
	at = (u32)(fifo - dev->fifos);
	memmove(&dev->fifos[at], &dev->fifos[at + 1], (dev->fifo_count - at - 1) * sizeof(dev->fifos[0]));
	dev->fifo_count--;
	return NULL;
}

bool
device_set_fifo(device_t* dev, u16 address, u16 count, const u16* values)
{
	device_fifo_t*	fifo = find_fifo(dev, address);

	if (!fifo ||
	    count > DEVICE_MAX_FIFO_VALUES)
		return false;
	for (u32 i = 0; i < count; i++)
		fifo->values[i] = values[i];
	fifo->count = count;
	return true;
}

bool
device_read_fifo(const device_t* dev, u16 address, u16* count, u16* out)
{
	const device_fifo_t*	fifo = find_fifo(dev, address);

	if (!fifo)
		return false;

	*count = fifo->count;
	for (u32 i = 0; i < fifo->count; i++)
		out[i] = fifo->values[i];
	return true;
}

static inline device_canopen_object_t*
find_canopen_object(const device_t* dev, u8 node_id, u16 index, u8 subindex)
{
	for (u32 i = 0; i < dev->canopen_object_count; i++)
	{
		device_canopen_object_t* obj = &dev->canopen_objects[i];

		if (obj->node_id == node_id &&
		    obj->index == index &&
		    obj->subindex == subindex)
			return obj;
	}
	return NULL;
}

const char*
device_add_canopen_object(device_t* dev, u8 node_id, u16 index, u8 subindex,
			  u16 length, const u8* data)
{
	device_canopen_object_t* obj = NULL;

	if (node_id < 1 || node_id > 127)
		return "CANopen node id must be between 1 and 127";

	if (length == 0 || length > DEVICE_MAX_CANOPEN_OBJECT_BYTES)
		return "CANopen object length must be between 1 and 238 bytes";

	if (find_canopen_object(dev, node_id, index, subindex))
		return "CANopen object is already configured for this node, index and subindex";

	if (dev->canopen_object_count >= DEVICE_MAX_CANOPEN_OBJECTS)
		return "too many CANopen objects on one device (max 64)";

	obj = &dev->canopen_objects[dev->canopen_object_count++];
	obj->node_id  = node_id;
	obj->index    = index;
	obj->subindex = subindex;
	obj->length   = length;
	memcpy(obj->data, data, length);
	return NULL;
}

const char*
device_remove_canopen_object(device_t* dev, u8 node_id, u16 index, u8 subindex)
{
	device_canopen_object_t*	obj = find_canopen_object(dev, node_id, index, subindex);
	u32				at;

	if (!obj)
		return "no such CANopen object";
	at = (u32)(obj - dev->canopen_objects);
	memmove(&dev->canopen_objects[at], &dev->canopen_objects[at + 1],
		(dev->canopen_object_count - at - 1) * sizeof(dev->canopen_objects[0]));
	dev->canopen_object_count--;
	return NULL;
}

const char*
device_add_id_object(device_t* dev, u8 id, const char* value)
{
	u32	pos = 0;

	if (id >= DEVICE_ID_STANDARD_COUNT && id < 0x80)
		return "has an id outside 0-6 and 128-255";
	if (id >= 0x80 && !value[0])
		return "text must not be empty";
	if (strlen(value) > DEVICE_ID_OBJECT_MAX)
		return "text is too long (max 244 bytes)";
	if (id < DEVICE_ID_STANDARD_COUNT)
	{
		strcpy(dev->device_id[id], value);
		return NULL;
	}
	while (pos < dev->extended_id_count && dev->extended_id[pos].id < id)
		pos++;
	if (pos < dev->extended_id_count && dev->extended_id[pos].id == id)
		return "is configured more than once";
	if (dev->extended_id_count >= DEVICE_MAX_EXTENDED_IDS)
		return "is one extended object too many (max 32)";
	memmove(dev->extended_id + pos + 1, dev->extended_id + pos,
		(dev->extended_id_count - pos) * sizeof(dev->extended_id[0]));
	dev->extended_id[pos].id = id;
	strcpy(dev->extended_id[pos].value, value);
	dev->extended_id_count++;
	return NULL;
}

const device_canopen_object_t*
device_find_canopen_object(const device_t* dev, u8 node_id, u16 index, u8 subindex)
{
	return find_canopen_object(dev, node_id, index, subindex);
}

bool
device_canopen_read(const device_t* dev, u8 node_id, u16 index, u8 subindex,
		    u16 offset, u16 count, u8* out)
{
	const device_canopen_object_t* obj = device_find_canopen_object(dev, node_id, index, subindex);

	if (!obj || (u32)offset + count > obj->length)
		return false;

	memcpy(out, obj->data + offset, count);
	return true;
}

bool
device_canopen_write(device_t* dev, u8 node_id, u16 index, u8 subindex,
		     u16 offset, u16 count, const u8* in)
{
	device_canopen_object_t* obj = find_canopen_object(dev, node_id, index, subindex);

	if (!obj || (u32)offset + count > obj->length)
		return false;

	memcpy(obj->data + offset, in, count);
	return true;
}

const char*
device_script_note(device_t* dev, device_script_kind_t kind, u8 event, u8 code, const char* name,
		   const char* text, const char* other)
{
	device_script_t	note = { .kind = kind, .event = event, .code = code };
	device_script_t* slot = NULL;
	char*		copy;
	size_t		size = (name ? strlen(name) + 1 : 0) + strlen(text) + 1 + (other ? strlen(other) + 1 : 0);

	if (!dev->scripts)
	{
		dev->scripts = ARENA_PUSH_ARRAY_ALIGNED(dev->arena, device_script_t, DEVICE_MAX_SCRIPTS, 16);
		if (!dev->scripts)
			return "out of memory while keeping the text of a script";
		dev->script_count = 0;
	}
	for (u32 i = 0; name && i < dev->script_count; i++)
	{
		const device_script_t*	old = &dev->scripts[i];

		if (old->kind == kind &&
		    old->event == event &&
		    old->name &&
		    strcmp(old->name, name) == 0)
			slot = &dev->scripts[i];
	}
	if (!slot)
	{
		if (dev->script_count >= DEVICE_MAX_SCRIPTS)
			return "too many scripts on one device";
		slot = &dev->scripts[dev->script_count++];
	}
	/* Rounded up to 8 so that the next arena struct stays aligned. */
	copy = ARENA_PUSH_ARRAY_ALIGNED(dev->arena, char, (size + 7) & ~(size_t)7, 8);
	if (!copy)
		return "out of memory while keeping the text of a script";
	if (name)
	{
		note.name = copy;
		memcpy(copy, name, strlen(name) + 1);
		copy += strlen(name) + 1;
	}
	note.text = copy;
	memcpy(copy, text, strlen(text) + 1);
	copy += strlen(text) + 1;
	if (other)
	{
		note.other = copy;
		memcpy(copy, other, strlen(other) + 1);
	}
	*slot = note;
	return NULL;
}

const device_script_t*
device_script_find(const device_t* dev, device_script_kind_t kind, u8 event, const char* name)
{
	for (u32 i = 0; i < dev->script_count; i++)
	{
		const device_script_t*	note = &dev->scripts[i];

		if (note->kind == kind &&
		    note->event == event &&
		    note->name &&
		    strcmp(note->name, name) == 0)
			return note;
	}
	return NULL;
}
