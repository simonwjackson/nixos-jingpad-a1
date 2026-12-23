/* libhybris' EGL and the gralloc GBM backend, called as smithay and Denial
 * call them, on the stand-ins beside this file. What the real vendor
 * libraries do is another matter (docs/graphics.md, "What is proven").
 *
 *   vendor-egl DRM_NODE
 */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <gbm.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

#define CHECK(condition, ...)                    \
	do {                                     \
		int ok_ = !!(condition);         \
		failures += !ok_;                \
		printf(ok_ ? "ok   " : "FAIL "); \
		printf(__VA_ARGS__);             \
		printf("\n");                    \
		fflush(stdout);                  \
	} while (0)

static void check_buffers(struct gbm_device *gbm)
{
	uint64_t linear = DRM_FORMAT_MOD_LINEAR;
	struct gbm_bo *bo = gbm_bo_create_with_modifiers2(gbm, 1512, 2072, DRM_FORMAT_XRGB8888, &linear, 1,
							  GBM_BO_USE_RENDERING | GBM_BO_USE_SCANOUT);
	struct gbm_import_fd_modifier_data import = { .num_fds = 1 };
	struct gbm_bo *copy;
	int fd;

	CHECK(bo && gbm_bo_get_stride(bo) == 1536 * 4 && gbm_bo_get_modifier(bo) == DRM_FORMAT_MOD_LINEAR,
	      "a buffer for a screenshot, with gralloc's row length");
	if (!bo)
		return;
	fd = gbm_bo_get_fd_for_plane(bo, 0);
	CHECK(fd >= 0 && lseek(fd, 0, SEEK_END) == 1536 * 4 * 2072, "its dma-buf");
	CHECK(gbm_bo_get_handle(bo).s32 == -1, "no GEM handle");
	import.width = 1512;
	import.height = 2072;
	import.format = DRM_FORMAT_XRGB8888;
	import.fds[0] = fd;
	import.strides[0] = 1536 * 4;
	copy = gbm_bo_import(gbm, GBM_BO_IMPORT_FD_MODIFIER, &import, GBM_BO_USE_RENDERING);
	CHECK(copy && gbm_bo_get_modifier(copy) == DRM_FORMAT_MOD_LINEAR, "an import of it");
	if (copy)
		gbm_bo_destroy(copy);
	close(fd);
	gbm_bo_destroy(bo);
	CHECK(!gbm_bo_create(gbm, 64, 64, DRM_FORMAT_NV12, GBM_BO_USE_RENDERING) && errno == EINVAL,
	      "NV12 is refused");
}

