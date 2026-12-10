#include "runtime.h"

/* Stand-in for the AM/FM tuner middleware (/usr/bin/brsCore,
 * brs-amfmcore.service), which drives the DIRANA3 tuner over I2C and DAB over
 * SPI and cannot run without that hardware.
 *
 * RadioApp's libRadioServicesPlugin.so (ITuner, ITunerExtended) watches
 * com.continental_corporation.DBus.radioservices.RadioMessageService on the
 * system bus. Once the name is owned it calls radioCommand(ay) on
 * /RadioServicesDBusServer (QDBus::NoBlock) and decodes every radioMessage(ay)
 * signal as a QDataStream (big-endian) frame [E0][opcode][int16 total-4][payload].
 * RadioApp only reports businessLogicReady (Frequency/Presets soft keys enabled)
 * once CConfigModule has seen area, AM mix mode, available bands, the four band
 * ranges, the user configuration, the preset list and a station status, and its
 * service trackers (Tuner, TunerExtended, AudioConnect, SoundGenerator,
 * AudioContextProvider) see their bus names owned. The audio ones all name
 * com.contiautomotive.Multimedia.AudioManager (AudioServicePlugin.xml), so this
 * helper owns that too and answers the GENIVI CommandInterface with E_OK and
 * empty lists (pass --no-audio to leave that name alone).
 *
 * It also owns ...radioservices.HwModule and answers GetModuleVersion.
 * libdbus-1 is the firmware's own, loaded with dlopen (dbus 1.8 C API). */
extern int strcmp(const char *, const char *);
extern void *memcpy(void *, const void *, __SIZE_TYPE__);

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
#define DBUS_TYPE_BYTE 'y'

static struct {
    void (*error_init)(DBusError *);
    void *(*bus_get)(int, DBusError *);
    int (*request_name)(void *, const char *, unsigned, DBusError *);
    unsigned (*read_write)(void *, int);
    void *(*pop_message)(void *);
    unsigned (*send)(void *, void *, unsigned *);
    void (*flush)(void *);
    int (*message_type)(void *);
    const char *(*message_path)(void *);
    const char *(*message_interface)(void *);
    const char *(*message_member)(void *);
    void *(*new_return)(void *);
    void *(*new_error)(void *, const char *, const char *);
    void *(*new_signal)(const char *, const char *, const char *);
    unsigned (*append_args)(void *, int, ...);
    void (*iter_init_append)(void *, DBusMessageIter *);
    unsigned (*open_container)(DBusMessageIter *, int, const char *, DBusMessageIter *);
    unsigned (*close_container)(DBusMessageIter *, DBusMessageIter *);
    unsigned (*append_basic)(DBusMessageIter *, int, const void *);
    unsigned (*append_fixed_array)(DBusMessageIter *, int, const void *, int);
    unsigned (*iter_init)(void *, DBusMessageIter *);
    int (*iter_get_arg_type)(DBusMessageIter *);
    int (*iter_get_element_type)(DBusMessageIter *);
    void (*iter_recurse)(DBusMessageIter *, DBusMessageIter *);
    void (*iter_get_fixed_array)(DBusMessageIter *, void *, int *);
    unsigned (*get_unix_fd)(void *, int *);
    void (*unref)(void *);
} dbus;

#define RADIO_NAME "com.continental_corporation.DBus.radioservices.RadioMessageService"
#define RADIO_PATH "/RadioServicesDBusServer"
#define RADIO_IFACE "com.continental_corporation.DBus.RadioMessageInterface"
#define HW_NAME "com.continental_corporation.DBus.radioservices.HwModule"
#define HW_PATH "/ModuleHwInfo"
#define HW_IFACE "com.continental_corporation.DBus.RadioHwModule"
#define AUDIO_NAME "com.contiautomotive.Multimedia.AudioManager"
#define AUDIO_PATH "/com/contiautomotive/Multimedia/AudioManager"
#define AUDIO_IFACE "org.genivi.audiomanager.CommandInterface"
#define INTROSPECTABLE "org.freedesktop.DBus.Introspectable"
#define HW_MODULE_VERSION 0u

