#include "runtime.h"

/* Stand-in for the vehicle SensorFramework service (/usr/bin/SensorFramework,
 * ovip-core-ssw-sensorframework.service), which needs the gyro, CAN and GNSS
 * hardware.
 *
 * DriveApplication and ClimateApplication ask SensorFwkRegistry, once in their
 * logic's constructor, whether com.contiautomotive.sensor is owned on the
 * system bus (ServiceWatcher::isAlive). Only then do they fill their
 * S<App>AppLogicIF table of business-app pointers; otherwise the HMI built next
 * dereferences a NULL entry (Drive: CHMIPASAdaptor ctor, the CityPark app).
 *
 * This helper owns the name and answers com.contiautomotive.sensor.ISensorServer
 * on /com/contiautomotive/sensor with empty results (no signals, no sensors,
 * driving state 0), so later proxy calls return at once instead of timing out.
 * libdbus-1 is the firmware's own, loaded with dlopen (dbus 1.8 C API). */
extern int strcmp(const char *, const char *);

typedef struct { const char *name, *message; unsigned bits; void *padding; } DBusError;
typedef struct { void *words[24]; } DBusMessageIter;
#define DBUS_BUS_SYSTEM 1
#define DBUS_NAME_FLAG_DO_NOT_QUEUE 4
#define DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER 1
#define DBUS_MESSAGE_TYPE_METHOD_CALL 1
#define DBUS_TYPE_INVALID 0
#define DBUS_TYPE_STRING 's'
#define DBUS_TYPE_ARRAY 'a'
#define DBUS_TYPE_STRUCT 'r'

static struct {
    void (*error_init)(DBusError *);
    void *(*bus_get)(int, DBusError *);
    int (*request_name)(void *, const char *, unsigned, DBusError *);
    unsigned (*read_write)(void *, int);
    void *(*pop_message)(void *);
    unsigned (*send)(void *, void *, unsigned *);
    void (*flush)(void *);
    int (*message_type)(void *);
    const char *(*message_interface)(void *);
    const char *(*message_member)(void *);
    void *(*new_return)(void *);
    void *(*new_error)(void *, const char *, const char *);
    unsigned (*append_args)(void *, int, ...);
    void (*iter_init_append)(void *, DBusMessageIter *);
    unsigned (*open_container)(DBusMessageIter *, int, const char *, DBusMessageIter *);
    unsigned (*close_container)(DBusMessageIter *, DBusMessageIter *);
    unsigned (*append_basic)(DBusMessageIter *, int, const void *);
    unsigned (*iter_init)(void *, DBusMessageIter *);
    int (*iter_get_arg_type)(DBusMessageIter *);
    void (*iter_recurse)(DBusMessageIter *, DBusMessageIter *);
    void (*iter_get_basic)(DBusMessageIter *, void *);
    unsigned (*iter_next)(DBusMessageIter *);
    void *(*server_listen)(const char *, DBusError *);
    void (*server_set_new_connection)(void *, void (*)(void *, void *, void *), void *, void *);
    unsigned (*server_set_watch_functions)(void *, unsigned (*)(void *, void *), void (*)(void *, void *),
                                           void (*)(void *, void *), void *, void *);
    void *(*connection_ref)(void *);
    void (*connection_unref)(void *);
    void (*set_unix_user_function)(void *, unsigned (*)(void *, unsigned long, void *), void *, void *);
    void (*set_allow_anonymous)(void *, unsigned);
    unsigned (*get_is_connected)(void *);
    unsigned (*get_unix_fd)(void *, int *);
    int (*watch_get_fd)(void *);
    unsigned (*watch_get_flags)(void *);
    unsigned (*watch_get_enabled)(void *);
    unsigned (*watch_handle)(void *, unsigned);
    void (*unref)(void *);
} dbus;

#define SERVER "com.contiautomotive.sensor.ISensorServer"
#define CONNECTION "com.contiautomotive.sensor.ISensorConnection"
/* The real service listens on unix:path=/tmp/ovip-SensorServer<n> (GDBus server). */
#define PEER_ADDRESS "unix:abstract=ovip-SensorServer1"

