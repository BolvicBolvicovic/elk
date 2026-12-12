/**
 * @file
 * @brief The rules for the names a user gives: devices, points and endpoints (name_ok()), remotes and allowed
 *        hosts (name_label_ok()).
 */
#ifndef UTIL_NAME_H
#define UTIL_NAME_H

#include "vlib/c_types.h"
#include <string.h>

/**
 * @brief True if `name` is 1 to `size - 1` lowercase letters, digits or '-'.
 *
 * `size` is the buffer size including the NUL, as the `*_NAME_MAX` and `ENDPOINT_ID_MAX` constants are.
 */
static inline bool
name_ok(const char* name, u32 size)
{
	size_t	length = name ? strlen(name) : 0;

	if (length < 1 ||
	    length >= size)
		return false;
	for (size_t i = 0; i < length; i++)
	{
		if ((name[i] >= 'a' && name[i] <= 'z') ||
		    (name[i] >= '0' && name[i] <= '9') ||
		    name[i] == '-')
			continue;
		return false;
	}
	return true;
}

/**
 * @brief True if `name` is 1 to `size - 1` letters, digits, '.', '-' or '_' (a remote, an allowed host name).
 */
static inline bool
name_label_ok(const char* name, u32 size)
{
	size_t	length = name ? strlen(name) : 0;

	return length > 0 &&
	       length < size &&
	       strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_") == length;
}

#endif
