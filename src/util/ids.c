/**
 * @file
 * @brief Lookup and checks of the elk_id_t arrays that devices, points and targets carry.
 */
#include "util/ids.h"

const elk_id_t*
ids_find(const elk_id_t* ids, size_t count, elk_protocol_t protocol)
{
	for (size_t i = 0; i < count && ids; i++)
	{
		if (ids[i].protocol == protocol)
			return &ids[i];
	}
	return NULL;
}

const char*
ids_check(const elk_id_t* ids, size_t count)
{
	if (!ids &&
	    count)
		return "ids is NULL but count is not 0";
	for (size_t i = 0; i < count; i++)
	{
		if ((unsigned)ids[i].protocol >= ELK_PROTOCOL_COUNT)
			return "an id has an unknown protocol";
		if (ids[i].protocol != ELK_PROTOCOL_NONE &&
		    ids_find(ids, i, ids[i].protocol))
			return "two ids are for the same protocol";
	}
	return NULL;
}
