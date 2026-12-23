/* A GBM backend for display controllers that only have KMS dumb buffers.
 *
 * libgbm looks for a backend by the name of the kernel driver: for the
 * JingPad's display that is sprd_gbm.so. Without one it falls back to Mesa,
 * which has no driver for this display and would start its software renderer
 * to allocate memory. This backend asks the kernel for dumb buffers and hands
 * them out as linear, single-plane buffer objects. The GPU then draws into
 * them through their dma-buf.
 *
 * It allocates and exports. It does not draw, so it has no gbm_surface.
 *
 * GBM_DUMB_LOG=1 writes a line to stderr when a buffer comes or goes, with the
 * memory in use after it.
 */
#include <drm_fourcc.h>
#include <drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xf86drm.h>

#include "gbm_backend_abi.h"

#define USAGE_SUPPORTED                                                        \
	(GBM_BO_USE_SCANOUT | GBM_BO_USE_CURSOR | GBM_BO_USE_RENDERING |       \
	 GBM_BO_USE_WRITE | GBM_BO_USE_LINEAR)

/* GEM handles are per open file and the kernel does not count them: importing
 * one buffer twice gives one handle, and one close ends both. So count here.
 */
struct handle_ref {
	struct handle_ref *next;
	uint32_t handle;
	unsigned int refs;
};

struct dumb_device {
	struct gbm_device base;
	pthread_mutex_t lock;
	struct handle_ref *handles;
	bool log;
	/* Of the buffers that this device allocated, not of imports. */
	unsigned int live;
	uint64_t live_bytes;
};

struct dumb_bo {
	struct gbm_bo base;
	uint32_t offset;
	uint64_t size;
	bool allocated;
};

struct dumb_map {
	void *start;
	size_t length;
};

static const struct gbm_core *core;

static struct dumb_device *dumb_device(struct gbm_device *gbm)
{
	return (struct dumb_device *)gbm;
}

static struct dumb_bo *dumb_bo(struct gbm_bo *bo)
{
	return (struct dumb_bo *)bo;
}

/* Bits per pixel, 0 for a format this backend does not give out. The kernel
 * decides later whether a plane can show the format (ADDFB2).
 */
static uint32_t format_bpp(uint32_t format)
{
	switch (core->v0.format_canonicalize(format)) {
	case DRM_FORMAT_XRGB8888:
	case DRM_FORMAT_ARGB8888:
	case DRM_FORMAT_XBGR8888:
	case DRM_FORMAT_ABGR8888:
	case DRM_FORMAT_XRGB2101010:
	case DRM_FORMAT_ARGB2101010:
	case DRM_FORMAT_XBGR2101010:
	case DRM_FORMAT_ABGR2101010:
		return 32;
	case DRM_FORMAT_RGB565:
		return 16;
	default:
		return 0;
	}
}

static int is_format_supported(struct gbm_device *gbm, uint32_t format, uint32_t usage)
{
	(void)gbm;
	return format_bpp(format) && !(usage & ~USAGE_SUPPORTED);
}

static int modifier_planes(struct gbm_device *gbm, uint32_t format, uint64_t modifier)
{
	(void)gbm;
	if (format_bpp(format) && modifier == DRM_FORMAT_MOD_LINEAR)
		return 1;
	errno = EINVAL;
	return -1;
}

static bool handle_get(struct dumb_device *dev, uint32_t handle)
{
	struct handle_ref *ref;

	for (ref = dev->handles; ref; ref = ref->next)
		if (ref->handle == handle)
			break;
	if (!ref) {
		ref = calloc(1, sizeof(*ref));
		if (!ref)
			return false;
		ref->handle = handle;
		ref->next = dev->handles;
		dev->handles = ref;
	}
	ref->refs++;
	return true;
}

static void handle_put(struct dumb_device *dev, uint32_t handle)
{
	struct handle_ref **link = &dev->handles;

	while (*link && (*link)->handle != handle)
		link = &(*link)->next;
	if (*link) {
		struct handle_ref *ref = *link;

		if (--ref->refs)
			return;
		*link = ref->next;
		free(ref);
	}
	drmCloseBufferHandle(dev->base.v0.fd, handle);
}

