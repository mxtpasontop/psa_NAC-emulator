#include "runtime.h"

/* Stand-in for the part of systemd's D-Bus API the UI framework uses.
 *
 * On a unit, HMIMaster's Launcher starts applications by asking systemd to
 * StartUnit("luc@<config>.service"); luc-client.sh then hands <config> to the
 * LUC manager, which starts the services the config lists. The emulator has no
 * systemd, so soft keys that open another application did nothing.
 *
 * This helper owns org.freedesktop.systemd1 on the guest's private bus and
 * answers org.freedesktop.systemd1.Manager.StartUnit/StopUnit/RestartUnit with
 * a job path, as systemd does. For each StartUnit/RestartUnit it runs
 *   /bin/sh <handler> <unit>
 * in the background; the handler (guest/unit-start.sh) decides what to start.
 * It also answers Introspect, which QDBusInterface needs before it will call.
 *
 * libdbus-1 is the firmware's own, loaded with dlopen; the declarations below
 * follow its public C API (dbus 1.8). */
extern int strcmp(const char *, const char *);
extern int snprintf(char *, __SIZE_TYPE__, const char *, ...);
extern int system(const char *);

typedef struct { const char *name, *message; unsigned bits; void *padding; } DBusError;
#define DBUS_BUS_SYSTEM 1
#define DBUS_NAME_FLAG_DO_NOT_QUEUE 4
#define DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER 1
#define DBUS_MESSAGE_TYPE_METHOD_CALL 1
#define DBUS_TYPE_INVALID 0
#define DBUS_TYPE_STRING 's'
#define DBUS_TYPE_OBJECT_PATH 'o'
#define DBUS_TYPE_UINT32 'u'

static struct {
    void (*error_init)(DBusError *);
    unsigned (*error_is_set)(const DBusError *);
    void (*error_free)(DBusError *);
    void *(*bus_get)(int, DBusError *);
    int (*request_name)(void *, const char *, unsigned, DBusError *);
    unsigned (*read_write)(void *, int);
    void *(*pop_message)(void *);
    unsigned (*send)(void *, void *, unsigned *);
    void (*flush)(void *);
    int (*message_type)(void *);
    const char *(*message_interface)(void *);
    const char *(*message_member)(void *);
    const char *(*message_path)(void *);
    unsigned (*get_args)(void *, DBusError *, int, ...);
    void *(*new_return)(void *);
    void *(*new_error)(void *, const char *, const char *);
    void *(*new_signal)(const char *, const char *, const char *);
    unsigned (*append_args)(void *, int, ...);
    void (*unref)(void *);
} dbus;

static const char *const introspection =
    "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\"\n"
    " \"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
    "<node>\n"
    " <interface name=\"org.freedesktop.systemd1.Manager\">\n"
    "  <method name=\"StartUnit\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/>"
    "<arg type=\"o\" direction=\"out\"/></method>\n"
    "  <method name=\"StopUnit\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/>"
    "<arg type=\"o\" direction=\"out\"/></method>\n"
    "  <method name=\"RestartUnit\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/>"
    "<arg type=\"o\" direction=\"out\"/></method>\n"
    "  <method name=\"Subscribe\"/>\n"
    "  <signal name=\"JobRemoved\"><arg type=\"u\"/><arg type=\"o\"/><arg type=\"s\"/><arg type=\"s\"/></signal>\n"
    " </interface>\n"
    " <interface name=\"org.freedesktop.DBus.Introspectable\">\n"
    "  <method name=\"Introspect\"><arg type=\"s\" direction=\"out\"/></method>\n"
    " </interface>\n"
    "</node>\n";

static int load(void) {
    void *library = dlopen("libdbus-1.so.3", RTLD_NOW);
    if (!library) return 0;
#define BIND(field, symbol) if (!(*(void **)&dbus.field = dlsym(library, symbol))) return 0
    BIND(error_init, "dbus_error_init");
    BIND(error_is_set, "dbus_error_is_set");
    BIND(error_free, "dbus_error_free");
    BIND(bus_get, "dbus_bus_get");
    BIND(request_name, "dbus_bus_request_name");
    BIND(read_write, "dbus_connection_read_write");
    BIND(pop_message, "dbus_connection_pop_message");
    BIND(send, "dbus_connection_send");
    BIND(flush, "dbus_connection_flush");
    BIND(message_type, "dbus_message_get_type");
    BIND(message_interface, "dbus_message_get_interface");
    BIND(message_member, "dbus_message_get_member");
    BIND(message_path, "dbus_message_get_path");
    BIND(get_args, "dbus_message_get_args");
    BIND(new_return, "dbus_message_new_method_return");
    BIND(new_error, "dbus_message_new_error");
    BIND(new_signal, "dbus_message_new_signal");
    BIND(append_args, "dbus_message_append_args");
    BIND(unref, "dbus_message_unref");
#undef BIND
    return 1;
}

static int same(const char *a, const char *b) { return a && b && !strcmp(a, b); }

