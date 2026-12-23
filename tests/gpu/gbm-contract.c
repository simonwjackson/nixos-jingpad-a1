/* Checks the dumb-buffer GBM backend through the real libgbm and a real
 * kernel driver, in the order in which Denial (through smithay) uses it.
 *
 *   gbm-contract /dev/dri/cardN
 */
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <gbm.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#define WIDTH 1512
#define HEIGHT 2072

static int failures;

#define CHECK(condition, ...)                                  \
	do {                                                   \
		int ok_ = !!(condition);                       \
		failures += !ok_;                              \
		printf(ok_ ? "ok   " : "FAIL ");               \
		printf(__VA_ARGS__);                           \
		printf("\n");                                  \
	} while (0)

static struct gbm_bo *allocate(struct gbm_device *gbm, uint32_t format, uint64_t modifier)
{
	return gbm_bo_create_with_modifiers2(gbm, WIDTH, HEIGHT, format, &modifier, 1,
					     GBM_BO_USE_RENDERING | GBM_BO_USE_SCANOUT);
}

/* As denial's framebuffer_from_scanout_bo(): GBM's handle, with a modifier. */
static int add_framebuffer(int card, struct gbm_bo *bo, uint32_t *id)
{
	uint32_t handles[4] = { gbm_bo_get_handle_for_plane(bo, 0).u32 };
	uint32_t pitches[4] = { gbm_bo_get_stride_for_plane(bo, 0) };
	uint32_t offsets[4] = { gbm_bo_get_offset(bo, 0) };
	uint64_t modifiers[4] = { gbm_bo_get_modifier(bo) };

	return drmModeAddFB2WithModifiers(card, gbm_bo_get_width(bo), gbm_bo_get_height(bo),
					  gbm_bo_get_format(bo), handles, pitches, offsets,
					  modifiers, id, DRM_MODE_FB_MODIFIERS);
}

static void check_export(int card, struct gbm_device *gbm, struct gbm_bo *bo)
{
	int fd = gbm_bo_get_fd_for_plane(bo, 0);
	uint32_t stride = gbm_bo_get_stride(bo), map_stride = 0, framebuffer = 0;
	size_t size = (size_t)stride * HEIGHT;
	struct gbm_import_fd_modifier_data import = {
		.width = WIDTH,
		.height = HEIGHT,
		.format = DRM_FORMAT_XRGB8888,
		.num_fds = 1,
		.fds = { fd },
		.strides = { (int)stride },
		.modifier = DRM_FORMAT_MOD_LINEAR,
	};
	struct gbm_bo *twin, *second;
	void *map_data = NULL;
	uint32_t *pixels, *mapped;

	CHECK(fd >= 0 && lseek(fd, 0, SEEK_END) >= (off_t)size, "export: dma-buf of at least %zu bytes",
	      size);
	pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	CHECK(pixels != MAP_FAILED, "the dma-buf maps for the CPU");
	mapped = gbm_bo_map(bo, 3, 5, 100, 100, GBM_BO_TRANSFER_READ_WRITE, &map_stride, &map_data);
	CHECK(mapped && map_stride == stride, "gbm_bo_map: stride %u", map_stride);
	if (pixels != MAP_FAILED && mapped) {
		pixels[5 * stride / 4 + 3] = 0x00123456;
		CHECK(mapped[0] == 0x00123456, "both maps show one memory, at the asked position");
	}
	if (mapped)
		gbm_bo_unmap(bo, map_data);
	if (pixels != MAP_FAILED)
		munmap(pixels, size);

	/* A buffer that comes back gives the same kernel handle. Dropping one
	 * reference must leave the others usable.
	 */
	twin = gbm_bo_import(gbm, GBM_BO_IMPORT_FD_MODIFIER, &import, GBM_BO_USE_SCANOUT);
	second = gbm_bo_import(gbm, GBM_BO_IMPORT_FD_MODIFIER, &import, GBM_BO_USE_SCANOUT);
	CHECK(twin && second, "import of the exported buffer, twice");
	CHECK(twin && gbm_bo_get_handle(twin).u32 == gbm_bo_get_handle(bo).u32,
	      "the import has the handle of the original");
	if (twin)
		gbm_bo_destroy(twin);
	if (second)
		gbm_bo_destroy(second);
	CHECK(!add_framebuffer(card, bo, &framebuffer), "a framebuffer after both imports are gone");
	if (framebuffer)
		drmModeRmFB(card, framebuffer);
	import.strides[0] = WIDTH * 4 - 4;
	CHECK(!gbm_bo_import(gbm, GBM_BO_IMPORT_FD_MODIFIER, &import, 0) && errno == EINVAL,
	      "an import with a short stride is refused");
	close(fd);
}

int main(int argc, char **argv)
{
	int card = argc == 2 ? open(argv[1], O_RDWR | O_CLOEXEC) : -1;
	struct gbm_device *gbm = card >= 0 ? gbm_create_device(card) : NULL;
	drmVersion *version = card >= 0 ? drmGetVersion(card) : NULL;
	struct gbm_bo *bo;
	uint32_t framebuffer = 0;

	CHECK(gbm && version && !strcmp(gbm_device_get_backend_name(gbm), "dumb"),
	      "libgbm chose backend \"%s\" for driver \"%s\"",
	      gbm ? gbm_device_get_backend_name(gbm) : "none", version ? version->name : "none");
	if (!gbm || strcmp(gbm_device_get_backend_name(gbm), "dumb"))
		return 1;

	bo = allocate(gbm, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR);
	CHECK(bo, "a linear %dx%d XR24 buffer to draw into and to show", WIDTH, HEIGHT);
	if (!bo)
		return 1;
	CHECK(gbm_bo_get_modifier(bo) == DRM_FORMAT_MOD_LINEAR && gbm_bo_get_plane_count(bo) == 1 &&
		      gbm_bo_get_stride(bo) >= WIDTH * 4,
	      "layout: linear, one plane, stride %u", gbm_bo_get_stride(bo));
	CHECK(!add_framebuffer(card, bo, &framebuffer), "ADDFB2 with a modifier takes it");
	if (framebuffer)
		drmModeRmFB(card, framebuffer);
	check_export(card, gbm, bo);
	gbm_bo_destroy(bo);

	CHECK(!allocate(gbm, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_ARM_AFBC(1)) && errno == EINVAL,
	      "a compressed layout is refused");
	CHECK(!allocate(gbm, DRM_FORMAT_NV12, DRM_FORMAT_MOD_LINEAR) && errno == EINVAL,
	      "NV12 is refused");
	CHECK(!gbm_surface_create(gbm, WIDTH, HEIGHT, DRM_FORMAT_XRGB8888, GBM_BO_USE_SCANOUT) &&
		      errno == ENOSYS,
	      "no gbm_surface: the backend does not draw");
	for (int i = 0; i < 200; i++) {
		bo = gbm_bo_create(gbm, WIDTH, HEIGHT, GBM_BO_FORMAT_XRGB8888, GBM_BO_USE_SCANOUT);
		if (!bo)
			break;
		gbm_bo_destroy(bo);
		if (i == 199)
			CHECK(1, "200 buffers in a row leave nothing behind");
	}
	CHECK(bo, "the old GBM format name works");
	gbm_device_destroy(gbm);
	printf(failures ? "gbm-contract: %d failed\n" : "gbm-contract: PASS\n", failures);
	return failures ? 1 : 0;
}
