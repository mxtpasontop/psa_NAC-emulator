#include "runtime.h"

/* Virtual touchscreens for the live session. One uinput device is created per
 * name given on the command line ("nac-touch-<name>", 800x480, multitouch
 * protocol B, single slot), so each native app can read its own device through
 * Qt's evdevtouch plugin. Commands arrive one per line on stdin:
 *   d <name> <x> <y>   finger down      m <name> <x> <y>   move
 *   u <name>           finger up
 *   n <name>           create another device (apps started later)
 * Requires the firmware's uinput.ko and evdev.ko. */
extern int open(const char *, int, ...);
extern int ioctl(int, unsigned long, ...);
extern long write(int, const void *, unsigned long);
extern char *fgets(char *, int, FILE *);
extern int sscanf(const char *, const char *, ...);
extern int strcmp(const char *, const char *);
extern int snprintf(char *, __SIZE_TYPE__, const char *, ...);
extern FILE *stdin;

#define O_WRONLY 1
#define O_NONBLOCK 04000
#define UI_DEV_CREATE 0x5501
#define UI_SET_EVBIT 0x40045564
#define UI_SET_KEYBIT 0x40045565
#define UI_SET_ABSBIT 0x40045567
#define UI_SET_PROPBIT 0x4004556e
#define EV_SYN 0
#define EV_KEY 1
#define EV_ABS 3
#define BTN_TOUCH 0x14a
#define ABS_X 0
#define ABS_Y 1
#define ABS_MT_SLOT 0x2f
#define ABS_MT_POSITION_X 0x35
#define ABS_MT_POSITION_Y 0x36
#define ABS_MT_TRACKING_ID 0x39
#define INPUT_PROP_DIRECT 1
#define WIDTH 800
#define HEIGHT 480
#define MAX_DEVICES 16

struct uinput_user_dev {
    char name[80];
    unsigned short bustype, vendor, product, version;
    unsigned ff_effects_max;
    int absmax[64], absmin[64], absfuzz[64], absflat[64];
};

struct input_event {
    long sec, usec;
    unsigned short type, code;
    int value;
};

static char names[MAX_DEVICES][32];
static int fds[MAX_DEVICES];
static int devices;
static int tracking;

static int emit(int fd, int type, int code, int value) {
    struct input_event event = {0, 0, (unsigned short)type, (unsigned short)code, value};
    return write(fd, &event, sizeof(event)) == (long)sizeof(event);
}

static int create(const char *name) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) return -1;
    static const int abs_codes[] = {ABS_X, ABS_Y, ABS_MT_SLOT, ABS_MT_POSITION_X,
                                    ABS_MT_POSITION_Y, ABS_MT_TRACKING_ID};
    if (ioctl(fd, UI_SET_EVBIT, EV_SYN) < 0 || ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0 ||
        ioctl(fd, UI_SET_EVBIT, EV_ABS) < 0 || ioctl(fd, UI_SET_KEYBIT, BTN_TOUCH) < 0)
        return -1;
    for (unsigned i = 0; i < sizeof(abs_codes)/sizeof(abs_codes[0]); i++)
        if (ioctl(fd, UI_SET_ABSBIT, abs_codes[i]) < 0) return -1;
    ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT);
    struct uinput_user_dev device;
    char *raw = (char *)&device;
    for (unsigned i = 0; i < sizeof(device); i++) raw[i] = 0;
    snprintf(device.name, sizeof(device.name), "nac-touch-%s", name);
    device.bustype = 6; /* BUS_VIRTUAL */
    device.vendor = 0x4e41;
    device.product = 0x4301;
    device.version = 1;
    device.absmax[ABS_X] = device.absmax[ABS_MT_POSITION_X] = WIDTH - 1;
    device.absmax[ABS_Y] = device.absmax[ABS_MT_POSITION_Y] = HEIGHT - 1;
    device.absmax[ABS_MT_SLOT] = 0;
    device.absmax[ABS_MT_TRACKING_ID] = 65535;
    if (write(fd, &device, sizeof(device)) != (long)sizeof(device)) return -1;
    if (ioctl(fd, UI_DEV_CREATE) < 0) return -1;
    return fd;
}

static int find(const char *name) {
    for (int i = 0; i < devices; i++)
        if (!strcmp(names[i], name)) return fds[i];
    return -1;
}

static int clamp(int value, int limit) {
    return value < 0 ? 0 : value >= limit ? limit - 1 : value;
}

static void position(int fd, int x, int y) {
    x = clamp(x, WIDTH);
    y = clamp(y, HEIGHT);
    emit(fd, EV_ABS, ABS_MT_POSITION_X, x);
    emit(fd, EV_ABS, ABS_MT_POSITION_Y, y);
    emit(fd, EV_ABS, ABS_X, x);
    emit(fd, EV_ABS, ABS_Y, y);
}

static int add(const char *name) {
    if (devices >= MAX_DEVICES) return -1;
    int fd = create(name);
    if (fd < 0) {
        fprintf(stderr, "NAC_TOUCH_CREATE_FAILED=%s\n", name);
        return -1;
    }
    snprintf(names[devices], sizeof(names[devices]), "%s", name);
    fds[devices++] = fd;
    printf("NAC_TOUCH_DEVICE=nac-touch-%s\n", name);
    return fd;
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    for (int i = 1; i < argc; i++)
        if (add(argv[i]) < 0) return 1;
    printf("NAC_TOUCH_READY\n");
    char line[128];
    while (fgets(line, sizeof(line), stdin)) {
        char command = 0, name[32];
        int x = 0, y = 0;
        int fields = sscanf(line, " %c %31s %d %d", &command, name, &x, &y);
        if (fields < 2) continue;
        if (command == 'n') {
            if (find(name) < 0) add(name);
            continue;
        }
        int fd = find(name);
        if (fd < 0) continue;
        if (command == 'd' && fields == 4) {
            emit(fd, EV_ABS, ABS_MT_SLOT, 0);
            emit(fd, EV_ABS, ABS_MT_TRACKING_ID, tracking = (tracking + 1) & 0xffff);
            position(fd, x, y);
            emit(fd, EV_KEY, BTN_TOUCH, 1);
            emit(fd, EV_SYN, 0, 0);
        } else if (command == 'm' && fields == 4) {
            emit(fd, EV_ABS, ABS_MT_SLOT, 0);
            position(fd, x, y);
            emit(fd, EV_SYN, 0, 0);
        } else if (command == 'u') {
            emit(fd, EV_ABS, ABS_MT_SLOT, 0);
            emit(fd, EV_ABS, ABS_MT_TRACKING_ID, -1);
            emit(fd, EV_KEY, BTN_TOUCH, 0);
            emit(fd, EV_SYN, 0, 0);
        }
    }
    return 0;
}
