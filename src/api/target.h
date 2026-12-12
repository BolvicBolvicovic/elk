/**
 * @file
 * @brief What elk_client_read(), elk_client_write() and the remote calls share about an elk_target_t.
 */
#ifndef API_TARGET_H
#define API_TARGET_H

#include "elk.h"
#include "vlib/c_types.h"

/** @brief The register type of a target; the ELK_RANGED flag of a copied point type is ignored. */
elk_value_type_t	target_type(const elk_target_t* t);

/** @brief Registers a target of this type occupies; 0 for a type that has no register layout. */
u32			target_registers(const elk_target_t* t);

/** @brief A number as a sign and a magnitude when it is a whole number that fits 64 bits; false otherwise. */
bool			target_value_as_integer(const elk_value_t* v, bool* neg, u64* mag);

/** @brief Whether the whole number sign/mag lies in the range of an integer register type. */
bool			target_integer_fits(elk_value_type_t type, bool neg, u64 mag);

#endif
