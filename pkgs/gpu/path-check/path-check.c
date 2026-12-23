/* Walk the graphics path of a compositor that draws with one device and shows
 * with another, in the order in which Denial (smithay) does it, and say at
 * which step it ends. It never changes what is on the screen.
 *
 *   gpu-path-check [--no-gpu] DISPLAY_CARD RENDER_NODE [WIDTH HEIGHT]
 *
 * --no-gpu: the vendor libraries without the GPU, on another machine. The
 * walk must end at eglInitialize(), in an orderly way.
 */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <gbm.h>
#include <poll.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>

static struct {
	int width, height;
	struct gbm_device *display_gbm, *render_gbm;
	struct gbm_bo *scanout;
	int scanout_fd;
	EGLDisplay display;
	EGLConfig config;
	EGLContext context, shared;
	GLuint framebuffer, program;
} path = { .width = 1512, .height = 2072 };

static int step;

static void ok(const char *format, ...)
{
	va_list arguments;

	printf("ok   %2d ", ++step);
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
	fflush(stdout);
}

static void __attribute__((noreturn)) fail(const char *format, ...)
{
	va_list arguments;

	printf("FAIL %2d ", ++step);
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
	exit(1);
}

static bool listed(const char *extensions, const char *name)
{
	size_t length = strlen(name);

	for (const char *at = extensions; at && (at = strstr(at, name)); at += length)
		if ((at == extensions || at[-1] == ' ') && (!at[length] || at[length] == ' '))
			return true;
	return false;
}

/* Names the ones that are missing. */
static void require(const char *what, const char *extensions, const char *const *names)
{
	char missing[512] = "";

	for (; *names; names++)
		if (!listed(extensions, *names)) {
			strncat(missing, " ", sizeof(missing) - strlen(missing) - 1);
			strncat(missing, *names, sizeof(missing) - strlen(missing) - 1);
		}
	if (missing[0])
		fail("%s without%s", what, missing);
	ok("%s that Denial needs are there", what);
}

static void *extension_function(const char *name)
{
	void *function = (void *)eglGetProcAddress(name);

	if (!function)
		fail("no function %s", name);
	return function;
}

static struct gbm_device *open_gbm(const char *role, const char *node, const char *wanted)
{
	int fd = open(node, O_RDWR | O_CLOEXEC);
	drmVersion *version = fd >= 0 ? drmGetVersion(fd) : NULL;
	struct gbm_device *gbm;

	if (!version)
		fail("%s %s: %s", role, node, strerror(errno));
	gbm = gbm_create_device(fd);
	if (!gbm)
		fail("%s %s: driver %s, no GBM backend: %s", role, node, version->name,
		     strerror(errno));
	if (wanted && strcmp(gbm_device_get_backend_name(gbm), wanted))
		fail("%s %s: driver %s has GBM backend \"%s\", not \"%s\": GBM_BACKENDS_PATH", role,
		     node, version->name, gbm_device_get_backend_name(gbm), wanted);
	ok("%s %s: driver %s, GBM backend \"%s\"", role, node, version->name,
	   gbm_device_get_backend_name(gbm));
	return gbm;
}

static void allocate_scanout(void)
{
	uint64_t linear = DRM_FORMAT_MOD_LINEAR;

	path.scanout = gbm_bo_create_with_modifiers2(path.display_gbm, path.width, path.height,
						     DRM_FORMAT_XRGB8888, &linear, 1,
						     GBM_BO_USE_RENDERING | GBM_BO_USE_SCANOUT);
	if (!path.scanout)
		fail("no %dx%d XR24 scanout buffer: %s", path.width, path.height, strerror(errno));
	path.scanout_fd = gbm_bo_get_fd_for_plane(path.scanout, 0);
	if (path.scanout_fd < 0)
		fail("the scanout buffer has no dma-buf: %s", strerror(errno));
	ok("%dx%d XR24 scanout buffer, stride %u, as a dma-buf", path.width, path.height,
	   gbm_bo_get_stride(path.scanout));
}

