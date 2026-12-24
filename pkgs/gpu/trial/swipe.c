/* A finger on a touch screen that never stops.
 *
 *   jingpad-swipe SECONDS [X]
 *
 * It pulls the panel at the top of Denial's mobile shell down and up again, with a
 * sample every 10 ms like the JingPad's touch screen, so every frame has something new
 * to draw and two runs can be compared. X is where it starts, of 1512: 400 opens the
 * notifications, 1200 the quick settings. Needs root for /dev/uinput.
 */
#include <fcntl.h>
#include <linux/uinput.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define WIDTH 1512
#define HEIGHT 2072

static int screen;

static void put(int type, int code, int value)
{
	struct input_event event = { .type = type, .code = code, .value = value };

	if (write(screen, &event, sizeof(event)) != sizeof(event)) {
		perror("jingpad-swipe: /dev/uinput");
		exit(1);
	}
}

static void axis(int code, int maximum)
{
	struct uinput_abs_setup setup = { .code = code, .absinfo = { .maximum = maximum, .resolution = 8 } };

	ioctl(screen, UI_SET_ABSBIT, code);
	ioctl(screen, UI_ABS_SETUP, &setup);
}

static void move(double x, double y)
{
	put(EV_ABS, ABS_MT_POSITION_X, x);
	put(EV_ABS, ABS_MT_POSITION_Y, y);
	put(EV_ABS, ABS_X, x);
	put(EV_ABS, ABS_Y, y);
}

static double now(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return time.tv_sec + time.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
	struct uinput_setup setup = { .id = { .bustype = BUS_VIRTUAL } };
	double start, at, x = argc == 3 ? atof(argv[2]) : 400;

	if (argc != 2 && argc != 3) {
		fprintf(stderr, "usage: jingpad-swipe SECONDS [X]\n");
		return 2;
	}
	screen = open("/dev/uinput", O_WRONLY | O_CLOEXEC);
	if (screen < 0) {
		perror("jingpad-swipe: /dev/uinput");
		return 1;
	}
	ioctl(screen, UI_SET_EVBIT, EV_KEY);
	ioctl(screen, UI_SET_KEYBIT, BTN_TOUCH);
	ioctl(screen, UI_SET_EVBIT, EV_ABS);
	ioctl(screen, UI_SET_PROPBIT, INPUT_PROP_DIRECT);
	axis(ABS_X, WIDTH - 1);
	axis(ABS_Y, HEIGHT - 1);
	axis(ABS_MT_SLOT, 9);
	axis(ABS_MT_TRACKING_ID, 65535);
	axis(ABS_MT_POSITION_X, WIDTH - 1);
	axis(ABS_MT_POSITION_Y, HEIGHT - 1);
	strcpy(setup.name, "jingpad-swipe");
	if (ioctl(screen, UI_DEV_SETUP, &setup) || ioctl(screen, UI_DEV_CREATE)) {
		perror("jingpad-swipe: no touch screen");
		return 1;
	}
	sleep(3); /* until the compositor has it */

	put(EV_ABS, ABS_MT_SLOT, 0);
	put(EV_ABS, ABS_MT_TRACKING_ID, 1);
	put(EV_KEY, BTN_TOUCH, 1);
	move(x, 4);
	put(EV_SYN, SYN_REPORT, 0);
	for (start = now(); (at = now() - start) < atof(argv[1]);) {
		usleep(10000);
		move(x + 40 * sin(at * 5), 10 + 700 * (1 - cos(at * 2)));
		put(EV_SYN, SYN_REPORT, 0);
	}
	put(EV_ABS, ABS_MT_TRACKING_ID, -1);
	put(EV_KEY, BTN_TOUCH, 0);
	put(EV_SYN, SYN_REPORT, 0);
	sleep(1);
	return 0;
}