/* Methods and their reply signatures (from the SensorFramework binary). */
static const struct { const char *name, *reply; } methods[] = {
    {"getSignals", "a(iiay)"},   {"setSignals", ""},       {"getHistory", "a(iiay)"},
    {"registerFor", ""},         {"unRegisterFor", ""},    {"getSensorInfo", "(iiiiqi)"},
    {"getSensorList", "ai"},     {"getDrivingState", "y"}, {"getCanVersion", "u"},
    {"getControllerList", "ai"},
};

static const char *const introspection =
    "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\"\n"
    " \"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
    "<node>\n"
    " <interface name=\"" SERVER "\">\n"
    "  <method name=\"getSignals\"><arg type=\"ai\" direction=\"in\"/><arg type=\"a(iiay)\" direction=\"out\"/></method>\n"
    "  <method name=\"setSignals\"><arg type=\"a(iiay)\" direction=\"in\"/></method>\n"
    "  <method name=\"getHistory\"><arg type=\"i\" direction=\"in\"/><arg type=\"a(iiay)\" direction=\"out\"/></method>\n"
    "  <method name=\"registerFor\"><arg type=\"ai\" direction=\"in\"/></method>\n"
    "  <method name=\"unRegisterFor\"><arg type=\"ai\" direction=\"in\"/></method>\n"
    "  <method name=\"getSensorInfo\"><arg type=\"i\" direction=\"in\"/><arg type=\"(iiiiqi)\" direction=\"out\"/></method>\n"
    "  <method name=\"getSensorList\"><arg type=\"i\" direction=\"in\"/><arg type=\"ai\" direction=\"out\"/></method>\n"
    "  <method name=\"getDrivingState\"><arg type=\"y\" direction=\"out\"/></method>\n"
    "  <method name=\"getCanVersion\"><arg type=\"u\" direction=\"out\"/></method>\n"
    "  <method name=\"getControllerList\"><arg type=\"ai\" direction=\"out\"/></method>\n"
    "  <signal name=\"newSignalNotification\"><arg type=\"a(iiay)\"/></signal>\n"
    "  <signal name=\"sensorStateChanged\"><arg type=\"i\"/><arg type=\"i\"/></signal>\n"
    "  <signal name=\"drivingStateChanged\"><arg type=\"y\"/></signal>\n"
    " </interface>\n"
    " <interface name=\"com.contiautomotive.sensor.ISensorConnection\">\n"
    "  <method name=\"getSockAddress\"><arg name=\"socketAddress\" type=\"s\" direction=\"out\"/></method>\n"
    "  <method name=\"getGNSSSockAddress\"><arg type=\"s\" direction=\"out\"/><arg type=\"s\" direction=\"out\"/></method>\n"
    "  <method name=\"getSNSSockAddress\"><arg type=\"s\" direction=\"out\"/><arg type=\"s\" direction=\"out\"/></method>\n"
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
    BIND(bus_get, "dbus_bus_get");
    BIND(request_name, "dbus_bus_request_name");
    BIND(read_write, "dbus_connection_read_write");
    BIND(pop_message, "dbus_connection_pop_message");
    BIND(send, "dbus_connection_send");
    BIND(flush, "dbus_connection_flush");
    BIND(message_type, "dbus_message_get_type");
    BIND(message_interface, "dbus_message_get_interface");
    BIND(message_member, "dbus_message_get_member");
    BIND(new_return, "dbus_message_new_method_return");
    BIND(new_error, "dbus_message_new_error");
    BIND(append_args, "dbus_message_append_args");
    BIND(iter_init_append, "dbus_message_iter_init_append");
    BIND(open_container, "dbus_message_iter_open_container");
    BIND(close_container, "dbus_message_iter_close_container");
    BIND(append_basic, "dbus_message_iter_append_basic");
    BIND(iter_init, "dbus_message_iter_init");
    BIND(iter_get_arg_type, "dbus_message_iter_get_arg_type");
    BIND(iter_recurse, "dbus_message_iter_recurse");
    BIND(iter_get_basic, "dbus_message_iter_get_basic");
    BIND(iter_next, "dbus_message_iter_next");
    BIND(server_listen, "dbus_server_listen");
    BIND(server_set_new_connection, "dbus_server_set_new_connection_function");
    BIND(server_set_watch_functions, "dbus_server_set_watch_functions");
    BIND(connection_ref, "dbus_connection_ref");
    BIND(connection_unref, "dbus_connection_unref");
    BIND(set_unix_user_function, "dbus_connection_set_unix_user_function");
    BIND(set_allow_anonymous, "dbus_connection_set_allow_anonymous");
    BIND(get_is_connected, "dbus_connection_get_is_connected");
    BIND(get_unix_fd, "dbus_connection_get_unix_fd");
    BIND(watch_get_fd, "dbus_watch_get_unix_fd");
    BIND(watch_get_flags, "dbus_watch_get_flags");
    BIND(watch_get_enabled, "dbus_watch_get_enabled");
    BIND(watch_handle, "dbus_watch_handle");
    BIND(unref, "dbus_message_unref");