static void open_egl(bool no_gpu)
{
	static const EGLint none[] = { EGL_NONE };
	static const char *const client[] = { "EGL_EXT_platform_base", "EGL_KHR_platform_gbm", NULL };
	static const char *const needed[] = {
		"EGL_EXT_image_dma_buf_import",	 "EGL_EXT_image_dma_buf_import_modifiers",
		"EGL_KHR_image_base",		 "EGL_KHR_fence_sync",
		"EGL_ANDROID_native_fence_sync", "EGL_KHR_surfaceless_context",
		"EGL_KHR_create_context",	 NULL
	};
	const char *extensions = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
	PFNEGLGETPLATFORMDISPLAYEXTPROC get_display;
	EGLint major, minor, error;

	if (!extensions)
		fail("no EGL client extensions: error 0x%x", eglGetError());
	require("EGL client extensions", extensions, client);
	error = eglGetError();
	if (error != EGL_SUCCESS)
		fail("the query left error 0x%x for the next caller", error);
	get_display = (PFNEGLGETPLATFORMDISPLAYEXTPROC)extension_function("eglGetPlatformDisplayEXT");
	path.display = get_display(EGL_PLATFORM_GBM_KHR, path.render_gbm, none);
	if (path.display == EGL_NO_DISPLAY)
		fail("no EGL display for the GBM device: error 0x%x", eglGetError());
	ok("an EGL display for the GBM device");
	if (!eglInitialize(path.display, &major, &minor)) {
		error = eglGetError();
		if (!no_gpu)
			fail("eglInitialize: error 0x%x", error);
		ok("eglInitialize without a GPU: error 0x%x and no crash", error);
		return;
	}
	if (no_gpu)
		fail("eglInitialize worked: there is a GPU here");
	ok("EGL %d.%d, %s, %s", major, minor, eglQueryString(path.display, EGL_VENDOR),
	   eglQueryString(path.display, EGL_VERSION));
	require("EGL display extensions", eglQueryString(path.display, EGL_EXTENSIONS), needed);
}

static void check_scanout_format(void)
{
	PFNEGLQUERYDMABUFMODIFIERSEXTPROC query = extension_function("eglQueryDmaBufModifiersEXT");
	EGLuint64KHR modifiers[64];
	EGLBoolean external[64];
	EGLint count = 0;

	if (!query(path.display, DRM_FORMAT_XRGB8888, 64, modifiers, external, &count))
		fail("eglQueryDmaBufModifiersEXT(XR24): error 0x%x", eglGetError());
	for (EGLint i = 0; i < count; i++)
		if (modifiers[i] == DRM_FORMAT_MOD_LINEAR && !external[i]) {
			ok("the renderer draws into linear XR24");
			return;
		}
	fail("the renderer does not draw into linear XR24 (%d layouts)", count);
}

