/* Public value helpers (elk_registers_to_value() and friends) against known vectors. */
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "elk.h"
#include <math.h>
#include <string.h>

static const elk_word_order_t WORD_ORDERS[] = { ELK_WORDS_HIGH_FIRST, ELK_WORDS_LOW_FIRST };
static const elk_byte_order_t BYTE_ORDERS[] = { ELK_BYTES_BIG, ELK_BYTES_LITTLE };

/* The four layouts of 0x0A0B0C0D (the table at elk_point_t) and of float 1.0 (0x3F800000). */
static const struct {
	const char*		name;
	elk_word_order_t	word;
	elk_byte_order_t	byte;
	uint16_t		bits[2];
	uint16_t		one[2];
} LAYOUTS[] = {
	{ "ABCD", ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG,    { 0x0A0B, 0x0C0D }, { 0x3F80, 0x0000 } },
	{ "CDAB", ELK_WORDS_LOW_FIRST,  ELK_BYTES_BIG,    { 0x0C0D, 0x0A0B }, { 0x0000, 0x3F80 } },
	{ "BADC", ELK_WORDS_HIGH_FIRST, ELK_BYTES_LITTLE, { 0x0B0A, 0x0D0C }, { 0x803F, 0x0000 } },
	{ "DCBA", ELK_WORDS_LOW_FIRST,  ELK_BYTES_LITTLE, { 0x0D0C, 0x0B0A }, { 0x0000, 0x803F } },
};

TEST(ValueHelpersMatchTheFourFloatAndInt32Layouts)
{
	for (size_t i = 0; i < sizeof(LAYOUTS) / sizeof(LAYOUTS[0]); i++)
	{
		double		got = 0;
		uint16_t	regs[4] = { 0 };
		size_t		count = 0;

		ASSERT_EQ(elk_registers_to_value(LAYOUTS[i].bits, ELK_TYPE_U32, LAYOUTS[i].word, LAYOUTS[i].byte, &got),
			  ELK_OK);
		ASSERT_EQ(got, (double)0x0A0B0C0Du);
		ASSERT_EQ(elk_registers_to_value(LAYOUTS[i].one, ELK_TYPE_F32, LAYOUTS[i].word, LAYOUTS[i].byte, &got),
			  ELK_OK);
		ASSERT_EQ(got, 1.0);

		ASSERT_EQ(elk_value_to_registers((double)0x0A0B0C0Du, ELK_TYPE_U32, LAYOUTS[i].word, LAYOUTS[i].byte, regs, &count), ELK_OK);
		ASSERT_EQ(count == 2 && regs[0] == LAYOUTS[i].bits[0] && regs[1] == LAYOUTS[i].bits[1]);
		ASSERT_EQ(elk_value_to_registers(1.0, ELK_TYPE_F32, LAYOUTS[i].word, LAYOUTS[i].byte, regs, &count), ELK_OK);
		ASSERT_EQ(count == 2 && regs[0] == LAYOUTS[i].one[0] && regs[1] == LAYOUTS[i].one[1]);
	}
}