#undef BIND
    return 1;
}

static int same(const char *a, const char *b) { return a && b && !strcmp(a, b); }

/* Append an empty/zero value of the single complete type at *signature and
 * advance past it: arrays are empty, structs hold zeros, basics are 0. */
static int append_zero(DBusMessageIter *iter, const char **signature) {
    const char *s = *signature;
    if (*s == 'a') {
        /* Element type: the complete type after 'a'. */
        const char *end = s + 1;
        int depth = 0;
        do {
            if (*end == '(') depth++;
            else if (*end == ')') depth--;
            else if (*end == 'a') { end++; continue; }
            end++;
        } while (depth > 0 && *end);
        char element[32];
        int n = (int)(end - (s + 1));
        if (n <= 0 || n >= (int)sizeof(element)) return 0;
        for (int i = 0; i < n; i++) element[i] = s[1 + i];
        element[n] = 0;
        DBusMessageIter sub;
        if (!dbus.open_container(iter, DBUS_TYPE_ARRAY, element, &sub) || !dbus.close_container(iter, &sub)) return 0;
        *signature = end;
        return 1;
    }
    if (*s == '(') {
        DBusMessageIter sub;
        if (!dbus.open_container(iter, DBUS_TYPE_STRUCT, 0, &sub)) return 0;
        s++;
        while (*s && *s != ')')
            if (!append_zero(&sub, &s)) return 0;
        if (*s != ')' || !dbus.close_container(iter, &sub)) return 0;
        *signature = s + 1;
        return 1;
    }
    unsigned long long zero = 0;
    if (!dbus.append_basic(iter, *s, &zero)) return 0;
    *signature = s + 1;
    return 1;
}

/* getSignals(ai ids) / getHistory(i id): the clients read the entries back
 * without checking for an empty list (DriveApplication's MMS data provider
 * takes the last one), so answer one (id, status 0, 8 zero bytes) entry per
 * requested id, as the real service reports a signal that has no value yet. */
static void append_signal(DBusMessageIter *array, int id) {
    DBusMessageIter entry, bytes;
    int status = 0;
    unsigned char zero = 0;
    if (!dbus.open_container(array, DBUS_TYPE_STRUCT, 0, &entry)) return;
    dbus.append_basic(&entry, 'i', &id);
    dbus.append_basic(&entry, 'i', &status);
    if (dbus.open_container(&entry, DBUS_TYPE_ARRAY, "y", &bytes)) {
        for (int i = 0; i < 8; i++) dbus.append_basic(&bytes, 'y', &zero);
        dbus.close_container(&entry, &bytes);
    }
    dbus.close_container(array, &entry);
}