#define DTD "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\"\n" \
            " \"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
#define INTROSPECT_IFACE \
    " <interface name=\"" INTROSPECTABLE "\">\n" \
    "  <method name=\"Introspect\"><arg type=\"s\" direction=\"out\"/></method>\n" \
    " </interface>\n"

static const char *const radio_xml =
    DTD "<node>\n"
    " <interface name=\"" RADIO_IFACE "\">\n"
    "  <method name=\"radioCommand\"><arg name=\"command\" type=\"ay\" direction=\"in\"/></method>\n"
    "  <signal name=\"radioMessage\"><arg name=\"message\" type=\"ay\"/></signal>\n"
    "  <signal name=\"radioCommandReply\"><arg type=\"y\"/><arg type=\"u\"/></signal>\n"
    " </interface>\n" INTROSPECT_IFACE "</node>\n";

static const char *const hw_xml =
    DTD "<node>\n"
    " <interface name=\"" HW_IFACE "\">\n"
    "  <method name=\"GetModuleVersion\"><arg type=\"u\" direction=\"out\"/><arg type=\"i\" direction=\"out\"/></method>\n"
    " </interface>\n" INTROSPECT_IFACE "</node>\n";

/* GENIVI AudioManager CommandInterface: every reply starts with an int16
 * am_Error_e (0 = E_OK); lists are returned empty. */
static const struct { const char *name, *in, *reply; } audio_methods[] = {
    {"Connect", "qq", "nq"},
    {"Disconnect", "q", "n"},
    {"SetVolume", "qn", "n"},
    {"VolumeStep", "qn", "n"},
    {"SetSinkMuteState", "qn", "n"},
    {"SetMainSinkSoundProperty", "q(nn)", "n"},
    {"SetMainSourceSoundProperty", "q(nn)", "n"},
    {"SetSystemProperty", "(nn)", "n"},
    {"GetListMainConnections", "", "na(qqqnn)"},
    {"GetListMainSinks", "", "na(qs(nn)nnq)"},
    {"GetListMainSources", "", "na(qs(nn)q)"},
    {"GetListMainSinkSoundProperties", "q", "na(nn)"},
    {"GetListMainSourceSoundProperties", "q", "na(nn)"},
    {"GetListSourceClasses", "", "na(qsa(nn))"},
    {"GetListSinkClasses", "", "na(qsa(nn))"},
    {"GetListSystemProperties", "", "na(nn)"},
    {"GetTimingInformation", "q", "nn"},
};

static char audio_xml[4096];

static void build_audio_xml(void) {
    char *p = audio_xml, *end = audio_xml + sizeof(audio_xml) - 64;
#define ADD(text) do { const char *t_ = (text); while (*t_ && p < end) *p++ = *t_++; } while (0)
    ADD(DTD "<node>\n <interface name=\"" AUDIO_IFACE "\">\n");
    for (unsigned i = 0; i < sizeof(audio_methods) / sizeof(audio_methods[0]); i++) {
        ADD("  <method name=\""); ADD(audio_methods[i].name); ADD("\">");
        /* One arg element per complete type is not needed by Qt for an
         * AbstractInterface proxy; whole signatures keep the XML short. */
        if (*audio_methods[i].in) { ADD("<arg type=\""); ADD(audio_methods[i].in); ADD("\" direction=\"in\"/>"); }
        ADD("<arg type=\""); ADD(audio_methods[i].reply); ADD("\" direction=\"out\"/></method>\n");
    }
    ADD(" </interface>\n" INTROSPECT_IFACE "</node>\n");
#undef ADD
    *p = 0;
}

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
    BIND(message_path, "dbus_message_get_path");
    BIND(message_interface, "dbus_message_get_interface");
    BIND(message_member, "dbus_message_get_member");
    BIND(new_return, "dbus_message_new_method_return");
    BIND(new_error, "dbus_message_new_error");
    BIND(new_signal, "dbus_message_new_signal");
    BIND(append_args, "dbus_message_append_args");
    BIND(iter_init_append, "dbus_message_iter_init_append");
    BIND(open_container, "dbus_message_iter_open_container");
    BIND(close_container, "dbus_message_iter_close_container");
    BIND(append_basic, "dbus_message_iter_append_basic");
    BIND(append_fixed_array, "dbus_message_iter_append_fixed_array");
    BIND(iter_init, "dbus_message_iter_init");
    BIND(iter_get_arg_type, "dbus_message_iter_get_arg_type");
    BIND(iter_get_element_type, "dbus_message_iter_get_element_type");
    BIND(iter_recurse, "dbus_message_iter_recurse");
    BIND(iter_get_fixed_array, "dbus_message_iter_get_fixed_array");
    BIND(get_unix_fd, "dbus_connection_get_unix_fd");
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
    if (*s == 's') {
        const char *empty = "";
        if (!dbus.append_basic(iter, 's', &empty)) return 0;
    } else if (!dbus.append_basic(iter, *s, &zero)) return 0;
    *signature = s + 1;
    return 1;
}

