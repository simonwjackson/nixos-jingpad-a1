/* LD_PRELOAD: give a display device an end to its memory.
 *
 * The JingPad's display takes buffers from one region of 64 MiB, a virtual
 * display from all of the machine's memory. With this, one process gets
 * ENOMEM for the dumb buffer that would take it above LIMIT_DUMB_MIB.
 */
#define _GNU_SOURCE
#include <drm.h>
#include <drm_mode.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
	int fd;
	__u32 handle;
	__u64 size;
} buffers[256];

static __u64 change(int fd, __u32 handle, __u64 size)
{
	__u64 total = 0;

	for (size_t i = 0; i < sizeof(buffers) / sizeof(buffers[0]); i++) {
		if (!size && buffers[i].size && buffers[i].fd == fd && buffers[i].handle == handle)
			buffers[i].size = 0;
		if (size && handle && !buffers[i].size) {
			buffers[i].fd = fd;
			buffers[i].handle = handle;
			buffers[i].size = size;
			size = 0;
			handle = 0;
		}
		total += buffers[i].size;
	}
	return total;
}

int ioctl(int fd, unsigned long request, ...)
{
	static int (*next)(int, unsigned long, void *);
	const char *limit = getenv("LIMIT_DUMB_MIB");
	va_list arguments;
	void *data;
	int result;

	va_start(arguments, request);
	data = va_arg(arguments, void *);
	va_end(arguments);
	if (!next)
		next = (int (*)(int, unsigned long, void *))dlsym(RTLD_NEXT, "ioctl");
	if (!limit || (request != DRM_IOCTL_MODE_CREATE_DUMB && request != DRM_IOCTL_MODE_DESTROY_DUMB &&
		       request != DRM_IOCTL_GEM_CLOSE))
		return next(fd, request, data);
	pthread_mutex_lock(&lock);
	if (request == DRM_IOCTL_MODE_CREATE_DUMB) {
		struct drm_mode_create_dumb *create = data;
		__u64 size = (__u64)create->width * create->height * create->bpp / 8;

		if (change(fd, 0, 0) + size > strtoull(limit, NULL, 0) << 20) {
			pthread_mutex_unlock(&lock);
			errno = ENOMEM;
			return -1;
		}
		result = next(fd, request, data);
		if (!result)
			change(fd, create->handle, create->size);
	} else {
		result = next(fd, request, data);
		if (!result)
			change(fd, request == DRM_IOCTL_GEM_CLOSE ? ((struct drm_gem_close *)data)->handle :
								    ((struct drm_mode_destroy_dumb *)data)->handle,
			       0);
	}
	pthread_mutex_unlock(&lock);
	return result;
}
