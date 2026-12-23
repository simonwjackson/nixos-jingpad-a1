/* Stand-in for the vendor's libEGL and libGLESv2: EGL 1.4 with the KHR
 * extensions. Like the PowerVR libraries it exports core functions only and
 * gives extension functions, and only those, through eglGetProcAddress(). It
 * draws nothing. Each function checks what reaches it and answers with an
 * error where the vendor's would.
 */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include "syscalls.h"

#define API __attribute__((visibility("default")))
#define DISPLAY ((EGLDisplay)0x1000)
#define SYNC ((EGLSyncKHR)0x2000)
#define IMAGE ((EGLImageKHR)0x3000)

static EGLint last_error = EGL_SUCCESS;
static int initialized;

static EGLBoolean refuse(EGLint error)
{
	last_error = error;
	return EGL_FALSE;
}

static int same(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return *a == *b;
}

API EGLint eglGetError(void)
{
	EGLint error = last_error;

	last_error = EGL_SUCCESS;
	return error;
}

API EGLDisplay eglGetDisplay(EGLNativeDisplayType native)
{
	return native == EGL_DEFAULT_DISPLAY ? DISPLAY : EGL_NO_DISPLAY;
}

API EGLBoolean eglInitialize(EGLDisplay display, EGLint *major, EGLint *minor)
{
	if (display != DISPLAY)
		return refuse(EGL_BAD_DISPLAY);
	initialized = 1;
	if (major)
		*major = 1;
	if (minor)
		*minor = 4;
	return EGL_TRUE;
}

API EGLBoolean eglTerminate(EGLDisplay display)
{
	if (display != DISPLAY)
		return refuse(EGL_BAD_DISPLAY);
	initialized = 0;
	return EGL_TRUE;
}

API const char *eglQueryString(EGLDisplay display, EGLint name)
{
	if (display != DISPLAY) {
		refuse(EGL_BAD_DISPLAY);
		return NULL;
	}
	if (!initialized) {
		refuse(EGL_NOT_INITIALIZED);
		return NULL;
	}
	switch (name) {
	case EGL_VENDOR:
		return "stand-in";
	case EGL_VERSION:
		return "1.4 stand-in";
	case EGL_CLIENT_APIS:
		return "OpenGL_ES";
	case EGL_EXTENSIONS:
		return "EGL_KHR_image_base EGL_KHR_fence_sync EGL_KHR_wait_sync "
		       "EGL_ANDROID_native_fence_sync EGL_EXT_image_dma_buf_import";
	}
	refuse(EGL_BAD_PARAMETER);
	return NULL;
}

/* A fence that has signalled: a counter above zero. */
static EGLSyncKHR EGLAPIENTRY create_sync(EGLDisplay display, EGLenum type, const EGLint *attributes)
{
	if (display != DISPLAY || !initialized) {
		refuse(EGL_BAD_DISPLAY);
		return EGL_NO_SYNC_KHR;
	}
	if (type != EGL_SYNC_NATIVE_FENCE_ANDROID ||
	    (attributes && attributes[0] != EGL_NONE &&
	     (attributes[0] != EGL_SYNC_NATIVE_FENCE_FD_ANDROID || attributes[1] < 0 ||
	      attributes[2] != EGL_NONE))) {
		refuse(EGL_BAD_ATTRIBUTE);
		return EGL_NO_SYNC_KHR;
	}
	return SYNC;
}

static EGLBoolean EGLAPIENTRY destroy_sync(EGLDisplay display, EGLSyncKHR sync)
{
	return display == DISPLAY && sync == SYNC ? EGL_TRUE : refuse(EGL_BAD_PARAMETER);
}

static EGLint EGLAPIENTRY client_wait_sync(EGLDisplay display, EGLSyncKHR sync, EGLint flags,
					   EGLTimeKHR timeout)
{
	(void)flags;
	if (display != DISPLAY || sync != SYNC)
		return refuse(EGL_BAD_PARAMETER);
	return timeout ? EGL_CONDITION_SATISFIED_KHR : EGL_TIMEOUT_EXPIRED_KHR;
}

static EGLint EGLAPIENTRY wait_sync(EGLDisplay display, EGLSyncKHR sync, EGLint flags)
{
	return display == DISPLAY && sync == SYNC && !flags ? EGL_TRUE : refuse(EGL_BAD_PARAMETER);
}