TEST(ValueHelpersKnownVectorsAndRoundTripsForEveryTypeAndOrder)
{
	static const struct {
		elk_value_type_t	type;
		double			value;
		size_t			width;
	} cases[] = {
		{ ELK_TYPE_U16, 65535.0, 1 },
		{ ELK_TYPE_U16, 0x1234, 1 },
		{ ELK_TYPE_S16, -2.0, 1 },
		{ ELK_TYPE_U32, 4000000000.0, 2 },
		{ ELK_TYPE_S32, -123456.0, 2 },
		{ ELK_TYPE_F32, 123456.0, 2 },
		{ ELK_TYPE_F32, -0.5, 2 },
		{ ELK_TYPE_U64, 9007199254740992.0, 4 },
		{ ELK_TYPE_S64, -9007199254740992.0, 4 },
		{ ELK_TYPE_F64, 3.141592653589793, 4 },
		{ ELK_TYPE_F64, -1e300, 4 },
	};

	for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
	{
		for (size_t w = 0; w < 2; w++)
		{
			for (size_t b = 0; b < 2; b++)
			{
				uint16_t	regs[4] = { 0 };
				size_t		count = 0;
				double		back = 0;

				ASSERT_EQ(elk_value_to_registers(cases[c].value, cases[c].type, WORD_ORDERS[w], BYTE_ORDERS[b], regs, &count),
					  ELK_OK);
				ASSERT_EQ(count, cases[c].width);
				ASSERT_EQ(elk_registers_to_value(regs, cases[c].type, WORD_ORDERS[w], BYTE_ORDERS[b], &back),
					  ELK_OK);
				ASSERT_EQ(back, cases[c].value);
			}
		}
	}

	/* 123456.0f is 0x47F12000; a double carries 64 bits in four registers. */
	{
		uint16_t	regs[4];
		double		v;

		elk_value_to_registers(123456.0, ELK_TYPE_F32, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, regs, NULL);
		ASSERT_EQ(regs[0] == 0x47F1 && regs[1] == 0x2000);
		elk_value_to_registers(1.0, ELK_TYPE_F64, ELK_WORDS_LOW_FIRST, ELK_BYTES_BIG, regs, NULL);
		ASSERT_EQ(regs[0] == 0x0000 && regs[1] == 0x0000 && regs[2] == 0x0000 && regs[3] == 0x3FF0);
		elk_value_to_registers(-2.0, ELK_TYPE_S16, ELK_WORDS_HIGH_FIRST, ELK_BYTES_LITTLE, regs, NULL);
		ASSERT_EQ(regs[0], 0xFEFF);
		elk_registers_to_value(regs, ELK_TYPE_S16, ELK_WORDS_LOW_FIRST, ELK_BYTES_LITTLE, &v);
		ASSERT_EQ(v, -2.0);
	}
}

TEST(ValueHelpersClampRoundAndKeepNonFiniteFloats)
{
	uint16_t	regs[4];
	double		v;

	elk_value_to_registers(70000.0, ELK_TYPE_U16, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, regs, NULL);
	ASSERT_EQ(regs[0], 0xFFFF);
	elk_value_to_registers(2.6, ELK_TYPE_U16, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, regs, NULL);
	ASSERT_EQ(regs[0], 3);
	elk_value_to_registers(NAN, ELK_TYPE_S32, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, regs, NULL);
	ASSERT_EQ(regs[0] == 0 && regs[1] == 0);
	elk_value_to_registers(INFINITY, ELK_TYPE_F32, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, regs, NULL);
	elk_registers_to_value(regs, ELK_TYPE_F32, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, &v);
	ASSERT_EQ(isinf(v) && v > 0);
	elk_value_to_registers(NAN, ELK_TYPE_F64, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, regs, NULL);
	elk_registers_to_value(regs, ELK_TYPE_F64, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, &v);
	ASSERT_EQ(isnan(v));
}

TEST(ValueHelpersKeepSixtyFourBitIntegersExact)
{
	static const uint64_t values[] = { 0x0123456789ABCDEFull, 0xFFFFFFFFFFFFFFFFull, 9007199254740993ull };

	for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++)
	{
		for (size_t w = 0; w < 2; w++)
		{
			for (size_t b = 0; b < 2; b++)
			{
				uint16_t	regs[4];
				uint64_t	back = 0;

				ASSERT_EQ(elk_u64_to_registers(values[i], WORD_ORDERS[w], BYTE_ORDERS[b], regs),
					  ELK_OK);
				ASSERT_EQ(elk_registers_to_u64(regs, WORD_ORDERS[w], BYTE_ORDERS[b], &back),
					  ELK_OK);
				ASSERT_EQ(back, values[i]);
			}
		}
	}
	{
		uint16_t	regs[4];

		elk_u64_to_registers(0x0123456789ABCDEFull, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, regs);
		ASSERT_EQ(regs[0] == 0x0123 && regs[1] == 0x4567 && regs[2] == 0x89AB && regs[3] == 0xCDEF);
		elk_u64_to_registers(0x0123456789ABCDEFull, ELK_WORDS_LOW_FIRST, ELK_BYTES_LITTLE, regs);
		ASSERT_EQ(regs[0] == 0xEFCD && regs[1] == 0xAB89 && regs[2] == 0x6745 && regs[3] == 0x2301);
		elk_u64_to_registers((uint64_t)(int64_t)-1, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, regs);
		ASSERT_EQ((int64_t)(((uint64_t)regs[0] << 48) | ((uint64_t)regs[1] << 32) | ((uint64_t)regs[2] << 16) | regs[3]), -1);
	}
}