static void *signal_reply(void *message) {
    void *reply = dbus.new_return(message);
    DBusMessageIter in, ids, out, array;
    if (!reply) return 0;
    dbus.iter_init_append(reply, &out);
    if (!dbus.open_container(&out, DBUS_TYPE_ARRAY, "(iiay)", &array)) return reply;
    if (dbus.iter_init(message, &in)) {
        if (dbus.iter_get_arg_type(&in) == 'i') {
            int id = 0;
            dbus.iter_get_basic(&in, &id);
            append_signal(&array, id);
        } else if (dbus.iter_get_arg_type(&in) == DBUS_TYPE_ARRAY) {
            int count = 0;
            dbus.iter_recurse(&in, &ids);
            while (dbus.iter_get_arg_type(&ids) == 'i' && count++ < 512) {
                int id = 0;
                dbus.iter_get_basic(&ids, &id);
                append_signal(&array, id);
                dbus.iter_next(&ids);
            }
        }
    }
    dbus.close_container(&out, &array);
    return reply;
}

static void handle(void *connection, void *message) {
    const char *interface = dbus.message_interface(message);
    const char *member = dbus.message_member(message);
    void *reply = 0;
    if (same(member, "Introspect") && (!interface || same(interface, "org.freedesktop.DBus.Introspectable"))) {
        reply = dbus.new_return(message);
        const char *xml = introspection;
        if (reply) dbus.append_args(reply, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID);
    } else if ((!interface || same(interface, CONNECTION)) && same(member, "getSockAddress")) {
        /* The client connects to this address with QDBusConnection::connectToPeer
         * and makes its ISensorServer calls there (path /com/contiautomotive/sensorserver). */
        reply = dbus.new_return(message);
        const char *address = PEER_ADDRESS;
        if (reply) dbus.append_args(reply, DBUS_TYPE_STRING, &address, DBUS_TYPE_INVALID);
    } else if ((!interface || same(interface, CONNECTION)) &&
               (same(member, "getGNSSSockAddress") || same(member, "getSNSSockAddress"))) {
        reply = dbus.new_return(message);
        const char *none = "";
        if (reply) dbus.append_args(reply, DBUS_TYPE_STRING, &none, DBUS_TYPE_STRING, &none, DBUS_TYPE_INVALID);    } else if ((!interface || same(interface, SERVER)) && (same(member, "getSignals") || same(member, "getHistory"))) {
        reply = signal_reply(message);
    } else if (!interface || same(interface, SERVER)) {
        for (unsigned i = 0; i < sizeof(methods) / sizeof(methods[0]); i++) {
            if (!same(member, methods[i].name)) continue;
            reply = dbus.new_return(message);
            DBusMessageIter iter;
            const char *signature = methods[i].reply;
            if (reply) {
                dbus.iter_init_append(reply, &iter);
                while (*signature)
                    if (!append_zero(&iter, &signature)) break;
            }
            break;
        }
    }
    printf("NAC_SENSOR_CALL=%s.%s%s\n", interface ? interface : "", member ? member : "", reply ? "" : " (unknown)");
    if (!reply) reply = dbus.new_error(message, "org.freedesktop.DBus.Error.UnknownMethod", "not provided by nac-sensord");
    if (reply) { dbus.send(connection, reply, 0); dbus.unref(reply); }
    dbus.flush(connection);
}

/* Peer-to-peer server: libdbus needs watch callbacks for the listening socket;
 * accepted peers are driven with dbus_connection_read_write(peer, 0). */
struct pollfd { int fd; short events, revents; };
extern int poll(struct pollfd *, unsigned long, int);
#define MAX_WATCHES 8
#define MAX_PEERS 32
static void *watches[MAX_WATCHES];
static void *peers[MAX_PEERS];

static unsigned add_watch(void *watch, void *data) {
    (void)data;
    for (int i = 0; i < MAX_WATCHES; i++)
        if (!watches[i]) { watches[i] = watch; return 1; }
    return 0;
}
static void remove_watch(void *watch, void *data) {
    (void)data;
    for (int i = 0; i < MAX_WATCHES; i++)
        if (watches[i] == watch) watches[i] = 0;
}
static void toggle_watch(void *watch, void *data) { (void)watch; (void)data; }
static unsigned allow_any_user(void *connection, unsigned long uid, void *data) {
    (void)connection; (void)uid; (void)data;
    return 1;
}
static void new_peer(void *server, void *connection, void *data) {
    (void)server; (void)data;
    for (int i = 0; i < MAX_PEERS; i++) {
        if (peers[i]) continue;
        peers[i] = dbus.connection_ref(connection);
        dbus.set_unix_user_function(connection, allow_any_user, 0, 0);
        dbus.set_allow_anonymous(connection, 1);
        printf("NAC_SENSORD_PEER=%d\n", i);
        return;
    }
    printf("NAC_SENSORD_PEER_REFUSED\n");
}

