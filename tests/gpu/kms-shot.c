/* Write what a display controller scans out to a PPM file.
 *
 *   kms-shot /dev/dri/cardN picture.ppm
 *
 * Reads the framebuffer of each plane that is on, straight from the kernel, so
 * the picture is what the display hardware gets and not a compositor's own
 * account of it. The last line says which framebuffer it was. Linear XRGB8888
 * and ARGB8888 only. Needs root for the buffer handles.
 */
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static int write_ppm(const char *path, const uint8_t *pixels, const drmModeFB2 *fb)
{
	FILE *file = fopen(path, "wb");

	if (!file) {
		perror(path);
		return 1;
	}
	fprintf(file, "P6\n%u %u\n255\n", fb->width, fb->height);
	for (uint32_t y = 0; y < fb->height; y++) {
		const uint8_t *row = pixels + fb->offsets[0] + (size_t)y * fb->pitches[0];

		for (uint32_t x = 0; x < fb->width; x++) {
			/* Little-endian XRGB: blue, green, red, unused. */
			fputc(row[4 * x + 2], file);
			fputc(row[4 * x + 1], file);
			fputc(row[4 * x], file);
		}
	}
	return fclose(file) ? 1 : 0;
}

static int shoot(int card, uint32_t id, const char *path)
{
	drmModeFB2 *fb = drmModeGetFB2(card, id);
	int buffer, result = 1;
	uint8_t *pixels;
	size_t size;

	if (!fb || !fb->handles[0]) {
		fprintf(stderr, "framebuffer %u: %s\n", id, fb ? "no handle, run as root" : strerror(errno));
		return 1;
	}
	if ((fb->pixel_format != DRM_FORMAT_XRGB8888 && fb->pixel_format != DRM_FORMAT_ARGB8888) ||
	    ((fb->flags & DRM_MODE_FB_MODIFIERS) && fb->modifier != DRM_FORMAT_MOD_LINEAR)) {
		fprintf(stderr, "framebuffer %u: %.4s modifier %llx is not linear 32-bit RGB\n", id,
			(const char *)&fb->pixel_format, (unsigned long long)fb->modifier);
		return 1;
	}
	if (drmPrimeHandleToFD(card, fb->handles[0], DRM_CLOEXEC | DRM_RDWR, &buffer)) {
		perror("export");
		return 1;
	}
	size = fb->offsets[0] + (size_t)fb->pitches[0] * fb->height;
	pixels = mmap(NULL, size, PROT_READ, MAP_SHARED, buffer, 0);
	if (pixels == MAP_FAILED) {
		perror("mmap");
	} else {
		result = write_ppm(path, pixels, fb);
		printf("framebuffer %u %ux%u %.4s pitch %u modifiers %s\n", id, fb->width, fb->height,
		       (const char *)&fb->pixel_format, fb->pitches[0],
		       fb->flags & DRM_MODE_FB_MODIFIERS ? "linear" : "none");
		munmap(pixels, size);
	}
	close(buffer);
	drmModeFreeFB2(fb);
	return result;
}

int main(int argc, char **argv)
{
	drmModePlaneRes *planes;
	int card, result = 1;

	if (argc != 3) {
		fprintf(stderr, "usage: %s /dev/dri/cardN picture.ppm\n", argv[0]);
		return 2;
	}
	card = open(argv[1], O_RDWR | O_CLOEXEC);
	if (card < 0 || drmSetClientCap(card, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1) ||
	    !(planes = drmModeGetPlaneResources(card))) {
		perror(argv[1]);
		return 1;
	}
	for (uint32_t i = 0; i < planes->count_planes; i++) {
		drmModePlane *plane = drmModeGetPlane(card, planes->planes[i]);

		if (plane && plane->crtc_id && plane->fb_id) {
			printf("plane %u crtc %u: ", plane->plane_id, plane->crtc_id);
			fflush(stdout);
			/* The first one is the primary plane. */
			if (result)
				result = shoot(card, plane->fb_id, argv[2]);
			else
				printf("framebuffer %u, not written\n", plane->fb_id);
		}
		drmModeFreePlane(plane);
	}
	if (result)
		fprintf(stderr, "%s: no picture\n", argv[1]);
	return result;
}
