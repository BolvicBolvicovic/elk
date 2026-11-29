/** @file
 *  @brief vtest ASSERT that names the current table case when it fails.
 *  Include after vtest.h, set test_case before each case and reset it to 0 after the loop.
 */
#ifndef TESTS_TESTS_UTILS_TEST_CASE_H
#define TESTS_TESTS_UTILS_TEST_CASE_H

#include "vtest.h"

static const char* test_case;

#undef ASSERT
#define ASSERT(eq)                                                      \
	do                                                              \
	{                                                               \
		if (!(eq))                                              \
		{                                                       \
			if (test_case)                                  \
				vtest_fail_msg(__LINE__, #eq, "case: %s", test_case); \
			vtest_fail(__LINE__, #eq);                      \
		}                                                       \
	} while (0)

#endif