/* Takes over the caller's reference to the handle; drops it on failure. */
static struct gbm_bo *new_bo(struct dumb_device *dev, uint32_t handle, uint32_t width,
			     uint32_t height, uint32_t format, uint32_t stride, uint32_t offset,
			     uint64_t size)
{
	struct dumb_bo *bo = calloc(1, sizeof(*bo));
	bool counted = bo && handle_get(dev, handle);

	if (!counted) {
		free(bo);
		drmCloseBufferHandle(dev->base.v0.fd, handle);
		errno = ENOMEM;
		return NULL;
	}
	bo->offset = offset;
	bo->size = size;
	bo->base.gbm = &dev->base;
	bo->base.v0 = (struct gbm_bo_v0){
		.width = width,
		.height = height,
		.stride = stride,
		.format = core->v0.format_canonicalize(format),
		.handle.u32 = handle,
	};
	return &bo->base;
}

/* With the device's lock held. */
static void account(struct dumb_device *dev, const struct gbm_bo *bo, int change)
{
	uint64_t size = ((const struct dumb_bo *)bo)->size;

	dev->live += change;
	dev->live_bytes += change > 0 ? size : -size;
	if (dev->log)
		fprintf(stderr, "gbm-dumb: %s %ux%u %.4s stride %u handle %u, now %u buffers %.1f MiB\n",
			change > 0 ? "new" : "end", bo->v0.width, bo->v0.height,
			(const char *)&bo->v0.format, bo->v0.stride, bo->v0.handle.u32, dev->live,
			dev->live_bytes / 1048576.0);
}

static bool linear_allowed(const uint64_t *modifiers, unsigned int count)
{
	if (!count)
		return true;
	for (unsigned int i = 0; i < count; i++)
		if (modifiers[i] == DRM_FORMAT_MOD_LINEAR || modifiers[i] == DRM_FORMAT_MOD_INVALID)
			return true;
	return false;
}

static struct gbm_bo *bo_create(struct gbm_device *gbm, uint32_t width, uint32_t height,
				uint32_t format, uint32_t usage, const uint64_t *modifiers,
				const unsigned int count)
{
	struct dumb_device *dev = dumb_device(gbm);
	struct drm_mode_create_dumb create = {
		.width = width,
		.height = height,
		.bpp = format_bpp(format),
	};
	struct gbm_bo *bo;

	if (!width || !height || !is_format_supported(gbm, format, usage) ||
	    !linear_allowed(modifiers, count)) {
		errno = EINVAL;
		return NULL;
	}
	if (drmIoctl(gbm->v0.fd, DRM_IOCTL_MODE_CREATE_DUMB, &create)) {
		int error = errno;

		/* On the JingPad this is the end of the 64 MiB scanout memory. */
		fprintf(stderr, "gbm-dumb: no %ux%u %.4s buffer beside %u with %.1f MiB: %s\n",
			width, height, (const char *)&format, dev->live,
			dev->live_bytes / 1048576.0, strerror(error));
		errno = error;
		return NULL;
	}
	pthread_mutex_lock(&dev->lock);
	bo = new_bo(dev, create.handle, width, height, format, create.pitch, 0, create.size);
	if (bo) {
		dumb_bo(bo)->allocated = true;
		account(dev, bo, 1);
	}
	pthread_mutex_unlock(&dev->lock);
	return bo;
}

static struct gbm_bo *import_fd(struct dumb_device *dev, int fd, uint32_t width, uint32_t height,
				uint32_t format, uint32_t stride, uint32_t offset)
{
	uint32_t bpp = format_bpp(format), handle;
	off_t size = lseek(fd, 0, SEEK_END);
	struct gbm_bo *bo;

	if (!bpp || !width || !height || stride < (uint64_t)width * bpp / 8 || size < 0 ||
	    (uint64_t)stride * height + offset > (uint64_t)size) {
		errno = EINVAL;
		return NULL;
	}
	/* Fails with EIO for memory that is not contiguous: this display cannot
	 * show such a buffer, and the caller then composes it with the GPU.
	 */
	pthread_mutex_lock(&dev->lock);
	bo = drmPrimeFDToHandle(dev->base.v0.fd, fd, &handle) ?
		     NULL :
		     new_bo(dev, handle, width, height, format, stride, offset, size);
	pthread_mutex_unlock(&dev->lock);
	return bo;
}

