/* libion.so for the vendor's gralloc on mainline Linux.
 *
 * gralloc.ud710.so takes its memory from ION, which mainline Linux dropped in
 * 5.11. It uses three functions of Android's libion: ion_open, ion_alloc_fd
 * and ion_close. This library gives them on the dma-buf heaps.
 *
 * Android's (bionic) linker loads it inside a glibc process, so it has no
 * libc at all: raw arm64 system calls. A failure is a negative errno, as in
 * Android 10's libion; errno itself is not set.
 *
 * Heaps. gralloc asks for these ION heaps: 0x1 SYSTEM, 0x2 MM, 0x4 OVERLAY,
 * 0x8 FB, 0x10 CAM; with flags 0, or 3 (cached, the caller keeps the caches
 * right) when the CPU reads or writes the buffer. The system heap serves
 * all of them: the GPU maps a buffer page by page and does not need one
 * piece. FB is the exception: the display does need one piece, in its own
 * memory. When the kernel has that memory as a heap, FB comes from there.
 * Denial does not need that path; its scanout buffers are dumb buffers
 * (../gbm-dumb).
 */
#include <stddef.h>
#include <stdint.h>

#define API __attribute__((visibility("default")))

enum {
	SYS_ioctl = 29,
	SYS_openat = 56,
	SYS_close = 57,
};
#define AT_FDCWD (-100)
#define O_RDONLY 00
#define O_RDWR 02
#define O_CLOEXEC 02000000
#define ENOENT 2
#define ENODEV 19
#define EINVAL 22

/* The masks and flags that the vendor's gralloc uses (see above). */
#define ION_HEAP_MASKS_KNOWN 0x1fu          /* SYSTEM MM OVERLAY FB CAM */
#define ION_HEAP_MASK_FB 0x8u
/* The heap has the name of the device tree's reserved-memory node. */
#define SCANOUT_HEAP "/dev/dma_heap/scanout@fb200000"
#define ION_FLAG_CACHED 1u
#define ION_FLAG_CACHED_NEEDS_SYNC 2u
#define ION_FLAG_NO_CLEAR (1u << 16)        /* the system heap always zeroes */
#define ION_FLAGS_KNOWN (ION_FLAG_CACHED | ION_FLAG_CACHED_NEEDS_SYNC | ION_FLAG_NO_CLEAR)

/* include/uapi/linux/dma-heap.h */
struct dma_heap_allocation_data {
	uint64_t len;
	uint32_t fd;
	uint32_t fd_flags;
	uint64_t heap_flags;
};
_Static_assert(sizeof(struct dma_heap_allocation_data) == 24, "uapi layout");
/* _IOWR('H', 0x0, struct dma_heap_allocation_data) */
#define DMA_HEAP_IOCTL_ALLOC 0xc0184800ul

static long syscall4(long n, long a, long b, long c, long d)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	register long x3 __asm__("x3") = d;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory", "cc");
	return x0;
}

/* The heap device. The caller keeps the fd as its "ION client". */
API int ion_open(void)
{
	return (int)syscall4(SYS_openat, AT_FDCWD, (long)"/dev/dma_heap/system",
			     O_RDONLY | O_CLOEXEC, 0);
}

API int ion_close(int fd)
{
	return (int)syscall4(SYS_close, fd, 0, 0, 0);
}

API int ion_alloc_fd(int fd, size_t len, size_t align, unsigned int heap_mask,
		     unsigned int flags, int *handle_fd)
{
	struct dma_heap_allocation_data data;
	long ret;

	if (!handle_fd || !len)
		return -EINVAL;
	/* The system heap gives page-aligned buffers and nothing more. */
	if (align > 4096 || (align & (align - 1)))
		return -EINVAL;
	/* ION: no heap in the mask. Unknown mask bits or flags: refuse
	 * rather than hand out memory with the wrong properties. */
	if (!(heap_mask & ION_HEAP_MASKS_KNOWN) || (heap_mask & ~ION_HEAP_MASKS_KNOWN))
		return -ENODEV;
	if (flags & ~ION_FLAGS_KNOWN)
		return -EINVAL;
	data.len = len;
	data.fd = 0;
	data.fd_flags = O_RDWR | O_CLOEXEC;
	data.heap_flags = 0;
	if (heap_mask & ION_HEAP_MASK_FB) {
		long heap = syscall4(SYS_openat, AT_FDCWD, (long)SCANOUT_HEAP,
				     O_RDONLY | O_CLOEXEC, 0);

		if (heap >= 0) {
			ret = syscall4(SYS_ioctl, heap, (long)DMA_HEAP_IOCTL_ALLOC, (long)&data, 0);
			syscall4(SYS_close, heap, 0, 0, 0);
			if (ret < 0)
				return (int)ret;
			*handle_fd = (int)data.fd;
			return 0;
		}
		if (heap != -ENOENT)
			return (int)heap;
	}
	ret = syscall4(SYS_ioctl, fd, (long)DMA_HEAP_IOCTL_ALLOC, (long)&data, 0);
	if (ret < 0)
		return (int)ret;
	*handle_fd = (int)data.fd;
	return 0;
}
