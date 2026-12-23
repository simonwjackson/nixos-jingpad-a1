/* The few system calls that the stand-ins need. They are loaded by Android's
 * linker without any libc, like ../../../pkgs/gpu/ion/ion.c.
 */
#include <stddef.h>

static inline long call3(long number, long a, long b, long c)
{
	register long x8 __asm__("x8") = number;
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;

	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory", "cc");
	return x0;
}

enum { SYS_eventfd2 = 19, SYS_ftruncate = 46, SYS_close = 57, SYS_memfd_create = 279 };