static void dispatch(void *connection) {
    void *message;
    while ((message = dbus.pop_message(connection))) {
        if (dbus.message_type(message) == DBUS_MESSAGE_TYPE_METHOD_CALL) handle(connection, message);
        dbus.unref(message);
    }
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    setbuf(stdout, NULL);
    if (!load()) {
        fprintf(stderr, "NAC_SENSORD_LIBDBUS_FAILED\n");
        return 1;
    }
    DBusError error;
    dbus.error_init(&error);
    void *server = dbus.server_listen(PEER_ADDRESS, &error);
    if (!server) {
        fprintf(stderr, "NAC_SENSORD_LISTEN_FAILED=%s\n", error.message ? error.message : "");
        return 1;
    }
    dbus.server_set_new_connection(server, new_peer, 0, 0);
    dbus.server_set_watch_functions(server, add_watch, remove_watch, toggle_watch, 0, 0);
    dbus.error_init(&error);
    void *connection = dbus.bus_get(DBUS_BUS_SYSTEM, &error);
    if (!connection) {
        fprintf(stderr, "NAC_SENSORD_BUS_FAILED=%s\n", error.message ? error.message : "");
        return 1;
    }
    int owner = dbus.request_name(connection, "com.contiautomotive.sensor", DBUS_NAME_FLAG_DO_NOT_QUEUE, &error);
    if (owner != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        fprintf(stderr, "NAC_SENSORD_NAME_FAILED=%d %s\n", owner, error.message ? error.message : "");
        return 1;
    }
    printf("NAC_SENSORD_READY peer=%s\n", PEER_ADDRESS);
    for (;;) {
        struct pollfd fds[1 + MAX_WATCHES + MAX_PEERS];
        void *owners[1 + MAX_WATCHES + MAX_PEERS];
        int count = 0, fd = -1;
        if (dbus.get_unix_fd(connection, &fd)) { fds[count].fd = fd; fds[count].events = 1; owners[count++] = 0; }
        for (int i = 0; i < MAX_WATCHES; i++) {
            if (!watches[i] || !dbus.watch_get_enabled(watches[i])) continue;
            unsigned flags = dbus.watch_get_flags(watches[i]);
            fds[count].fd = dbus.watch_get_fd(watches[i]);
            fds[count].events = (short)(((flags & 1) ? 1 : 0) | ((flags & 2) ? 4 : 0));
            owners[count++] = watches[i];
        }
        for (int i = 0; i < MAX_PEERS; i++)
            if (peers[i] && dbus.get_unix_fd(peers[i], &fd)) { fds[count].fd = fd; fds[count].events = 1; owners[count++] = 0; }
        for (int i = 0; i < count; i++) fds[i].revents = 0;
        poll(fds, (unsigned long)count, 1000);
        for (int i = 0; i < count; i++) {
            if (!owners[i] || !fds[i].revents) continue;
            unsigned flags = ((fds[i].revents & 1) ? 1 : 0) | ((fds[i].revents & 4) ? 2 : 0) |
                             ((fds[i].revents & 8) ? 4 : 0) | ((fds[i].revents & 16) ? 8 : 0);
            dbus.watch_handle(owners[i], flags);
        }
        if (!dbus.read_write(connection, 0)) break;
        dispatch(connection);
        for (int i = 0; i < MAX_PEERS; i++) {
            if (!peers[i]) continue;
            dbus.read_write(peers[i], 0);
            dispatch(peers[i]);
            if (!dbus.get_is_connected(peers[i])) {
                dbus.connection_unref(peers[i]);
                peers[i] = 0;
                printf("NAC_SENSORD_PEER_GONE=%d\n", i);
            }
        }
    }
    printf("NAC_SENSORD_DISCONNECTED\n");
    return 0;
}