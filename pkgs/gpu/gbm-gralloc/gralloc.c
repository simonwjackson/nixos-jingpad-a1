/* A GBM backend on Android's gralloc, through libhybris.
 *
 * It serves the GPU's render node: the kernel driver "pvr" makes libgbm load
 * pvr_gbm.so. A compositor opens this device to say which GPU it wants to
 * draw with; libhybris' EGL knows it by its backend name, "gralloc", and
 * gives the vendor's EGL display for it. Buffers from here are textures and
 * render targets, linear and with one plane. What the panel shows comes from
 * the display's own device (../gbm-dumb).
 *
 * pvrsrvkm has no GEM handles for these buffers, so there is a dma-buf and
 * no handle: gbm_bo_get_handle() gives -1.
 */
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <unistd.h>

#include <cutils/native_handle.h>
#include <hardware/gralloc.h>

#include "gbm_backend_abi.h"

/* libhybris' gralloc.h needs the Android window headers. */
void hybris_gralloc_initialize(int framebuffer);
int hybris_gralloc_allocate(int width, int height, int format, int usage,
			    buffer_handle_t *handle, uint32_t *stride);
int hybris_gralloc_release(buffer_handle_t handle, int was_allocated);

/* A compositor asks for "to draw and to show" also where it only draws, such
 * as for a screenshot. A render node cannot show anything, so the second half
 * says nothing about this buffer: take it, as Mesa does on render nodes.
 */
#define USAGE_SUPPORTED (GBM_BO_USE_RENDERING | GBM_BO_USE_SCANOUT | GBM_BO_USE_LINEAR)

struct gralloc_bo {
	struct gbm_bo base;
	buffer_handle_t buffer; /* NULL for an import */
	int fd;
	uint32_t offset;
	uint64_t modifier;
};

static const struct gbm_core *core;

static struct gralloc_bo *gralloc_bo(struct gbm_bo *bo)
{
	return (struct gralloc_bo *)bo;
}

/* 0 for a format this backend does not give out. All have 4 bytes a pixel. */
static int android_format(uint32_t format)
{
	switch (core->v0.format_canonicalize(format)) {
	case DRM_FORMAT_XRGB8888:
	case DRM_FORMAT_ARGB8888:
		return HAL_PIXEL_FORMAT_BGRA_8888;
	case DRM_FORMAT_XBGR8888:
		return HAL_PIXEL_FORMAT_RGBX_8888;
	case DRM_FORMAT_ABGR8888:
		return HAL_PIXEL_FORMAT_RGBA_8888;
	default:
		return 0;
	}
}

static int is_format_supported(struct gbm_device *gbm, uint32_t format, uint32_t usage)
{
	(void)gbm;
	return android_format(format) && !(usage & ~USAGE_SUPPORTED);
}

static int modifier_planes(struct gbm_device *gbm, uint32_t format, uint64_t modifier)
{
	(void)gbm;
	if (android_format(format) && modifier == DRM_FORMAT_MOD_LINEAR)
		return 1;
	errno = EINVAL;
	return -1;
}

/* Copies the descriptor, so the caller keeps its own. */
static struct gbm_bo *new_bo(struct gbm_device *gbm, uint32_t width, uint32_t height,
			     uint32_t format, uint32_t stride, uint32_t offset, int fd,
			     uint64_t modifier)
{
	off_t size = lseek(fd, 0, SEEK_END);
	struct gralloc_bo *bo;

	if (!width || !height || width > INT_MAX / 4 || height > INT_MAX || stride < width * 4 ||
	    size < 0 || (uint64_t)stride * height + offset > (uint64_t)size) {
		errno = EINVAL;
		return NULL;
	}
	bo = calloc(1, sizeof(*bo));
	if (!bo)
		return NULL;
	bo->fd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
	if (bo->fd < 0) {
		free(bo);
		return NULL;
	}
	bo->offset = offset;
	bo->modifier = modifier;
	bo->base.gbm = gbm;
	bo->base.v0 = (struct gbm_bo_v0){
		.width = width,
		.height = height,
		.stride = stride,
		.format = core->v0.format_canonicalize(format),
		.handle.s32 = -1,
	};
	return &bo->base;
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
	buffer_handle_t buffer = NULL;
	uint32_t pixels = 0;
	struct gbm_bo *bo;
	int error;

	if (!width || !height || width > INT_MAX / 4 || height > INT_MAX ||
	    !is_format_supported(gbm, format, usage) || !linear_allowed(modifiers, count)) {
		errno = EINVAL;
		return NULL;
	}
	error = hybris_gralloc_allocate((int)width, (int)height, android_format(format),
					GRALLOC_USAGE_HW_TEXTURE | GRALLOC_USAGE_HW_RENDER |
						GRALLOC_USAGE_HW_COMPOSER,
					&buffer, &pixels);
	if (error || !buffer) {
		errno = error < 0 ? -error : ENOMEM;
		return NULL;
	}
	/* The first descriptor is the pixels, a second one the driver's notes. */
	bo = NULL;
	errno = EINVAL;
	if (buffer->numFds > 0 && pixels <= UINT32_MAX / 4)
		bo = new_bo(gbm, width, height, format, pixels * 4, 0, buffer->data[0],
			    DRM_FORMAT_MOD_LINEAR);
	if (!bo) {
		error = errno;
		hybris_gralloc_release(buffer, 1);
		errno = error;
		return NULL;
	}
	gralloc_bo(bo)->buffer = buffer;
	return bo;
}

