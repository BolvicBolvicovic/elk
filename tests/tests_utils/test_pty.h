/** @file
 *  @brief Test-only: the header that declares openpty() on this POSIX platform.
 */
#ifndef TESTS_TESTS_UTILS_TEST_PTY_H
#define TESTS_TESTS_UTILS_TEST_PTY_H

#if defined(__linux__)
#include <pty.h>
#elif defined(__FreeBSD__) || defined(__DragonFly__)
#include <sys/types.h>
#include <libutil.h>
#else
#include <util.h>
#endif

#endif