/* smithay's attributes, and Denial's for the shared contexts. */
static void create_contexts(void)
{
	static const EGLint config[] = {
		EGL_COLOR_BUFFER_TYPE, EGL_RGB_BUFFER, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_CONFORMANT, EGL_OPENGL_ES3_BIT,
		EGL_CONFIG_CAVEAT, EGL_NONE, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
		EGL_SAMPLES, 0, EGL_NONE
	};
	/* Mesa's software renderer calls itself slow. */
	static const EGLint slow_config[] = {
		EGL_COLOR_BUFFER_TYPE, EGL_RGB_BUFFER, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_CONFORMANT, EGL_OPENGL_ES3_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE
	};
	bool priority = listed(eglQueryString(path.display, EGL_EXTENSIONS), "EGL_IMG_context_priority");
	const EGLint first[] = {
		EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 2, EGL_CONTEXT_FLAGS_KHR, 0,
		priority ? EGL_CONTEXT_PRIORITY_LEVEL_IMG : EGL_NONE, EGL_CONTEXT_PRIORITY_HIGH_IMG,
		EGL_NONE
	};
	const EGLint second[] = {
		EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 2,
		priority ? EGL_CONTEXT_PRIORITY_LEVEL_IMG : EGL_NONE, EGL_CONTEXT_PRIORITY_HIGH_IMG,
		EGL_NONE
	};
	EGLint count = 0;

	eglBindAPI(EGL_OPENGL_ES_API);
	if ((!eglChooseConfig(path.display, config, &path.config, 1, &count) || !count) &&
	    (!eglChooseConfig(path.display, slow_config, &path.config, 1, &count) || !count))
		fail("no EGL config for an ES 3 window without multisampling: error 0x%x", eglGetError());
	path.context = eglCreateContext(path.display, path.config, EGL_NO_CONTEXT, first);
	if (path.context == EGL_NO_CONTEXT)
		fail("no ES 3.2 context: error 0x%x", eglGetError());
	path.shared = eglCreateContext(path.display, path.config, path.context, second);
	if (path.shared == EGL_NO_CONTEXT)
		fail("no second ES 3.2 context that shares with it: error 0x%x", eglGetError());
	ok("two ES 3.2 contexts that share%s", priority ? ", high priority" : "");
	if (!eglMakeCurrent(path.display, EGL_NO_SURFACE, EGL_NO_SURFACE, path.shared))
		fail("eglMakeCurrent without a surface: error 0x%x", eglGetError());
	ok("%s, %s", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
}

static void check_gl(void)
{
	static const char *const needed[] = { "GL_OES_EGL_image", "GL_OES_EGL_sync",
					      "GL_EXT_texture_format_BGRA8888", NULL };

	require("GL extensions", (const char *)glGetString(GL_EXTENSIONS), needed);
}

/* The panel's own memory as a render target: smithay binds it as a
 * renderbuffer, Denial's Flutter targets as a texture.
 */
static void import_scanout(void)
{
	PFNEGLCREATEIMAGEKHRPROC create = extension_function("eglCreateImageKHR");
	PFNGLEGLIMAGETARGETTEXTURE2DOESPROC to_texture =
		extension_function("glEGLImageTargetTexture2DOES");
	PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC to_renderbuffer =
		extension_function("glEGLImageTargetRenderbufferStorageOES");
	const EGLint attributes[] = {
		EGL_WIDTH, path.width, EGL_HEIGHT, path.height,
		EGL_LINUX_DRM_FOURCC_EXT, DRM_FORMAT_XRGB8888,
		EGL_DMA_BUF_PLANE0_FD_EXT, path.scanout_fd,
		EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
		EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)gbm_bo_get_stride(path.scanout),
		EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, 0, EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, 0,
		EGL_NONE
	};
	EGLImageKHR image = create(path.display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL,
				   attributes);
	GLuint renderbuffer, texture;

	if (image == EGL_NO_IMAGE_KHR)
		fail("the renderer does not import the scanout buffer: error 0x%x", eglGetError());
	glGenFramebuffers(1, &path.framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, path.framebuffer);
	glGenRenderbuffers(1, &renderbuffer);
	glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
	to_renderbuffer(GL_RENDERBUFFER, image);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffer);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		fail("the scanout buffer is no render target as a renderbuffer: status 0x%x, GL 0x%x",
		     glCheckFramebufferStatus(GL_FRAMEBUFFER), glGetError());
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	to_texture(GL_TEXTURE_2D, image);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		fail("the scanout buffer is no render target as a texture: status 0x%x, GL 0x%x",
		     glCheckFramebufferStatus(GL_FRAMEBUFFER), glGetError());
	ok("the renderer draws into the scanout buffer, as renderbuffer and as texture");
}

static GLuint compile(GLenum type, const char *source)
{
	GLuint shader = glCreateShader(type);
	GLint compiled = 0;
	char log[512] = "";

	glShaderSource(shader, 1, &source, NULL);
	glCompileShader(shader);
	glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
	if (!compiled) {
		glGetShaderInfoLog(shader, sizeof(log), NULL, log);
		fail("shader: %s", log);
	}
	return shader;
}

/* The left half red, the right half green, both with a little of "tint". */
static void build_program(void)
{
	GLint linked = 0;

	path.program = glCreateProgram();
	glAttachShader(path.program,
		       compile(GL_VERTEX_SHADER,
			       "#version 300 es\n"
			       "out vec2 at;\n"
			       "void main() {\n"
			       "  at = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
			       "  gl_Position = vec4(at * 2.0 - 1.0, 0.0, 1.0);\n"
			       "}\n"));
	glAttachShader(path.program,
		       compile(GL_FRAGMENT_SHADER,
			       "#version 300 es\n"
			       "precision highp float;\n"
			       "uniform float tint;\n"
			       "in vec2 at;\n"
			       "out vec4 color;\n"
			       "void main() {\n"
			       "  color = at.x < 0.5 ? vec4(1.0, 0.0, tint, 1.0) : vec4(0.0, 1.0, tint, 1.0);\n"
			       "}\n"));
	glLinkProgram(path.program);
	glGetProgramiv(path.program, GL_LINK_STATUS, &linked);
	if (!linked)
		fail("the shaders do not link");
	glUseProgram(path.program);
	glViewport(0, 0, path.width, path.height);
}

