/**
 * @file
 * @brief The monotonic clock the rest of elk reads: the platform's, or a test's.
 */
#include "os/os_time.h"
#include <stdatomic.h>

/** @brief The faked reading in microseconds; 0 = the real clock. */
static _Atomic u64	fake_us;

u64
os_now_us(void)
{
	u64 fake = atomic_load_explicit(&fake_us, memory_order_relaxed);

	return fake ? fake : os_real_now_us();
}

u64
os_now_ms(void)
{
	return os_now_us() / 1000;
}

void
os_sleep_us(u32 us)
{
	if (atomic_load_explicit(&fake_us, memory_order_relaxed))
		os_clock_advance_us(us);
	else
		os_real_sleep_us(us);
}

void
os_clock_fake(void)
{
	atomic_store(&fake_us, os_real_now_us());
}

void
os_clock_advance_us(u64 us)
{
	atomic_fetch_add(&fake_us, us);
}

void
os_clock_real(void)
{
	atomic_store(&fake_us, 0);
}
