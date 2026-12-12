/**
 * @file
 * @brief Typed targets of the client and the remotes: register counts and range checks of values.
 */
#include "api/target.h"

/** @brief The register type of a target; the ELK_RANGED flag of a copied point type is ignored. */
elk_value_type_t
target_type(const elk_target_t* t)
{
	return (elk_value_type_t)(t->type & ELK_TYPE_MASK);
}

/** @brief Registers a target of this type occupies; 0 for a type that has no register layout. */
u32
target_registers(const elk_target_t* t)
{
	switch (target_type(t))
	{
		case ELK_TYPE_U16:
		case ELK_TYPE_S16:
		{
			return 1;
		}
		case ELK_TYPE_U32:
		case ELK_TYPE_S32:
		case ELK_TYPE_F32:
		{
			return 2;
		}
		case ELK_TYPE_U64:
		case ELK_TYPE_S64:
		case ELK_TYPE_F64:
		{
			return 4;
		}
		case ELK_TYPE_STRING:
		{
			return t->length >= 1 && t->length <= 123 ? t->length : 0;
		}
		case ELK_TYPE_BOOL:
		case ELK_TYPE_MASK:
		case ELK_RANGED:
		default:
		{
			return 0;
		}
	}
}

/** @brief A number as a sign and a magnitude when it is a whole number that fits 64 bits; false otherwise. */
bool
target_value_as_integer(const elk_value_t* v, bool* neg, u64* mag)
{
	switch (v->kind)
	{
		case ELK_VALUE_UINT:
		{
			*neg = false;
			*mag = v->value.as_u64;
			return true;
		}
		case ELK_VALUE_INT:
		{
			*neg = v->value.as_s64 < 0;
			*mag = *neg ? (u64)0 - (u64)v->value.as_s64 : (u64)v->value.as_s64;
			return true;
		}
		case ELK_VALUE_FLOAT:
		{
			double	f = v->value.as_f64;
			double	g = f < 0 ? -f : f;

			if (!(g < 18446744073709551616.0) ||	/* also NaN */
			    (double)(u64)g != g)
				return false;
			*mag = (u64)g;
			*neg = f < 0 && *mag != 0;
			return true;
		}
		case ELK_VALUE_BOOL:
		case ELK_VALUE_TEXT:
		default:
		{
			return false;
		}
	}
}

/** @brief Whether the whole number sign/mag lies in the range of an integer register type. */
bool
target_integer_fits(elk_value_type_t type, bool neg, u64 mag)
{
	switch (type)
	{
		case ELK_TYPE_U16:
		{
			return !neg && mag <= 0xFFFF;
		}
		case ELK_TYPE_S16:
		{
			return mag <= (neg ? 0x8000u : 0x7FFFu);
		}
		case ELK_TYPE_U32:
		{
			return !neg && mag <= 0xFFFFFFFFu;
		}
		case ELK_TYPE_S32:
		{
			return mag <= (neg ? 0x80000000u : 0x7FFFFFFFu);
		}
		case ELK_TYPE_U64:
		{
			return !neg;
		}
		case ELK_TYPE_S64:
		{
			return mag <= (neg ? (u64)1 << 63 : ((u64)1 << 63) - 1);
		}
		case ELK_TYPE_F32:
		case ELK_TYPE_F64:
		case ELK_TYPE_BOOL:
		case ELK_TYPE_STRING:
		case ELK_TYPE_MASK:
		case ELK_RANGED:
		default:
		{
			return false;
		}
	}
}