/* Unit names reach a shell command line: allow systemd's unit-name characters only. */
static int valid_unit(const char *name) {
    int n = 0;
    for (; name[n]; n++) {
        char c = name[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '@' || c == '.' || c == '_' || c == '-' || c == ':'))
            return 0;
    }
    return n > 0 && n < 200 && name[0] != '-';
}

static void reply_error(void *connection, void *message, const char *name, const char *text) {
    void *reply = dbus.new_error(message, name, text);
    if (reply) { dbus.send(connection, reply, NULL); dbus.unref(reply); }
}

static void handle(void *connection, void *message, const char *handler, unsigned *jobs) {
    const char *interface = dbus.message_interface(message);
    const char *member = dbus.message_member(message);
    printf("NAC_UNIT_CALL=%s.%s\n", interface ? interface : "", member ? member : "");
    if (same(member, "Introspect") && (!interface || same(interface, "org.freedesktop.DBus.Introspectable"))) {
        void *reply = dbus.new_return(message);
        const char *xml = introspection;
        if (reply && dbus.append_args(reply, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID))
            dbus.send(connection, reply, NULL);
        if (reply) dbus.unref(reply);
        return;
    }
    if (interface && !same(interface, "org.freedesktop.systemd1.Manager")) {
        reply_error(connection, message, "org.freedesktop.DBus.Error.UnknownInterface", "not provided by nac-unitd");
        return;
    }
    if (same(member, "Subscribe")) {
        void *reply = dbus.new_return(message);
        if (reply) { dbus.send(connection, reply, NULL); dbus.unref(reply); }
        return;
    }
    int start = same(member, "StartUnit") || same(member, "RestartUnit");
    if (!start && !same(member, "StopUnit")) {
        reply_error(connection, message, "org.freedesktop.DBus.Error.UnknownMethod", "not provided by nac-unitd");
        return;
    }
    DBusError error;
    const char *unit = NULL, *mode = NULL;
    dbus.error_init(&error);
    if (!dbus.get_args(message, &error, DBUS_TYPE_STRING, &unit, DBUS_TYPE_STRING, &mode, DBUS_TYPE_INVALID) ||
        !valid_unit(unit)) {
        if (dbus.error_is_set(&error)) dbus.error_free(&error);
        reply_error(connection, message, "org.freedesktop.DBus.Error.InvalidArgs", "expected a unit name and a mode");
        return;
    }
    unsigned job = ++*jobs;
    char path[64], command[512];
    snprintf(path, sizeof(path), "/org/freedesktop/systemd1/job/%u", job);
    const char *job_path = path;
    printf("NAC_UNIT_%s=%s job=%u\n", start ? "START" : "STOP", unit, job);
    void *reply = dbus.new_return(message);
    if (reply && dbus.append_args(reply, DBUS_TYPE_OBJECT_PATH, &job_path, DBUS_TYPE_INVALID))
        dbus.send(connection, reply, NULL);
    if (reply) dbus.unref(reply);
    /* Stopping is acknowledged only: applications keep running, which a unit
     * would also do for the LUC boost scopes the framework stops. */
    if (start && snprintf(command, sizeof(command), "/bin/sh %s %s </dev/null >>/tmp/nac-unit-start.log 2>&1 &",
                          handler, unit) < (int)sizeof(command))
        system(command);
    void *signal = dbus.new_signal("/org/freedesktop/systemd1", "org.freedesktop.systemd1.Manager", "JobRemoved");
    const char *result = "done";
    if (signal && dbus.append_args(signal, DBUS_TYPE_UINT32, &job, DBUS_TYPE_OBJECT_PATH, &job_path,
                                   DBUS_TYPE_STRING, &unit, DBUS_TYPE_STRING, &result, DBUS_TYPE_INVALID))
        dbus.send(connection, signal, NULL);
    if (signal) dbus.unref(signal);
    dbus.flush(connection);
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    if (argc != 2 || argv[1][0] != '/') {
        fprintf(stderr, "usage: nac-unitd /path/to/handler.sh\n");
        return 2;
    }
    if (!load()) {
        fprintf(stderr, "NAC_UNITD_LIBDBUS_FAILED\n");
        return 1;
    }
    DBusError error;
    dbus.error_init(&error);
    void *connection = dbus.bus_get(DBUS_BUS_SYSTEM, &error);
    if (!connection) {
        fprintf(stderr, "NAC_UNITD_BUS_FAILED=%s\n", error.message ? error.message : "");
        return 1;
    }
    int owner = dbus.request_name(connection, "org.freedesktop.systemd1", DBUS_NAME_FLAG_DO_NOT_QUEUE, &error);
    if (owner != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        fprintf(stderr, "NAC_UNITD_NAME_FAILED=%d %s\n", owner, error.message ? error.message : "");
        return 1;
    }
    printf("NAC_UNITD_READY\n");
    unsigned jobs = 0;
    while (dbus.read_write(connection, -1)) {
        void *message;
        while ((message = dbus.pop_message(connection))) {
            if (dbus.message_type(message) == DBUS_MESSAGE_TYPE_METHOD_CALL)
                handle(connection, message, argv[1], &jobs);
            dbus.unref(message);
        }
    }
    printf("NAC_UNITD_DISCONNECTED\n");
    return 0;
}
