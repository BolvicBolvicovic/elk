/**
 * @file
 * @brief Point watch: samples every point and reports the ones that changed.
 */
#include "device/watch.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <string.h>

watch_t*
watch_new(arena_t* arena, device_t* const* devices, u32 count)
{
	watch_t*	watch = ARENA_PUSH_ARRAY_ALIGNED(arena, watch_t, 1, 16);
	u32		total = 0;

	if (!watch)
		return NULL;
	*watch = (watch_t){ 0 };

	if (count)
	{
		watch->devices = ARENA_PUSH_ARRAY_ALIGNED(arena, watch_device_t, count, 16);
		if (!watch->devices)
			return NULL;
	}
	watch->device_count = count;

	for (u32 d = 0; d < count; d++)
	{
		device_t*	dev = devices[d];

		watch->devices[d] = (watch_device_t){ .dev = dev, .generation = dev->generation, .points = dev->point_count };
		if (!dev->point_count)
			continue;
		watch->devices[d].slots = ARENA_PUSH_ARRAY_ALIGNED(arena, watch_slot_t, dev->point_count, 16);
		if (!watch->devices[d].slots)
			return NULL;
		for (u32 i = 0; i < dev->point_count; i++)
		{
			u32	width = point_width(&dev->points[i]);

			watch->devices[d].slots[i] = (watch_slot_t){ .offset = total, .width = (u16)width };
			total += width;
		}
	}

	if (total)
	{
		watch->words = ARENA_PUSH_ARRAY(arena, u16, total);
		if (!watch->words)
			return NULL;
		memset(watch->words, 0, total * sizeof(u16));
	}
	return watch;
}

bool
watch_covers(const watch_t* watch, device_t* const* devices, u32 count)
{
	if (watch->device_count != count)
		return false;
	for (u32 d = 0; d < count; d++)
	{
		if (watch->devices[d].dev != devices[d] ||
		    watch->devices[d].generation != devices[d]->generation ||
		    watch->devices[d].points != devices[d]->point_count)
			return false;
	}
	return true;
}

void
watch_carry(watch_t* to, const watch_t* from)
{
	for (u32 d = 0; d < to->device_count; d++)
	{
		const watch_device_t*	old = NULL;
		watch_device_t*		wd = &to->devices[d];

		for (u32 k = 0; k < from->device_count && !old; k++)
		{
			if (from->devices[k].dev == wd->dev &&
			    from->devices[k].generation == wd->generation)
				old = &from->devices[k];
		}
		for (u32 i = 0; old && i < wd->points && i < old->points; i++)
		{
			const watch_slot_t*	was = &old->slots[i];
			watch_slot_t*		slot = &wd->slots[i];

			if (!was->valid ||
			    was->width != slot->width)
				continue;
			memcpy(&to->words[slot->offset], &from->words[was->offset], slot->width * sizeof(u16));
			slot->valid = true;
		}
	}
	to->resume_device = from->resume_device;
	to->resume_point  = from->resume_point;
}

void
watch_mark_all_changed(watch_t* watch)
{
	for (u32 d = 0; d < watch->device_count; d++)
	{
		for (u32 i = 0; i < watch->devices[d].points; i++)
			watch->devices[d].slots[i].valid = false;
	}
}

void
watch_sample(device_t* dev, u32 index, watch_event_t* out)
{
	const point_t*	point = &dev->points[index];
	const u16*	now = point->space == SPACE_NONE ? point->words :
			&dev->spaces[point->space].value[point->address];
	u32		width = point_width(point);

	*out = (watch_event_t){ .dev = dev, .index = index, .point = point };
	switch (point->type)
	{
	case VT_BOOL:
	{
		out->kind = WATCH_BOOL;
		out->b = now[0] != 0;
	} break;
	case VT_S16:
	case VT_S32:
	case VT_S64:
	{
		u64	raw = decode_bits(width, point->order, point->byte_order, now);

		out->kind = WATCH_INT;
		out->i = point->type == VT_S16 ? (s16)raw
			: point->type == VT_S32 ? (s32)raw
			: (s64)raw;
	} break;
	case VT_U16:
	case VT_U32:
	case VT_U64:
	{
		out->kind = WATCH_UINT;
		out->u = decode_bits(width, point->order, point->byte_order, now);
	} break;
	case VT_F32:
	case VT_F64:
	{
		out->kind = WATCH_FLOAT;
		out->f = decode_value(point->type, point->order, point->byte_order, now);
	} break;
	case VT_STRING:
	{
		out->kind = WATCH_TEXT;
		decode_string(point->byte_order, now, width, (u8*)out->text);
		out->text[2 * width] = '\0';
	} break;
	default: { INVALID_CODE_PATH; } break;
	}
}

u32
watch_poll(watch_t* watch, u64 now_ms, watch_fn_t fn, void* user)
{
	u32	calls = 0;
	u32	d = watch->resume_device;
	u32	i = watch->resume_point;
	u32	start_point;

	/* The time update a read does before it reads the tables: ramps, models, clocks and
	 * machines move to now_ms. Nothing else a request runs is called here. */
	for (u32 k = 0; k < watch->device_count; k++)
		device_tick(watch->devices[k].dev, now_ms);
	if (watch->device_count == 0)
		return 0;
	if (d >= watch->device_count)
	{
		d = 0;
		i = 0;
	}
	start_point = i;

	/* Every point once, from the resume position round to just before it. */
	for (u32 visited = 0; visited <= watch->device_count; visited++)
	{
		watch_device_t*	wd = &watch->devices[d];
		device_t*	dev = wd->dev;
		u32		end = wd->points;

		if (visited == watch->device_count)
			end = MIN(start_point, wd->points);	/* the start device again, up to where we began */
		for (; i < end; i++)
		{
			watch_slot_t*	slot = &wd->slots[i];
			const point_t*	point = &dev->points[i];
			const u16*	now = point->space == SPACE_NONE ? point->words :
					&dev->spaces[point->space].value[point->address];
			u16*		last = &watch->words[slot->offset];
			watch_event_t	event = { .dev = dev, .index = i, .point = point };

			if (slot->valid &&
			    memcmp(last, now, slot->width * sizeof(u16)) == 0)
				continue;

			watch_sample(dev, i, &event);
			if (!fn(user, &event))
			{
				watch->resume_device = d;
				watch->resume_point  = i;
				return calls;
			}
			memcpy(last, now, slot->width * sizeof(u16));
			slot->valid = true;
			calls++;
		}
		d = (d + 1) % watch->device_count;
		i = 0;
	}
	return calls;
}