/* One frame as Denial ends it: a native fence, a flush, the fence's file. */
static int draw(float tint)
{
	static PFNEGLDUPNATIVEFENCEFDANDROIDPROC duplicate;
	EGLSync sync;
	int fence;

	if (!duplicate)
		duplicate = extension_function("eglDupNativeFenceFDANDROID");
	glUniform1f(glGetUniformLocation(path.program, "tint"), tint);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	sync = eglCreateSync(path.display, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
	if (sync == EGL_NO_SYNC)
		fail("eglCreateSync(EGL_SYNC_NATIVE_FENCE_ANDROID): error 0x%x", eglGetError());
	glFlush();
	fence = duplicate(path.display, sync);
	if (fence < 0)
		fail("eglDupNativeFenceFDANDROID: error 0x%x", eglGetError());
	if (!eglDestroySync(path.display, sync))
		fail("eglDestroySync: error 0x%x", eglGetError());
	return fence;
}

static void wait_fence(int fence)
{
	struct pollfd wait = { .fd = fence, .events = POLLIN };

	if (poll(&wait, 1, 2000) != 1 || !(wait.revents & POLLIN))
		fail("the frame's fence does not signal in 2 s");
	close(fence);
}

static void check_pixels(void)
{
	uint32_t stride, left, right;
	void *map_data = NULL;
	const uint32_t *pixels = gbm_bo_map(path.scanout, 0, 0, path.width, path.height,
					    GBM_BO_TRANSFER_READ, &stride, &map_data);

	if (!pixels)
		fail("the scanout buffer does not map: %s", strerror(errno));
	pixels += (size_t)stride / 4 * (path.height / 2);
	left = pixels[path.width / 4] & 0xffffff;
	right = pixels[path.width * 3 / 4] & 0xffffff;
	gbm_bo_unmap(path.scanout, map_data);
	if (left != 0xff0000 || right != 0x00ff00)
		fail("wrong pixels in the scanout buffer: left %06x right %06x", left, right);
	ok("the fence signals and the CPU sees the picture in the scanout buffer");
}

static double now_ms(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return time.tv_sec * 1e3 + time.tv_nsec / 1e6;
}

int main(int argc, char **argv)
{
	bool no_gpu = argc > 1 && !strcmp(argv[1], "--no-gpu");
	double start, slowest = 0;
	int frames = 0;

	argv += no_gpu;
	argc -= no_gpu;
	if (argc != 3 && argc != 5) {
		fprintf(stderr, "usage: gpu-path-check [--no-gpu] DISPLAY_CARD RENDER_NODE [WIDTH HEIGHT]\n");
		return 2;
	}
	if (argc == 5) {
		path.width = atoi(argv[3]);
		path.height = atoi(argv[4]);
	}
	if (!no_gpu) {
		path.display_gbm = open_gbm("display", argv[1], "dumb");
		allocate_scanout();
	}
	path.render_gbm = open_gbm("renderer", argv[2], NULL);
	open_egl(no_gpu);
	if (!no_gpu) {
		check_scanout_format();
		create_contexts();
		check_gl();
		import_scanout();
		build_program();
		wait_fence(draw(0));
		check_pixels();
		/* As many as fit into 3 s, for a slow renderer too. */
		for (start = now_ms(); frames < 120 && now_ms() - start < 3000; frames++) {
			double frame = now_ms();

			wait_fence(draw(frames / 120.0f));
			if (now_ms() - frame > slowest)
				slowest = now_ms() - frame;
		}
		if (glGetError() != GL_NO_ERROR)
			fail("GL error after %d frames", frames);
		ok("%d full frames, %.2f ms each, slowest %.2f ms", frames,
		   (now_ms() - start) / frames, slowest);
	}
	printf("gpu-path-check: PASS\n");
	return 0;
}
