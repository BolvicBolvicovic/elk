/*
 * Force-included on macOS builds (HOST_CFLAGS in the Makefile). vlib/arena.h asks mmap() for
 * explicit huge pages with the Linux-only MAP_HUGETLB; without it the arena takes the normal-page
 * path, which is what a failed huge-page request falls back to anyway. vlib is not ours to change.
 */
#ifndef TOOLS_COMPAT_DARWIN_PRELUDE_H
#define TOOLS_COMPAT_DARWIN_PRELUDE_H

#include <sys/mman.h>

#ifndef MAP_HUGETLB
#define MAP_HUGETLB 0
#endif

#endif