TEST(ValueHelpersEncodeAndDecodeText)
{
	uint16_t	regs[4];
	char		text[16];

	ASSERT_EQ(elk_text_to_registers("AB", 3, ELK_BYTES_BIG, regs), ELK_OK);
	ASSERT_EQ(regs[0] == 0x4142 && regs[1] == 0 && regs[2] == 0);
	ASSERT_EQ(elk_registers_to_text(regs, 3, ELK_BYTES_BIG, text, sizeof(text)),
		  ELK_OK);
	ASSERT_EQ(text, "AB");

	ASSERT_EQ(elk_text_to_registers("pump1", 3, ELK_BYTES_LITTLE, regs), ELK_OK);
	ASSERT_EQ(regs[0] == 0x7570 && regs[1] == 0x706D && regs[2] == 0x0031);
	ASSERT_EQ(elk_registers_to_text(regs, 3, ELK_BYTES_LITTLE, text, sizeof(text)),
		  ELK_OK);
	ASSERT_EQ(text, "pump1");

	/* A buffer that is too small gets the start of the text and NOMEM. */
	ASSERT_EQ(elk_registers_to_text(regs, 3, ELK_BYTES_LITTLE, text, 4),
		  ELK_ERR_NOMEM);
	ASSERT_EQ(text, "pum");

	/* Six bytes fill three registers exactly; one more does not fit. */
	ASSERT_EQ(elk_text_to_registers("abcdef", 3, ELK_BYTES_BIG, regs), ELK_OK);
	ASSERT_EQ(elk_registers_to_text(regs, 3, ELK_BYTES_BIG, text, sizeof(text)),
		  ELK_OK);
	ASSERT_EQ(text, "abcdef");
	ASSERT_EQ(elk_text_to_registers("abcdefg", 3, ELK_BYTES_BIG, regs),
		  ELK_ERR_INVALID);
}

TEST(ValueHelpersRejectBadArguments)
{
	uint16_t	regs[4] = { 0 };
	double		v;
	uint64_t	u;
	char		text[8];

	ASSERT_EQ(elk_registers_to_value(NULL, ELK_TYPE_U16, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, &v),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_registers_to_value(regs, ELK_TYPE_U16, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, NULL),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_registers_to_value(regs, ELK_TYPE_BOOL, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, &v),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_registers_to_value(regs, ELK_TYPE_STRING, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, &v),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_registers_to_value(regs, (elk_value_type_t)99, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, &v),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_registers_to_value(regs, ELK_TYPE_U32, (elk_word_order_t)2, ELK_BYTES_BIG, &v),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_registers_to_value(regs, ELK_TYPE_U32, ELK_WORDS_LOW_FIRST, (elk_byte_order_t)2, &v),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_value_to_registers(1, ELK_TYPE_U16, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, NULL, NULL),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_value_to_registers(1, ELK_TYPE_BOOL, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, regs, NULL),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_registers_to_u64(NULL, ELK_WORDS_HIGH_FIRST, ELK_BYTES_BIG, &u),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_u64_to_registers(1, (elk_word_order_t)7, ELK_BYTES_BIG, regs),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_registers_to_text(regs, 2, ELK_BYTES_BIG, text, 0), ELK_ERR_INVALID);
	ASSERT_EQ(elk_registers_to_text(regs, 124, ELK_BYTES_BIG, text, sizeof(text)),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_text_to_registers("x", 0, ELK_BYTES_BIG, regs), ELK_ERR_INVALID);
	ASSERT_EQ(elk_text_to_registers(NULL, 1, ELK_BYTES_BIG, regs), ELK_ERR_INVALID);
}