static struct gbm_bo *bo_import(struct gbm_device *gbm, uint32_t type, void *data, uint32_t usage)
{
	if (type == GBM_BO_IMPORT_FD) {
		const struct gbm_import_fd_data *from = data;

		if (is_format_supported(gbm, from->format, usage))
			return new_bo(gbm, from->width, from->height, from->format, from->stride, 0,
				      from->fd, DRM_FORMAT_MOD_INVALID);
	} else if (type == GBM_BO_IMPORT_FD_MODIFIER) {
		const struct gbm_import_fd_modifier_data *from = data;

		if (from->num_fds == 1 && from->strides[0] > 0 && from->offsets[0] >= 0 &&
		    (from->modifier == DRM_FORMAT_MOD_LINEAR ||
		     from->modifier == DRM_FORMAT_MOD_INVALID) &&
		    is_format_supported(gbm, from->format, usage))
			return new_bo(gbm, from->width, from->height, from->format,
				      from->strides[0], from->offsets[0], from->fds[0],
				      from->modifier);
	}
	errno = EINVAL;
	return NULL;
}

static int bo_get_fd(struct gbm_bo *bo)
{
	return fcntl(gralloc_bo(bo)->fd, F_DUPFD_CLOEXEC, 0);
}

static int bo_get_plane_fd(struct gbm_bo *bo, int plane)
{
	if (!plane)
		return bo_get_fd(bo);
	errno = EINVAL;
	return -1;
}

static int bo_get_planes(struct gbm_bo *bo)
{
	(void)bo;
	return 1;
}

static union gbm_bo_handle bo_get_handle(struct gbm_bo *bo, int plane)
{
	(void)bo, (void)plane;
	errno = ENOSYS;
	return (union gbm_bo_handle){ .s32 = -1 };
}

static uint32_t bo_get_stride(struct gbm_bo *bo, int plane)
{
	return plane ? 0 : bo->v0.stride;
}

static uint32_t bo_get_offset(struct gbm_bo *bo, int plane)
{
	return plane ? 0 : gralloc_bo(bo)->offset;
}

static uint64_t bo_get_modifier(struct gbm_bo *bo)
{
	return gralloc_bo(bo)->modifier;
}

static void bo_destroy(struct gbm_bo *bo)
{
	close(gralloc_bo(bo)->fd);
	if (gralloc_bo(bo)->buffer)
		hybris_gralloc_release(gralloc_bo(bo)->buffer, 1);
	free(bo);
}

/* The CPU's view of a gralloc buffer needs the driver's cache calls. Nothing
 * here needs that view.
 */
static void *bo_map(struct gbm_bo *bo, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
		    uint32_t flags, uint32_t *stride, void **map_data)
{
	(void)bo, (void)x, (void)y, (void)width, (void)height, (void)flags;
	(void)stride, (void)map_data;
	errno = ENOSYS;
	return NULL;
}

static void bo_unmap(struct gbm_bo *bo, void *map_data)
{
	(void)bo, (void)map_data;
}

static int bo_write(struct gbm_bo *bo, const void *data, size_t count)
{
	(void)bo, (void)data, (void)count;
	errno = ENOSYS;
	return -1;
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
	free(gbm);
}

static struct gbm_device *device_create(int fd, uint32_t version)
{
	struct gbm_device *gbm = calloc(1, sizeof(*gbm));

	if (!gbm)
		return NULL;
	/* Ends the process with a message when the vendor's gralloc or the GPU
	 * is not there: libhybris asserts.
	 */
	hybris_gralloc_initialize(0);
	gbm->v0 = (struct gbm_device_v0){
		.backend_version = version,
		.fd = fd,
		.name = "gralloc",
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
	return gbm;
}

__attribute__((visibility("default"))) const struct gbm_backend *
GBM_GET_BACKEND_PROC(const struct gbm_core *gbm_core)
{
	static const struct gbm_backend backend = {
		.v0 = {
			.backend_version = GBM_BACKEND_ABI_VERSION,
			.backend_name = "gralloc",
			.create_device = device_create,
		},
	};

	core = gbm_core;
	return &backend;
}
