/* Stand-in for Android's libhardware.so with a gralloc HAL in it: buffers are
 * memory files with 64-pixel rows, as the PowerVR one aligns them.
 */
#include <errno.h>
#include <stdint.h>
#include <system/window.h>
#include <hardware/gralloc.h>
#include "syscalls.h"

#define API __attribute__((visibility("default")))

static struct {
	native_handle_t base;
	int data[2];
} buffers[16];

static int alloc_buffer(struct alloc_device_t *device, int width, int height, int format, int usage,
			buffer_handle_t *handle, int *stride)
{
	int row = (width + 63) & ~63;

	(void)device;
	if (format == HAL_PIXEL_FORMAT_RGB_565 || !(usage & GRALLOC_USAGE_HW_RENDER))
		return -EINVAL;
	for (unsigned int i = 0; i < sizeof(buffers) / sizeof(buffers[0]); i++) {
		long fd;

		if (buffers[i].base.version)
			continue;
		fd = call3(SYS_memfd_create, (long)"gralloc", 1, 0);
		if (fd < 0)
			return (int)fd;
		call3(SYS_ftruncate, fd, (long)row * height * 4, 0);
		buffers[i].base.version = sizeof(native_handle_t);
		buffers[i].base.numFds = 1;
		buffers[i].base.numInts = 1;
		buffers[i].data[0] = (int)fd;
		buffers[i].data[1] = usage;
		*handle = &buffers[i].base;
		*stride = row;
		return 0;
	}
	return -ENOMEM;
}

static int free_buffer(struct alloc_device_t *device, buffer_handle_t handle)
{
	native_handle_t *buffer = (native_handle_t *)handle;

	(void)device;
	call3(SYS_close, buffer->data[0], 0, 0);
	buffer->version = 0;
	return 0;
}

static int close_device(struct hw_device_t *device)
{
	(void)device;
	return 0;
}

static struct alloc_device_t allocator = {
	.common = { .tag = HARDWARE_DEVICE_TAG, .close = close_device },
	.alloc = alloc_buffer,
	.free = free_buffer,
};

static int open_device(const struct hw_module_t *module, const char *id, struct hw_device_t **device)
{
	(void)module, (void)id;
	*device = &allocator.common;
	return 0;
}

static struct hw_module_methods_t methods = { .open = open_device };
static struct gralloc_module_t gralloc = {
	.common = {
		.tag = HARDWARE_MODULE_TAG,
		.module_api_version = GRALLOC_MODULE_API_VERSION_0_1,
		.id = GRALLOC_HARDWARE_MODULE_ID,
		.methods = &methods,
	},
};

API int hw_get_module(const char *id, const struct hw_module_t **module)
{
	if (id[0] != 'g')
		return -ENOENT;
	*module = &gralloc.common;
	return 0;
}