static void check_fences(EGLDisplay display)
{
	const EGLAttrib import[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, 7, EGL_NONE };
	const EGLAttrib wide[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, (EGLAttrib)1 << 40, EGL_NONE };
	PFNEGLDUPNATIVEFENCEFDANDROIDPROC duplicate =
		(PFNEGLDUPNATIVEFENCEFDANDROIDPROC)eglGetProcAddress("eglDupNativeFenceFDANDROID");
	struct pollfd fence = { .fd = -1, .events = POLLIN };
	EGLSync sync = eglCreateSync(display, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
	EGLAttrib status = 0;

	CHECK(sync != EGL_NO_SYNC, "eglCreateSync for a native fence (error 0x%x)", eglGetError());
	fence.fd = duplicate ? duplicate(display, sync) : -1;
	CHECK(fence.fd >= 0 && poll(&fence, 1, 1000) == 1, "its file signals");
	close(fence.fd);
	CHECK(eglClientWaitSync(display, sync, 0, 1000) == EGL_CONDITION_SATISFIED &&
		      eglClientWaitSync(display, sync, 0, 0) == EGL_TIMEOUT_EXPIRED,
	      "eglClientWaitSync, with and without time");
	CHECK(eglWaitSync(display, sync, 0) == EGL_TRUE, "eglWaitSync");
	CHECK(eglGetSyncAttrib(display, sync, EGL_SYNC_STATUS, &status) && status == EGL_SIGNALED,
	      "eglGetSyncAttrib widens the answer");
	CHECK(eglDestroySync(display, sync), "eglDestroySync");
	CHECK(eglCreateSync(display, EGL_SYNC_NATIVE_FENCE_ANDROID, import) != EGL_NO_SYNC,
	      "a fence from a file: EGLAttrib arrives as EGLint");
	CHECK(eglCreateSync(display, EGL_SYNC_NATIVE_FENCE_ANDROID, wide) == EGL_NO_SYNC &&
		      eglGetError() == EGL_BAD_ATTRIBUTE,
	      "a value above 32 bits is an error, not another file");
}

static void check_images(EGLDisplay display)
{
	const EGLint ints[] = { EGL_WIDTH, 1512, EGL_NONE };
	const EGLint version[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE };
	const EGLAttrib attributes[] = { EGL_WIDTH, 1512, EGL_NONE };
	PFNEGLCREATEIMAGEKHRPROC create = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
	PFNEGLDESTROYIMAGEKHRPROC destroy = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
	EGLImageKHR image = create(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, ints);
	PFNGLEGLIMAGETARGETTEXTURE2DOESPROC to_texture =
		(PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
	PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC to_renderbuffer =
		(PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC)eglGetProcAddress(
			"glEGLImageTargetRenderbufferStorageOES");
	EGLConfig config;
	EGLContext context;
	EGLImage core;
	EGLint count = 0;

	CHECK(eglChooseConfig(display, NULL, &config, 1, &count) && count == 1, "eglChooseConfig");
	context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
	CHECK(context != EGL_NO_CONTEXT &&
		      eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context) &&
		      eglGetCurrentContext() == context,
	      "a context without a surface");
	CHECK(image != EGL_NO_IMAGE_KHR, "an image from a dma-buf");
	to_texture(GL_TEXTURE_2D, image);
	to_renderbuffer(GL_RENDERBUFFER, image);
	CHECK(glGetError() == GL_NO_ERROR, "the image as texture and as renderbuffer");
	CHECK(destroy(display, image), "eglDestroyImageKHR");
	core = eglCreateImage(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attributes);
	CHECK(core != EGL_NO_IMAGE && eglDestroyImage(display, core), "an image with the 1.5 functions");
	eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

int main(int argc, char **argv)
{
	int node = argc == 2 ? open(argv[1], O_RDWR | O_CLOEXEC) : -1;
	struct gbm_device *gbm;
	const char *extensions = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
	PFNEGLGETPLATFORMDISPLAYEXTPROC get_display;
	EGLDisplay display;
	EGLint major = 0, minor = 0;

	CHECK(eglGetError() == EGL_SUCCESS, "the client extension query leaves no error");
	CHECK(extensions && !strstr(extensions, "null") && strstr(extensions, "EGL_EXT_platform_base") &&
		      strstr(extensions, "EGL_KHR_platform_gbm") &&
		      strstr(extensions, "EGL_MESA_platform_surfaceless"),
	      "client extensions: %s", extensions ? extensions : "none");
	get_display = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
	gbm = gbm_create_device(node);
	CHECK(gbm && !strcmp(gbm_device_get_backend_name(gbm), "gralloc"), "the gralloc GBM backend");
	if (!gbm || !get_display)
		return 1;
	check_buffers(gbm);

	CHECK(get_display(EGL_PLATFORM_GBM_KHR, NULL, NULL) == EGL_NO_DISPLAY,
	      "no display without a GBM device");
	eglGetError();
	display = get_display(EGL_PLATFORM_GBM_KHR, gbm, NULL);
	CHECK(display != EGL_NO_DISPLAY, "a display for the GBM device");
	CHECK(get_display(EGL_PLATFORM_SURFACELESS_MESA, NULL, NULL) != EGL_NO_DISPLAY,
	      "a surfaceless display");
	CHECK(eglInitialize(display, &major, &minor) && major == 1 && minor == 4, "eglInitialize: EGL %d.%d",
	      major, minor);
	check_fences(display);
	check_images(display);
	CHECK(eglTerminate(display) && eglInitialize(display, NULL, NULL), "eglTerminate and once more");
	check_fences(display);
	eglTerminate(display);
	gbm_device_destroy(gbm);
	printf(failures ? "vendor-egl: %d failed\n" : "vendor-egl: PASS\n", failures);
	return failures ? 1 : 0;
}