static struct gbm_bo *bo_import(struct gbm_device *gbm, uint32_t type, void *buffer, uint32_t usage)
{
	struct dumb_device *dev = dumb_device(gbm);

	if (usage & ~USAGE_SUPPORTED) {
		errno = EINVAL;
		return NULL;
	}
	if (type == GBM_BO_IMPORT_FD) {
		const struct gbm_import_fd_data *data = buffer;

		return import_fd(dev, data->fd, data->width, data->height, data->format,
				 data->stride, 0);
	}
	if (type == GBM_BO_IMPORT_FD_MODIFIER) {
		const struct gbm_import_fd_modifier_data *data = buffer;

		if (data->num_fds == 1 && data->strides[0] > 0 && data->offsets[0] >= 0 &&
		    (data->modifier == DRM_FORMAT_MOD_LINEAR ||
		     data->modifier == DRM_FORMAT_MOD_INVALID))
			return import_fd(dev, data->fds[0], data->width, data->height, data->format,
					 data->strides[0], data->offsets[0]);
	}
	errno = EINVAL;
	return NULL;
}

static void *bo_map(struct gbm_bo *bo, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
		    uint32_t flags, uint32_t *stride, void **map_data)
{
	struct drm_mode_map_dumb request = { .handle = bo->v0.handle.u32 };
	struct dumb_map *map;
	int prot = (flags & GBM_BO_TRANSFER_WRITE) ? PROT_READ | PROT_WRITE : PROT_READ;

	if (x > bo->v0.width || width > bo->v0.width - x || y > bo->v0.height ||
	    height > bo->v0.height - y) {
		errno = EINVAL;
		return NULL;
	}
	if (drmIoctl(bo->gbm->v0.fd, DRM_IOCTL_MODE_MAP_DUMB, &request))
		return NULL;
	map = calloc(1, sizeof(*map));
	if (!map)
		return NULL;
	map->length = dumb_bo(bo)->size;
	map->start = mmap(NULL, map->length, prot, MAP_SHARED, bo->gbm->v0.fd,
			  (off_t)request.offset);
	if (map->start == MAP_FAILED) {
		free(map);
		return NULL;
	}
	*map_data = map;
	*stride = bo->v0.stride;
	return (char *)map->start + dumb_bo(bo)->offset + (size_t)y * bo->v0.stride +
	       (size_t)x * format_bpp(bo->v0.format) / 8;
}

static void bo_unmap(struct gbm_bo *bo, void *map_data)
{
	struct dumb_map *map = map_data;

	(void)bo;
	munmap(map->start, map->length);
	free(map);
}

static int bo_write(struct gbm_bo *bo, const void *data, size_t count)
{
	uint32_t stride;
	void *map_data, *pixels;

	if (count > (size_t)bo->v0.stride * bo->v0.height) {
		errno = EINVAL;
		return -1;
	}
	pixels = bo_map(bo, 0, 0, bo->v0.width, bo->v0.height, GBM_BO_TRANSFER_WRITE, &stride,
			&map_data);
	if (!pixels)
		return -1;
	memcpy(pixels, data, count);
	bo_unmap(bo, map_data);
	return 0;
}

static int bo_get_fd(struct gbm_bo *bo)
{
	int fd;

	if (drmPrimeHandleToFD(bo->gbm->v0.fd, bo->v0.handle.u32, DRM_CLOEXEC | DRM_RDWR, &fd))
		return -1;
	return fd;
}

static int bo_get_planes(struct gbm_bo *bo)
{
	(void)bo;
	return 1;
}