static EGLBoolean EGLAPIENTRY get_sync_attrib(EGLDisplay display, EGLSyncKHR sync, EGLint attribute,
					      EGLint *value)
{
	if (display != DISPLAY || sync != SYNC || !value || attribute != EGL_SYNC_STATUS_KHR)
		return refuse(EGL_BAD_PARAMETER);
	*value = EGL_SIGNALED_KHR;
	return EGL_TRUE;
}

static EGLint EGLAPIENTRY dup_fence(EGLDisplay display, EGLSyncKHR sync)
{
	if (display != DISPLAY || sync != SYNC) {
		refuse(EGL_BAD_PARAMETER);
		return EGL_NO_NATIVE_FENCE_FD_ANDROID;
	}
	return (EGLint)call3(SYS_eventfd2, 1, 02000000, 0);
}

static EGLImageKHR EGLAPIENTRY create_image(EGLDisplay display, EGLContext context, EGLenum target,
					    EGLClientBuffer buffer, const EGLint *attributes)
{
	(void)context;
	if (display != DISPLAY || target != EGL_LINUX_DMA_BUF_EXT || buffer || !attributes ||
	    attributes[0] != EGL_WIDTH || attributes[1] != 1512) {
		refuse(EGL_BAD_PARAMETER);
		return EGL_NO_IMAGE_KHR;
	}
	return IMAGE;
}

static EGLBoolean EGLAPIENTRY destroy_image(EGLDisplay display, EGLImageKHR image)
{
	return display == DISPLAY && image == IMAGE ? EGL_TRUE : refuse(EGL_BAD_PARAMETER);
}

static EGLContext current_context;

API EGLBoolean eglChooseConfig(EGLDisplay display, const EGLint *attributes, EGLConfig *configs,
			       EGLint size, EGLint *count)
{
	(void)attributes;
	if (display != DISPLAY)
		return refuse(EGL_BAD_DISPLAY);
	if (configs && size)
		configs[0] = (EGLConfig)0x4000;
	*count = 1;
	return EGL_TRUE;
}

API EGLContext eglCreateContext(EGLDisplay display, EGLConfig config, EGLContext share,
				const EGLint *attributes)
{
	(void)share, (void)attributes;
	return display == DISPLAY && config == (EGLConfig)0x4000 ? (EGLContext)0x5000 : EGL_NO_CONTEXT;
}

API EGLBoolean eglMakeCurrent(EGLDisplay display, EGLSurface draw, EGLSurface read, EGLContext context)
{
	if (display != DISPLAY || draw || read)
		return refuse(EGL_BAD_PARAMETER);
	current_context = context;
	return EGL_TRUE;
}

API EGLContext eglGetCurrentContext(void)
{
	return current_context;
}

static GLenum gl_error = GL_NO_ERROR;

/* An image must arrive as the vendor made it, not as libhybris wraps it. */
static void GL_APIENTRY image_target(GLenum target, GLeglImageOES image)
{
	if ((target != GL_TEXTURE_2D && target != GL_RENDERBUFFER) || image != IMAGE)
		gl_error = GL_INVALID_VALUE;
}

API GLenum GL_APIENTRY glGetError(void)
{
	GLenum error = gl_error;

	gl_error = GL_NO_ERROR;
	return error;
}

/* As the vendor's: extensions only. NULL for a core function. */
API __eglMustCastToProperFunctionPointerType eglGetProcAddress(const char *name)
{
	static const struct {
		const char *name;
		__eglMustCastToProperFunctionPointerType function;
	} extensions[] = {
#define EXTENSION(name, function) { name, (__eglMustCastToProperFunctionPointerType)function }
		EXTENSION("eglCreateSyncKHR", create_sync),
		EXTENSION("eglDestroySyncKHR", destroy_sync),
		EXTENSION("eglClientWaitSyncKHR", client_wait_sync),
		EXTENSION("eglWaitSyncKHR", wait_sync),
		EXTENSION("eglGetSyncAttribKHR", get_sync_attrib),
		EXTENSION("eglDupNativeFenceFDANDROID", dup_fence),
		EXTENSION("eglCreateImageKHR", create_image),
		EXTENSION("eglDestroyImageKHR", destroy_image),
		EXTENSION("glEGLImageTargetTexture2DOES", image_target),
		EXTENSION("glEGLImageTargetRenderbufferStorageOES", image_target),
	};

	for (unsigned int i = 0; i < sizeof(extensions) / sizeof(extensions[0]); i++)
		if (same(name, extensions[i].name))
			return extensions[i].function;
	return NULL;
}