/* ---- Tuner state -------------------------------------------------------- */

/* EBandCommand (switchBand payload, band-range table): 1 MW, 2 LW, 3 FM, 4 DAB.
 * EBandStatus (station status band byte): 1 MW, 2 LW, 3 FM (RadioApp treats
 * 1..2 as AM, 3 as FM, 4..6 as DAB). Frequencies are in kHz. */
#define BAND_MW 1
#define BAND_LW 2
#define BAND_FM 3
#define BAND_DAB 4

static const struct { unsigned bit; int band; int min, max, step; } ranges[] = {
    {0x0001, BAND_FM, 87500, 108000, 100},
    {0x0002, BAND_MW, 531, 1602, 9},
    {0x0004, BAND_LW, 153, 279, 9},
    {0x0020, BAND_DAB, 174928, 239200, 0},
};
#define AVAILABLE_BANDS 0x0007 /* FM, MW, LW (no DAB) */

#define PRESET_COUNT 6
static const struct { int khz; unsigned short pi; const char *ps; } presets[PRESET_COUNT] = {
    {87600, 0xF201, "RADIO 1"}, {90400, 0xF202, "CLASSIC"}, {94100, 0xF203, "JAZZ FM"},
    {98500, 0xF204, "NAC FM"},  {101200, 0xF205, "NEWS"},   {105500, 0xF206, "ROCK FM"},
};
#define PRESET_UID(i) (0x100 + (i))

static int current_band = BAND_FM;
static int current_khz = 98500;
static int fm_khz = 98500, mw_khz = 999, lw_khz = 198;
static int initialised;

/* Station status bitmask (first int32 of 0x11). Plugin side (tunerTuneInformation):
 * 0x4 keeps the frequency, 0x40 the PTY, 0x80 the RDS status, 0x4000 the quality.
 * RadioApp side (CCurrentStationModule, FM band): 0x8 takes the frequency,
 * 0x20 takes IStationStatus::getName() as the PS name, 0x40 the PTY. */
#define MASK_FM 0x000040ECu
#define MASK_AM 0x0000400Cu

typedef struct { unsigned char data[1024]; int size; } Frame;

static void put8(Frame *f, int v) { if (f->size < (int)sizeof(f->data)) f->data[f->size++] = (unsigned char)v; }
static void put16(Frame *f, int v) { put8(f, v >> 8); put8(f, v); }
static void put32(Frame *f, unsigned v) { put16(f, (int)(v >> 16)); put16(f, (int)(v & 0xffff)); }
/* CDBusSerializer::nameDecode: int16 charset, uint8 length, length UTF-8 bytes. */
static void put_name(Frame *f, const char *text) {
    int n = 0;
    while (text && text[n]) n++;
    put16(f, 0);
    put8(f, n);
    for (int i = 0; i < n; i++) put8(f, text[i]);
}
static void begin(Frame *f, int opcode) { f->size = 0; put8(f, 0xE0); put8(f, opcode); put16(f, 0); }

