/**
 * @file
 * @brief The payload text of a point's value; see mqtt_payload.h.
 */
#include "mqtt/mqtt_payload.h"
#include "util/mqtt_wire.h"
#include <string.h>

u32
mqtt_event_payload(const watch_event_t* event, char* out, u32 cap)
{
	switch (event->kind)
	{
	case WATCH_BOOL: { mqtt_text_bool(out, cap, event->b); } break;
	case WATCH_INT: { mqtt_text_int(out, cap, event->i); } break;
	case WATCH_UINT: { mqtt_text_uint(out, cap, event->u); } break;
	case WATCH_FLOAT:
	{
		mqtt_float_text(out, cap, event->f, event->point->type == VT_F32);
	} break;
	default:
	{
		size_t	len = strlen(event->text);

		if (len >= cap)
			len = cap - 1;
		memcpy(out, event->text, len);
		out[len] = '\0';
	} break;
	}
	return (u32)strlen(out);
}
