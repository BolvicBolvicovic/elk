/**
 * @file
 * @brief Point watch: notices which points of a list of devices changed value since the last poll.
 */
#ifndef WATCH_H
#define WATCH_H

#include "vlib/arena.h"
#include "vlib/c_types.h"
#include "device/device.h"
#include <stdbool.h>

typedef enum watch_kind_t watch_kind_t;
typedef struct watch_event_t watch_event_t;
typedef struct watch_slot_t watch_slot_t;
typedef struct watch_device_t watch_device_t;
typedef struct watch_t watch_t;

/** @brief Which member of watch_event_t holds the value. */
enum watch_kind_t
{
	WATCH_BOOL,	/**< coils and discrete inputs: `b` */
	WATCH_INT,	/**< s16, s32, s64: `i` */
	WATCH_UINT,	/**< u16, u32, u64: `u` */
	WATCH_FLOAT,	/**< f32, f64: `f` */
	WATCH_TEXT,	/**< strings: `text` */
};

/** @brief One changed point, as handed to the callback of watch_poll(); valid during the call. */
struct watch_event_t
{
	device_t*	dev;
	u32		index;		/**< index of the point in `dev->points` */
	const point_t*	point;		/**< space, address, type and note live there */
	watch_kind_t	kind;
	bool		b;
	s64		i;
	u64		u;
	f64		f;
	char		text[2 * DEVICE_MAX_STRING_REGISTERS + 1];	/**< up to the first NUL */
};

/** @brief Last reported value of one point: its raw registers, so every type compares alike. */
struct watch_slot_t
{
	u32	offset;	/**< first register in `watch_t.words` */
	u16	width;	/**< point_width() at creation */
	bool	valid;	/**< false until reported once (and after watch_mark_all_changed()) */
};

/** @brief The points of one device that existed at creation. */
struct watch_device_t
{
	device_t*	dev;
	u32		generation;	/**< device_t::generation when the watch was built */
	u32		points;
	watch_slot_t*	slots;
};

/**
 * @brief Caller callback of watch_poll(): one call per changed point.
 *
 * Returns true when the caller took the change (the watch remembers the value as reported), false
 * when it cannot take it now (a full send queue): the point stays changed and the poll stops there,
 * and the next poll starts with that point.
 */
typedef bool (*watch_fn_t)(void* user, const watch_event_t* event);

/**
 * @brief What a publisher needs to publish "on change": the last value reported per point.
 *
 * Sized once by watch_new() (one slot and its registers per point that exists then; a point added
 * later is not watched), nothing allocates afterwards. Not thread-safe: it runs inside an endpoint
 * step with the context lock held and never locks or blocks.
 */
struct watch_t
{
	u32		device_count;
	watch_device_t*	devices;
	u16*		words;
	u32		resume_device;	/**< where the next poll starts: the point a refused callback left */
	u32		resume_point;
};

/** @brief Creates a watch over `devices` (borrowed, `count` entries) in `arena`; NULL when it is out of memory. Every point is reported by the first poll. */
watch_t*	watch_new(arena_t* arena, device_t* const* devices, u32 count);

/** @brief True when @p watch was made for exactly these devices with their current point counts
 *         (false: a device or a point was added since, and a new watch is needed to see it). */
bool		watch_covers(const watch_t* watch, device_t* const* devices, u32 count);

/**
 * @brief Copies what @p from last reported into @p to, for every point both watch (same device,
 *        same index), so a watch rebuilt after devices or points were added reports only the new
 *        points and the real changes; the poll position carries over too.
 */
void		watch_carry(watch_t* to, const watch_t* from);

/**
 * @brief Decodes point @p index of @p dev as it is now into @p out (the event watch_poll() hands over),
 *        without comparing it to anything. A broker uses it to send the current value of a point.
 *
 * Reads the point's registers as they are: it does not advance time, so call device_tick() first
 * when the value must be current. @p index must be below `dev->point_count`.
 */
void		watch_sample(device_t* dev, u32 index, watch_event_t* out);

/** @brief Makes the next poll report every point again (a publisher that just connected). */
void		watch_mark_all_changed(watch_t* watch);

/**
 * @brief Samples every point as of `now_ms` and calls `fn` for each one whose value differs from the
 *        last reported one, and remembers it when `fn` took it. Returns the number of changes taken.
 *
 * Points are visited in order, starting where the last poll stopped and wrapping around, so a
 * caller that can take only part of the changes per poll reaches every point in turn. When `fn`
 * refuses a change the poll stops there.
 *
 * It costs O(points): one device_tick() per device plus a register compare per point. Sampling
 * is the time update a Modbus read does first, and nothing else: no hook, point action, fault
 * decision or counter runs, and nothing that advances only on a client read. Values moved by
 * host or client writes, machines, remotes and time-driven points all show up here.
 */
u32		watch_poll(watch_t* watch, u64 now_ms, watch_fn_t fn, void* user);

#endif
