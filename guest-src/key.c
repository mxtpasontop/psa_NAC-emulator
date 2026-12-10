#include "runtime.h"

/* Hardware keys for the emulator: nac-key <client id> <descriptor>
 *
 * On the unit, the master reads the steering-wheel and front-panel keys from
 * /dev/vuc_key (CommandReader); the emulator has no such device. The master
 * also takes the same commands over D-Bus: org.ovip.uifwk /Public/Broker
 * org.ovip.uifwk.clientbroker.sltForceInputNotification(v client, i descriptor),
 * which the applications' own soft keys use. The descriptor is
 * 0x10000 | flux<<8 | press (Launcher::buildCommandID), e.g. 108549 opens the
 * home menu (INFO_SOFT_KEY_OPEN_CAROUSEL_APPLICATION, short press) and 66309
 * is the MEDIA hard key. The client must be a registered broker id such as
 * the internal application's "-<pid>-1"; it travels as a variant holding the
 * struct (s), which dbus-send cannot build.
 *
 * libdbus-1 is the firmware's own, loaded with dlopen. */
extern long strtol(const char *, char **, int);

typedef struct { const char *name, *message; unsigned bits; void *padding; } DBusError;
/* libdbus's DBusMessageIter is 14 words on 32-bit ARM; reserve more. */
typedef struct { void *words[24]; } DBusMessageIter;
#define DBUS_BUS_SYSTEM 1

static struct {
    void (*error_init)(DBusError *);
    void *(*bus_get)(int, DBusError *);
    void *(*new_call)(const char *, const char *, const char *, const char *);
    void (*iter_init_append)(void *, DBusMessageIter *);
    unsigned (*open_container)(DBusMessageIter *, int, const char *, DBusMessageIter *);
    unsigned (*close_container)(DBusMessageIter *, DBusMessageIter *);
    unsigned (*append_basic)(DBusMessageIter *, int, const void *);
    void (*set_no_reply)(void *, unsigned);
    unsigned (*send)(void *, void *, unsigned *);
    void (*flush)(void *);
    void (*unref)(void *);
} dbus;

static int load(void) {
    void *library = dlopen("libdbus-1.so.3", RTLD_NOW);
    if (!library) return 0;
#define BIND(field, symbol) if (!(*(void **)&dbus.field = dlsym(library, symbol))) return 0
    BIND(error_init, "dbus_error_init");
    BIND(bus_get, "dbus_bus_get");
    BIND(new_call, "dbus_message_new_method_call");
    BIND(iter_init_append, "dbus_message_iter_init_append");
    BIND(open_container, "dbus_message_iter_open_container");
    BIND(close_container, "dbus_message_iter_close_container");
    BIND(append_basic, "dbus_message_iter_append_basic");
    BIND(set_no_reply, "dbus_message_set_no_reply");
    BIND(send, "dbus_connection_send");
    BIND(flush, "dbus_connection_flush");
    BIND(unref, "dbus_message_unref");
#undef BIND
    return 1;
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    if (argc != 3) {
        fprintf(stderr, "usage: nac-key <client id, e.g. -791-1> <descriptor>\n");
        return 2;
    }
    char *end = NULL;
    long descriptor = strtol(argv[2], &end, 0);
    if (!end || *end || descriptor <= 0) {
        fprintf(stderr, "nac-key: bad descriptor %s\n", argv[2]);
        return 2;
    }
    if (!load()) {
        fprintf(stderr, "NAC_KEY_LIBDBUS_FAILED\n");
        return 1;
    }
    DBusError error;
    dbus.error_init(&error);
    void *connection = dbus.bus_get(DBUS_BUS_SYSTEM, &error);
    if (!connection) {
        fprintf(stderr, "NAC_KEY_BUS_FAILED=%s\n", error.message ? error.message : "");
        return 1;
    }
    void *message = dbus.new_call("org.ovip.uifwk", "/Public/Broker", "org.ovip.uifwk.clientbroker",
                                  "sltForceInputNotification");
    if (!message) return 1;
    DBusMessageIter arguments, variant, structure;
    const char *client = argv[1];
    int value = (int)descriptor;
    dbus.iter_init_append(message, &arguments);
    if (!dbus.open_container(&arguments, 'v', "(s)", &variant) ||
        !dbus.open_container(&variant, 'r', NULL, &structure) ||
        !dbus.append_basic(&structure, 's', &client) ||
        !dbus.close_container(&variant, &structure) ||
        !dbus.close_container(&arguments, &variant) ||
        !dbus.append_basic(&arguments, 'i', &value)) {
        fprintf(stderr, "NAC_KEY_MESSAGE_FAILED\n");
        return 1;
    }
    dbus.set_no_reply(message, 1);
    dbus.send(connection, message, NULL);
    dbus.flush(connection);
    dbus.unref(message);
    printf("NAC_KEY_SENT=%d client=%s\n", value, client);
    return 0;
}