static void *bus;

static void emit(Frame *f) {
    int length = f->size - 4; /* CDBusSerializer::dynamicPayloadAndSendMessage: size - 4 */
    f->data[2] = (unsigned char)(length >> 8);
    f->data[3] = (unsigned char)length;
    void *signal = dbus.new_signal(RADIO_PATH, RADIO_IFACE, "radioMessage");
    if (!signal) return;
    DBusMessageIter iter, array;
    const unsigned char *bytes = f->data;
    dbus.iter_init_append(signal, &iter);
    if (dbus.open_container(&iter, DBUS_TYPE_ARRAY, "y", &array)) {
        dbus.append_fixed_array(&array, DBUS_TYPE_BYTE, &bytes, f->size);
        dbus.close_container(&iter, &array);
    }
    dbus.send(bus, signal, 0);
    dbus.unref(signal);
    printf("NAC_RADIOD_SENT opcode=0x%02x size=%d\n", f->data[1], f->size);
}

static const char *ps_name_for(int khz) {
    for (int i = 0; i < PRESET_COUNT; i++)
        if (presets[i].khz == khz) return presets[i].ps;
    return "";
}
static int preset_index_for(int khz) {
    for (int i = 0; i < PRESET_COUNT; i++)
        if (presets[i].khz == khz) return i;
    return -1;
}
static unsigned short pi_for(int khz) {
    int i = preset_index_for(khz);
    return i >= 0 ? presets[i].pi : 0;
}

/* 0x11 tunerTuneInformation (analog path, band not 4..6). */
static void send_station(void) {
    Frame f;
    int fm = current_band == BAND_FM;
    int preset = fm ? preset_index_for(current_khz) : -1;
    begin(&f, 0x11);
    put32(&f, fm ? MASK_FM : MASK_AM);  /* bitmask */
    put16(&f, fm ? (preset >= 0 ? PRESET_UID(preset) : 0) : 0); /* station UID */
    put8(&f, current_band);              /* EBandStatus */
    put32(&f, (unsigned)current_khz);    /* frequency, kHz (IAnalogStationStatusEx::getFrequency) */
    put32(&f, fm ? pi_for(current_khz) : 0); /* PI (IAnalogStationStatusEx::getPI) */
    put8(&f, 0);                         /* DAB only */
    put_name(&f, fm ? ps_name_for(current_khz) : ""); /* PS name (IStationStatus::getName) */
    put8(&f, fm ? 10 : 0);               /* PTY (mask 0x40); 10 = pop music */
    put8(&f, 0);
    put8(&f, fm ? 1 : 0);                /* RDS status (mask 0x80) */
    put8(&f, 0);                         /* mask 0x100 field */
    put8(&f, 1);                         /* audio type (mask 0x200; 1 when clear) */
    put8(&f, preset >= 0 ? preset : 0xFF); /* preset index, 0xFF = none */
    put8(&f, 0);
    put_name(&f, "");                    /* DAB ensemble name */
    put16(&f, 0);
    put16(&f, 70);                       /* quality (mask 0x4000), read as int8 */
    put_name(&f, "");                    /* DAB short name */
    put8(&f, 0);                         /* mask 0x10000 */
    put8(&f, 0);                         /* mask 0x20000 */
    put16(&f, 0);                        /* mask 0x40000 */
    put8(&f, 0);                         /* mask 0x80000 */
    put16(&f, 0);                        /* IAnalogStationStatusEx last ushort */
    put16(&f, 0);                        /* mask 0x400000 */
    emit(&f);
}

/* 0x43 tunerPresetListStatus -> deserializeListMessages(type 1) ->
 * listContents(EListType 3, items, a, b). */