static union gbm_bo_handle bo_get_handle(struct gbm_bo *bo, int plane)
{
	if (!plane)
		return bo->v0.handle;
	errno = EINVAL;
	return (union gbm_bo_handle){ .s32 = -1 };
}

static int bo_get_plane_fd(struct gbm_bo *bo, int plane)
{
	if (!plane)
		return bo_get_fd(bo);
	errno = EINVAL;
	return -1;
}

static uint32_t bo_get_stride(struct gbm_bo *bo, int plane)
{
	return plane ? 0 : bo->v0.stride;
}

static uint32_t bo_get_offset(struct gbm_bo *bo, int plane)
{
	return plane ? 0 : dumb_bo(bo)->offset;
}

static uint64_t bo_get_modifier(struct gbm_bo *bo)
{
	(void)bo;
	return DRM_FORMAT_MOD_LINEAR;
}

static void bo_destroy(struct gbm_bo *bo)
{
	struct dumb_device *dev = dumb_device(bo->gbm);

	pthread_mutex_lock(&dev->lock);
	if (dumb_bo(bo)->allocated)
		account(dev, bo, -1);
	handle_put(dev, bo->v0.handle.u32);
	pthread_mutex_unlock(&dev->lock);
	free(bo);
}

static struct gbm_surface *surface_create(struct gbm_device *gbm, uint32_t width, uint32_t height,
					  uint32_t format, uint32_t flags,
					  const uint64_t *modifiers, const unsigned int count)
{
	(void)gbm, (void)width, (void)height, (void)format, (void)flags;
	(void)modifiers, (void)count;
	errno = ENOSYS;
	return NULL;
}

static void device_destroy(struct gbm_device *gbm)
{
	struct dumb_device *dev = dumb_device(gbm);

	while (dev->handles) {
		struct handle_ref *ref = dev->handles;

		dev->handles = ref->next;
		free(ref);
	}
	pthread_mutex_destroy(&dev->lock);
	free(dev);
}

static struct gbm_device *device_create(int fd, uint32_t version)
{
	const char *log = getenv("GBM_DUMB_LOG");
	uint64_t dumb = 0, prime = 0;
	struct dumb_device *dev;

	if (drmGetCap(fd, DRM_CAP_DUMB_BUFFER, &dumb) || !dumb ||
	    drmGetCap(fd, DRM_CAP_PRIME, &prime) || !(prime & DRM_PRIME_CAP_EXPORT)) {
		errno = ENOSYS;
		return NULL;
	}
	dev = calloc(1, sizeof(*dev));
	if (!dev)
		return NULL;
	pthread_mutex_init(&dev->lock, NULL);
	dev->log = log && !strcmp(log, "1");
	dev->base.v0 = (struct gbm_device_v0){
		.backend_version = version,
		.fd = fd,
		.name = "dumb",
		.destroy = device_destroy,
		.is_format_supported = is_format_supported,
		.get_format_modifier_plane_count = modifier_planes,
		.bo_create = bo_create,
		.bo_import = bo_import,
		.bo_map = bo_map,
		.bo_unmap = bo_unmap,
		.bo_write = bo_write,
		.bo_get_fd = bo_get_fd,
		.bo_get_planes = bo_get_planes,
		.bo_get_handle = bo_get_handle,
		.bo_get_plane_fd = bo_get_plane_fd,
		.bo_get_stride = bo_get_stride,
		.bo_get_offset = bo_get_offset,
		.bo_get_modifier = bo_get_modifier,
		.bo_destroy = bo_destroy,
		.surface_create = surface_create,
	};
	return &dev->base;
}

__attribute__((visibility("default"))) const struct gbm_backend *
GBM_GET_BACKEND_PROC(const struct gbm_core *gbm_core)
{
	static const struct gbm_backend backend = {
		.v0 = {
			.backend_version = GBM_BACKEND_ABI_VERSION,
			.backend_name = "dumb",
			.create_device = device_create,
		},
	};

	core = gbm_core;
	return &backend;
}