static void send_presets(void) {
    Frame f;
    begin(&f, 0x43);
    put16(&f, 0);                        /* skipRawData(2) */
    put16(&f, PRESET_COUNT);             /* item count */
    put16(&f, 0);                        /* passed to listContents (a) */
    put16(&f, PRESET_COUNT);             /* passed to listContents (b) */
    for (int i = 0; i < PRESET_COUNT; i++) {
        put16(&f, i);                    /* list index (CListItem index for preset lists) */
        put16(&f, PRESET_UID(i));        /* station UID */
        put8(&f, BAND_FM);               /* EBandStatus */
        put32(&f, presets[i].pi);        /* -> IAnalogStationStatusEx PI */
        put32(&f, (unsigned)presets[i].khz); /* -> IAnalogStationStatusEx frequency */
        put16(&f, 0);                    /* DAB only */
        put8(&f, 0);                     /* DAB only */
        put_name(&f, "");                /* DAB service name */
        put_name(&f, presets[i].ps);     /* analog PS name */
        put8(&f, 10);                    /* PTY */
        put8(&f, 0);
        put8(&f, 0);
        put16(&f, 0x0002);               /* flags: bit 1 -> RDS status */
        put16(&f, 0);
    }
    emit(&f);
}

static void send_all(void) {
    Frame f;
    begin(&f, 0x04); put8(&f, 0); put8(&f, 0); emit(&f);            /* area: AT_AREA_WEUR, DT_AREA_EU */
    begin(&f, 0x09); put8(&f, 0); emit(&f);                         /* AM mixed mode off */
    begin(&f, 0x06); put16(&f, AVAILABLE_BANDS); put8(&f, 0); emit(&f); /* bands; DAB grid only if bit 0x20 */
    for (unsigned i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++) {
        begin(&f, 0x0B);                                              /* band range */
        put16(&f, (int)ranges[i].bit);
        put32(&f, (unsigned)ranges[i].min);
        put32(&f, (unsigned)ranges[i].max);
        put8(&f, ranges[i].step);
        put8(&f, 0);
        emit(&f);
    }
    begin(&f, 0x55);                                                  /* user configuration */
    put8(&f, 1);      /* AF mode, tuner type 1 (AF_ON) */
    put8(&f, 0);      /* skipped */
    put16(&f, 0);     /* announcements filter */
    put8(&f, 1);      /* feature 8 */
    put8(&f, 1);      /* AF mode, tuner type 2 */
    put16(&f, 1);     /* feature 0xC0 */
    emit(&f);
    send_presets();
    begin(&f, 0xA2); put8(&f, 0); emit(&f);                         /* tuner state 0 */
    send_station();
    initialised = 1;
}

static int get16(const unsigned char *p) { return (p[0] << 8) | p[1]; }
static int get32(const unsigned char *p) { return (int)(((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | p[3]); }

static void remember_band_frequency(void) {
    if (current_band == BAND_FM) fm_khz = current_khz;
    else if (current_band == BAND_MW) mw_khz = current_khz;
    else if (current_band == BAND_LW) lw_khz = current_khz;
}

static void tune_khz(int khz) {
    for (unsigned i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++) {
        if (ranges[i].band == BAND_DAB || khz < ranges[i].min || khz > ranges[i].max) continue;
        current_band = ranges[i].band;
        current_khz = khz;
        remember_band_frequency();
        return;
    }
    printf("NAC_RADIOD_TUNE_IGNORED khz=%d\n", khz);
}

static int preset_from_id(int id) {
    if (id >= PRESET_UID(0) && id < PRESET_UID(PRESET_COUNT)) return id - PRESET_UID(0);
    if (id >= 0 && id < PRESET_COUNT) return id;
    return -1;
}

static void radio_command(const unsigned char *cmd, int size) {
    if (size < 4) { printf("NAC_RADIOD_CMD short size=%d\n", size); return; }
    int header = cmd[0], opcode = cmd[1];
    const unsigned char *p = cmd + 4;
    int n = size - 4;
    printf("NAC_RADIOD_CMD header=0x%02x opcode=0x%02x size=%d\n", header, opcode, size);
    if (!initialised || (opcode == 0xB0 && (header == 0xD0 || header == 0xD1))) { send_all(); return; }
    if (header != 0xD0) return; /* extended/AR/DR queries: no answer */
    switch (opcode) {
    case 0x12: /* tune frequency: int32 kHz, int16 0 */
        if (n >= 4) tune_khz(get32(p));
        send_station();
        break;
    case 0x14: /* tune by channel index (DAB): stay where we are */
        send_station();
        break;
    case 0x15: /* tune UID: int16 uid, int8 flag */
    case 0x45: { /* preset recall: int16, int8 */
        int index = n >= 2 ? preset_from_id(get16(p)) : -1;
        if (index < 0 && n >= 3) index = preset_from_id(p[2]);
        if (index >= 0) tune_khz(presets[index].khz);
        else printf("NAC_RADIOD_PRESET_UNKNOWN id=%d\n", n >= 2 ? get16(p) : -1);
        send_station();
        break;
    }
    case 0x10: /* switch band: int8 EBandCommand */
        if (n >= 1) {
            if (p[0] == BAND_FM) { current_band = BAND_FM; current_khz = fm_khz; }
            else if (p[0] == BAND_MW) { current_band = BAND_MW; current_khz = mw_khz; }
            else if (p[0] == BAND_LW) { current_band = BAND_LW; current_khz = lw_khz; }
            else printf("NAC_RADIOD_BAND_UNSUPPORTED band=%d\n", p[0]);
        }
        send_station();
        break;
    case 0x16: { /* search: int8 type, int8 mode, int32, int32 -> one step up */
        for (unsigned i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++) {
            if (ranges[i].band != current_band) continue;
            int next = current_khz + ranges[i].step;
            if (next > ranges[i].max) next = ranges[i].min;
            current_khz = next;
            remember_band_frequency();
        }
        send_station();
        break;
    }
    case 0x0A: /* query band ranges */
        for (unsigned i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++) {
            Frame f;
            begin(&f, 0x0B);
            put16(&f, (int)ranges[i].bit);
            put32(&f, (unsigned)ranges[i].min);
            put32(&f, (unsigned)ranges[i].max);
            put8(&f, ranges[i].step);
            put8(&f, 0);
            emit(&f);
        }
        break;
    default:
        break;
    }
}

/* ---- Method calls ------------------------------------------------------- */

static void *radio_call(void *message, const char *member) {
    void *reply = dbus.new_return(message);
    DBusMessageIter in, bytes;
    const unsigned char *data = 0;
    int size = 0;
    if (!same(member, "radioCommand")) { if (reply) dbus.unref(reply); return 0; }
    /* NoBlock call: the empty reply is discarded by the caller, send it first. */
    if (reply) { dbus.send(bus, reply, 0); dbus.unref(reply); }
    if (dbus.iter_init(message, &in) && dbus.iter_get_arg_type(&in) == DBUS_TYPE_ARRAY &&
        dbus.iter_get_element_type(&in) == DBUS_TYPE_BYTE) {
        dbus.iter_recurse(&in, &bytes);
        dbus.iter_get_fixed_array(&bytes, &data, &size);
    }
    unsigned char copy[512];
    if (size > (int)sizeof(copy)) size = (int)sizeof(copy);
    if (data && size > 0) memcpy(copy, data, (__SIZE_TYPE__)size);
    radio_command(copy, data ? size : 0);
    return (void *)1; /* already answered */
}

static void *audio_call(void *message, const char *member) {
    for (unsigned i = 0; i < sizeof(audio_methods) / sizeof(audio_methods[0]); i++) {
        if (!same(member, audio_methods[i].name)) continue;
        void *reply = dbus.new_return(message);
        DBusMessageIter iter;
        const char *signature = audio_methods[i].reply;
        if (reply) {
            dbus.iter_init_append(reply, &iter);
            while (*signature)
                if (!append_zero(&iter, &signature)) break;
        }
        return reply;
    }
    return 0;
}

static void handle(void *message) {
    const char *path = dbus.message_path(message);
    const char *interface = dbus.message_interface(message);
    const char *member = dbus.message_member(message);
    void *reply = 0;
    if (same(member, "Introspect") && (!interface || same(interface, INTROSPECTABLE))) {
        const char *xml = same(path, RADIO_PATH) ? radio_xml : same(path, HW_PATH) ? hw_xml
                        : same(path, AUDIO_PATH) ? audio_xml
                        : DTD "<node>\n <node name=\"RadioServicesDBusServer\"/>\n <node name=\"ModuleHwInfo\"/>\n</node>\n";
        reply = dbus.new_return(message);
        if (reply) dbus.append_args(reply, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID);
    } else if (same(path, RADIO_PATH) && (!interface || same(interface, RADIO_IFACE))) {
        if (radio_call(message, member)) { dbus.flush(bus); return; }
    } else if (same(path, HW_PATH) && (!interface || same(interface, HW_IFACE)) && same(member, "GetModuleVersion")) {
        unsigned version = HW_MODULE_VERSION;
        int error = 0;
        reply = dbus.new_return(message);
        if (reply) dbus.append_args(reply, 'u', &version, 'i', &error, DBUS_TYPE_INVALID);
    } else if (same(path, AUDIO_PATH) && (!interface || same(interface, AUDIO_IFACE))) {
        reply = audio_call(message, member);
    }
    printf("NAC_RADIOD_CALL=%s %s.%s%s\n", path ? path : "", interface ? interface : "", member ? member : "",
           reply ? "" : " (unknown)");
    if (!reply) reply = dbus.new_error(message, "org.freedesktop.DBus.Error.UnknownMethod", "not provided by nac-radiod");
    if (reply) { dbus.send(bus, reply, 0); dbus.unref(reply); }
    dbus.flush(bus);
}

static void dispatch(void) {
    void *message;
    while ((message = dbus.pop_message(bus))) {
        if (dbus.message_type(message) == DBUS_MESSAGE_TYPE_METHOD_CALL) handle(message);
        dbus.unref(message);
    }
}

struct pollfd { int fd; short events, revents; };
extern int poll(struct pollfd *, unsigned long, int);

static int own(const char *name) {
    DBusError error;
    dbus.error_init(&error);
    int owner = dbus.request_name(bus, name, DBUS_NAME_FLAG_DO_NOT_QUEUE, &error);
    if (owner != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        fprintf(stderr, "NAC_RADIOD_NAME_FAILED=%s %d %s\n", name, owner, error.message ? error.message : "");
        return 0;
    }
    return 1;
}

int main(int argc, char **argv) {
    int audio = 1;
    for (int i = 1; i < argc; i++)
        if (same(argv[i], "--no-audio")) audio = 0;
    setbuf(stdout, NULL);
    if (!load()) {
        fprintf(stderr, "NAC_RADIOD_LIBDBUS_FAILED\n");
        return 1;
    }
    build_audio_xml();
    DBusError error;
    dbus.error_init(&error);
    bus = dbus.bus_get(DBUS_BUS_SYSTEM, &error);
    if (!bus) {
        fprintf(stderr, "NAC_RADIOD_BUS_FAILED=%s\n", error.message ? error.message : "");
        return 1;
    }
    /* AudioManager first: RadioApp's "all services connected" needs both. */
    if (audio && !own(AUDIO_NAME)) audio = 0;
    own(HW_NAME);
    if (!own(RADIO_NAME)) return 1;
    printf("NAC_RADIOD_READY audio=%d fm=%d\n", audio, current_khz);
    for (;;) {
        struct pollfd fds[1];
        int fd = -1;
        if (dbus.get_unix_fd(bus, &fd)) {
            fds[0].fd = fd;
            fds[0].events = 1;
            fds[0].revents = 0;
            poll(fds, 1, 1000);
        }
        if (!dbus.read_write(bus, 0)) break;
        dispatch();
    }
    printf("NAC_RADIOD_DISCONNECTED\n");
    return 0;
}
