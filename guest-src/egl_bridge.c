/* Adapt Qt 5.5 minimalegl's null native window to a real Mesa pbuffer.
 * This library is opt-in through LD_PRELOAD inside the diagnostic guest. */
extern void *dlsym(void *, const char *);
typedef struct _IO_FILE FILE;
extern FILE *stderr;
extern char *getenv(const char *);
extern void *calloc(__SIZE_TYPE__, __SIZE_TYPE__);
extern int strncmp(const char *, const char *, __SIZE_TYPE__);
extern void free(void *);
extern FILE *fopen(const char *, const char *);
extern int fprintf(FILE *, const char *, ...);
extern int snprintf(char *, __SIZE_TYPE__, const char *, ...);
extern __SIZE_TYPE__ fwrite(const void *, __SIZE_TYPE__, __SIZE_TYPE__, FILE *);
extern int fclose(FILE *);
extern int rename(const char *, const char *);
extern int link(const char *, const char *);
extern int unlink(const char *);
extern int fscanf(FILE *, const char *, ...);
extern unsigned long pthread_self(void);
struct nac_timespec { long sec, nsec; };
extern int clock_gettime(int, struct nac_timespec *);
#define NEXT ((void *)-1)
#define NONE 0x3038

/* This firmware's fontconfig code dereferences the QPA native interface for
 * default hinting. The minimalegl integration returns null. Use Qt 5.5's own
 * default interface object, whose native resource methods return no resource.
 * Its implicit constructor is QObject construction followed by a vptr store
 * on the firmware's 32-bit ARM C++ ABI. */
static void *native_interface_storage[16];
static void *native_interface_fallback;
static int native_interface_once;

static void initialize_native_interface(void) {
    void (*construct_qobject)(void *,void *)=dlsym(NEXT,"_ZN7QObjectC1EPS_");
    void **vtable=dlsym(NEXT,"_ZTV24QPlatformNativeInterface");
    void *screen_resource=dlsym(NEXT,"_ZN24QPlatformNativeInterface23nativeResourceForScreenERK10QByteArrayP7QScreen");
    if (!construct_qobject || !vtable || !screen_resource || vtable[2+14]!=screen_resource)
        return;
    construct_qobject(native_interface_storage,(void *)0);
    native_interface_storage[0]=vtable+2;
    native_interface_fallback=native_interface_storage;
    fprintf(stderr,"NAC_QT_NATIVE_INTERFACE_FALLBACK\n");
}

void *_ZN15QGuiApplication23platformNativeInterfaceEv(void) {
    void *(*native_interface)(void)=dlsym(NEXT,"_ZN15QGuiApplication23platformNativeInterfaceEv");
    void *result=native_interface ? native_interface() : (void *)0;
    if (!result && getenv("NAC_QT_NATIVE_INTERFACE_FALLBACK")) {
        int (*once)(int *,void (*)(void))=dlsym(NEXT,"pthread_once");
        if (once) once(&native_interface_once,initialize_native_interface);
        result=native_interface_fallback;
    }
    return result;
}

unsigned eglChooseConfig(void *display, const int *attributes, void **configs,
                         int size, int *count) {
    unsigned (*choose)(void *, const int *, void **, int, int *) =
        dlsym(NEXT, "eglChooseConfig");
    int adapted[259];
    int n = 0;
    /* Live view: keep an alpha channel so transparent app regions stay
     * transparent when the host stacks the app surfaces. */
    const char *live = getenv("NAC_EGL_LIVE");
    int want_alpha = live && *live, has_alpha = 0;
    if (!choose) return 0;
    if (attributes || want_alpha) {
        while (attributes && attributes[n] != NONE) {
            if (n >= 254) return 0;
            adapted[n] = attributes[n];
            adapted[n+1] = attributes[n+1];
            if (adapted[n] == 0x3033 && (adapted[n+1] & 4))
                adapted[n+1] = (adapted[n+1] & ~4) | 1;
            if (adapted[n] == 0x3021 && want_alpha) {
                if (adapted[n+1] < 8) adapted[n+1] = 8;
                has_alpha = 1;
            }
            n += 2;
        }
        if (want_alpha && !has_alpha) {
            adapted[n++] = 0x3021;
            adapted[n++] = 8;
        }
        adapted[n] = NONE;
    }
    return choose(display, (attributes || want_alpha) ? adapted : attributes, configs, size, count);
}

/* The zone framework's DistriDog watchdog (libZoneManagement) kills any zone
 * client that has not checked in for 20 s. Under TCG the internal application
 * loads its QML groups for longer than that on its main thread, so another
 * app's watchdog killed it with SIGABRT after display-on in every run. Refuse
 * kills issued from libZoneManagement with EPERM: DistriDog then reports
 * "Failed to kill pid" and keeps the client registered, so it recovers once
 * it checks in again. Every other kill passes through. */
typedef struct { const char *dli_fname; void *dli_fbase; const char *dli_sname; void *dli_saddr; } nac_dl_info;
extern int dladdr(const void *, nac_dl_info *);
extern char *strstr(const char *, const char *);
extern int *__errno_location(void);

int kill(int pid, int signal) {
    int (*real)(int, int) = dlsym(NEXT, "kill");
    nac_dl_info info = {0, 0, 0, 0};
    if (pid > 0 && signal != 0 && dladdr(__builtin_return_address(0), &info) &&
        info.dli_fname && strstr(info.dli_fname, "libZoneManagement")) {
        fprintf(stderr, "NAC_DISTRIDOG_KILL_REFUSED=%d signal=%d\n", pid, signal);
        *__errno_location() = 1;  /* EPERM */
        return -1;
    }
    return real ? real(pid, signal) : -1;
}

/* ZoneManager::show() and sanityCheck() arm the item's DistriDog with
 * start(20000, item): the window must swap its first frame within 20 s, or
 * DistriDog::touch() reports inTime FALSE and ZoneManager::align() hides the
 * item again. Under TCG Radio's first main-screen frame takes longer, so its
 * main screen was shown once and immediately removed, and the master fell back
 * to the loading panel. Scale the deadline: NAC_DISTRIDOG_MS (default 600000,
 * 10 minutes) replaces any start() deadline shorter than it. */
void _ZN5uifwk5zones9DistriDog5startEjPv(void *self, unsigned int milliseconds, void *item) {
    void (*real)(void *, unsigned int, void *) = dlsym(NEXT, "_ZN5uifwk5zones9DistriDog5startEjPv");
    const char *configured = getenv("NAC_DISTRIDOG_MS");
    unsigned int scaled = 600000;
    if (configured && *configured) {
        scaled = 0;
        for (const char *c = configured; *c >= '0' && *c <= '9' && scaled < 100000000; c++)
            scaled = scaled * 10 + (unsigned int)(*c - '0');
    }
    if (scaled > milliseconds) {
        static int reported;
        if (!reported) {
            reported = 1;
            fprintf(stderr, "NAC_DISTRIDOG_DEADLINE_SCALED=%u (firmware %u)\n", scaled, milliseconds);
        }
        milliseconds = scaled;
    }
    if (real) real(self, milliseconds, item);
}

static int env_ms(const char *name, int fallback) {
    const char *value = getenv(name);
    if (!value || !*value) return fallback;
    int result = 0;
    for (const char *c = value; *c >= '0' && *c <= '9' && result < 100000000; c++)
        result = result * 10 + (*c - '0');
    return result;
}

static int called_from(const void *address, const char *library) {
    nac_dl_info info = {0, 0, 0, 0};
    return dladdr(address, &info) && info.dli_fname && strstr(info.dli_fname, library);
}

/* Screen auto-close: each app's SMAdaptor::registerScreens() gives its popups
 * ScreenInformation::setTimeout(<ms>) (Media's RADIO-MEDIA OPTIONS panel,
 * MEDIA_0006, gets 60000; Audio's source list, AUDIO_0009, 7000);
 * libHmiScreenManager then closes the screen through sltShownTimeoutExpired.
 * Under TCG a screen can take most of that time just to appear, and even
 * 300000 (the most ScreenInformation accepts) closed panels within minutes.
 * For calls from the applications (not libHmiScreenManager itself):
 *  - 10 s or more becomes NAC_SCREEN_TIMEOUT_MS, default 0: no auto-close
 *    timer at all (hasTimeout() is false); the user closes the screen;
 *  - shorter timeouts are multiplied by NAC_SCREEN_SHORT_FACTOR (default 10,
 *    at most 300000 ms), so info popups still go away by themselves. */
void _ZN5uifwk7screens17ScreenInformation10setTimeoutEi(void *self, int milliseconds) {
    void (*real)(void *, int) = dlsym(NEXT, "_ZN5uifwk7screens17ScreenInformation10setTimeoutEi");
    if (milliseconds > 0 && !called_from(__builtin_return_address(0), "libHmiScreenManager")) {
        int scaled;
        if (milliseconds >= 10000) {
            scaled = env_ms("NAC_SCREEN_TIMEOUT_MS", 0);
        } else {
            long long factor = env_ms("NAC_SCREEN_SHORT_FACTOR", 10);
            scaled = factor * milliseconds > 300000 ? 300000 : (int)(factor * milliseconds);
        }
        if (scaled > 300000) scaled = 300000;
        fprintf(stderr, "NAC_SCREEN_TIMEOUT_SCALED=%d (firmware %d)\n", scaled, milliseconds);
        milliseconds = scaled;
    }
    if (real) real(self, milliseconds);
}
/* Clock ticks: TimeGroup (status bar clock, libInternalApplicationGroupPlugin)
 * and CTimeHandler (standby clock, libHMIInternalApplication) both poll the
 * time with QTimer::start(5000) and emit their change signals on every tick,
 * so the internal application re-rendered every 5 s; each softpipe frame takes
 * about 5 s of emulated CPU, so it never stopped drawing. NAC_CLOCK_TICK_MS
 * (default 60000) replaces those two intervals; the clocks show minutes. */
void _ZN6QTimer5startEi(void *timer, int interval) {
    void (*real)(void *, int) = dlsym(NEXT, "_ZN6QTimer5startEi");
    if (interval == 5000) {
        const void *caller = __builtin_return_address(0);
        if (called_from(caller, "libInternalApplicationGroupPlugin") ||
            called_from(caller, "libHMIInternalApplication")) {
            int scaled = env_ms("NAC_CLOCK_TICK_MS", 60000);
            if (scaled > 0) {
                fprintf(stderr, "NAC_CLOCK_TICK_SCALED=%d (firmware %d)\n", scaled, interval);
                interval = scaled;
            }
        }
    }
    if (real) real(timer, interval);
}

/* Persistence file keys: CPersistence::CKey::getFilePath(char **path,
 * unsigned *size, int *handle) (libHMIUtils) logs "*path" even when the
 * lookup fails, and callers such as Settings' CProfileConfiguration (profile
 * pictures) pass uninitialised stack slots. The emulator has no persistence
 * file storage (pathHandle -6), so the log read a garbage pointer and Settings
 * crashed in LogBuffer::operator<<(char*). Clear the outputs first. */
int _ZN12CPersistence4CKey11getFilePathEPPcPjPi(void *self, char **path, unsigned *size, int *handle) {
    int (*real)(void *, char **, unsigned *, int *) = dlsym(NEXT, "_ZN12CPersistence4CKey11getFilePathEPPcPjPi");
    if (path) *path = 0;
    if (size) *size = 0;
    if (handle) *handle = -1;
    return real ? real(self, path, size, handle) : 0;
}
/* InternetApplication (Menu > Applications, INTERNET_0006SkinLogic.qml): the
 * connected-apps grid shows a button only while
 * InternetApi.features.<x>.available (and is clickable while .enabled). On the
 * unit CarPlayQtService, MirrorLinkDataService and the coding keys feed those;
 * the emulator has none, so the grid was empty. QML reads both through
 * InternetApiFeature::qt_static_metacall via libinternetapi's PLT, and no C++
 * code calls the getters, so report the features in NAC_INTERNET_FEATURES
 * (featureType numbers, default 1,2,3,4,6: Android Auto, CarPlay, browser,
 * MirrorLink, trip computer) as present. 5 Hybrid, 7 Fragrance,
 * 8 Precondition, 9 MultiDrive, 10 Ioniser, 11 IDVR, 12 EcoCoaching,
 * 13-15 Wi-Fi, 16 Baidu. */
static int internet_forced(void *feature) {
    static int (*type)(void *);
    if (!type) type = dlsym(NEXT, "_ZNK18InternetApiFeature11featureTypeEv");
    if (!type) return 0;
    int wanted = type(feature);
    const char *list = getenv("NAC_INTERNET_FEATURES");
    if (!list) list = "1,2,3,4,6";
    int value = 0, digits = 0;
    for (const char *p = list;; p++) {
        if (*p >= '0' && *p <= '9') { value = value * 10 + (*p - '0'); digits = 1; continue; }
        if (digits && value == wanted) return 1;
        value = 0; digits = 0;
        if (!*p) return 0;
    }
}

int _ZNK18InternetApiFeature9availableEv(void *self) {
    int (*real)(void *) = dlsym(NEXT, "_ZNK18InternetApiFeature9availableEv");
    return internet_forced(self) ? 1 : (real ? (real(self) & 0xff) : 0);
}

int _ZNK18InternetApiFeature7enabledEv(void *self) {
    int (*real)(void *) = dlsym(NEXT, "_ZNK18InternetApiFeature7enabledEv");
    return internet_forced(self) ? 1 : (real ? (real(self) & 0xff) : 0);
}
/* Crash report: HMIUtils installs a SIGSEGV handler whose backtrace stops at
 * frames without unwind data. Wrap it and first print the faulting PC and LR
 * with their library and symbol (32-bit ARM ucontext: mcontext from word 5,
 * lr word 22, pc word 23, fault_address word 25). */
struct nac_sigaction {
    void (*handler)(int, void *, void *);
    unsigned long mask[32];
    int flags;
    void (*restorer)(void);
};
#define NAC_SA_SIGINFO 4
static struct nac_sigaction segv_chained;
static int segv_have_chained;

static void describe(const char *label, unsigned long address) {
    nac_dl_info info = {0, 0, 0, 0};
    dladdr((void *)address, &info);
    unsigned long base = (unsigned long)(info.dli_saddr ? info.dli_saddr : info.dli_fbase);
    fprintf(stderr, "NAC_SEGV_%s=%#lx %s %s+%#lx\n", label, address, info.dli_fname ? info.dli_fname : "?",
            info.dli_sname ? info.dli_sname : "", base ? address - base : 0UL);
}

static void segv_report(int signal, void *info, void *context) {
    unsigned long *words = context;
    if (words) {
        fprintf(stderr, "NAC_SEGV fault=%#lx sp=%#lx\n", words[25], words[21]);
        describe("PC", words[23]);
        describe("LR", words[22]);
    }
    if (segv_have_chained) {
        if (segv_chained.flags & NAC_SA_SIGINFO) segv_chained.handler(signal, info, context);
        else ((void (*)(int))segv_chained.handler)(signal);
    }
}

int sigaction(int signal, const struct nac_sigaction *action, struct nac_sigaction *old) {
    int (*real)(int, const struct nac_sigaction *, struct nac_sigaction *) = dlsym(NEXT, "sigaction");
    if (!real) return -1;
    if (signal == 11 && action && (unsigned long)action->handler > 1) {
        struct nac_sigaction mine = *action;
        segv_chained = *action;
        segv_have_chained = 1;
        mine.handler = segv_report;
        mine.flags |= NAC_SA_SIGINFO;
        return real(signal, &mine, old);
    }
    return real(signal, action, old);
}

/* Apps that crash before HMIUtils installs its handler (Climate during start-
 * up) printed only "Segmentation fault". Report those too: at load time, when
 * no SIGSEGV handler exists yet, install segv_report once (SA_RESETHAND: after
 * the report the default action applies and the faulting instruction re-runs
 * and terminates the process as before). HMIUtils' later sigaction() replaces
 * it through the wrapper above. */
#define NAC_SA_RESETHAND 0x80000000
__attribute__((constructor)) static void early_segv_report(void) {
    int (*real)(int, const struct nac_sigaction *, struct nac_sigaction *) = dlsym(NEXT, "sigaction");
    struct nac_sigaction current, mine;
    char *raw = (char *)&mine;
    if (!real || real(11, 0, &current) != 0 || (unsigned long)current.handler > 1) return;
    for (unsigned i = 0; i < sizeof(mine); i++) raw[i] = 0;
    mine.handler = segv_report;
    mine.flags = NAC_SA_SIGINFO | NAC_SA_RESETHAND;
    real(11, &mine, 0);
}
void (*signal(int number, void (*handler)(int)))(int) {
    void (*(*real)(int, void (*)(int)))(int) = dlsym(NEXT, "signal");
    if (number == 11 && (unsigned long)handler > 1) {
        void (*previous)(int) = segv_have_chained && !(segv_chained.flags & NAC_SA_SIGINFO)
            ? (void (*)(int))segv_chained.handler : (void (*)(int))0;
        struct nac_sigaction action;
        char *raw = (char *)&action;
        for (unsigned i = 0; i < sizeof(action); i++) raw[i] = 0;
        action.handler = (void (*)(int, void *, void *))handler;
        action.flags = 0x10000000;  /* SA_RESTART, as glibc's signal() */
        if (sigaction(number, &action, (struct nac_sigaction *)0) != 0) return (void (*)(int))-1;
        return previous;
    }
    return real ? real(number, handler) : (void (*)(int))-1;
}

/* minimalegl's single screen surface, shared by every window of the process. */
static void *screen_surface;
static void *screen_config;

static void *create_pbuffer(void *display, void *config) {
    void *(*create)(void *, void *, const int *) = dlsym(NEXT, "eglCreatePbufferSurface");
    const int size[] = {0x3057,800,0x3056,480,NONE};
    return create ? create(display, config, size) : (void *)0;
}

void *eglCreateWindowSurface(void *display, void *config, void *window, const int *attributes) {
    (void)attributes;
    /* Only minimalegl's absent native window is supported. */
    if (window) return (void *)0;
    void *surface = create_pbuffer(display, config);
    if (surface) {
        if (!screen_surface) {
            screen_surface = surface;
            screen_config = config;
        }
        fprintf(stderr,"NAC_QT_PBUFFER_CREATED=800x480\n");
    }
    return surface;
}

/* ---- Live session: one surface per Qt window (NAC_EGL_LIVE=<prefix>) ----
 *
 * minimalegl hands every window the screen surface and forces every window to
 * full screen. A real unit gives each zone window its own Wayland surface,
 * placed by the compositor. In live mode this bridge restores that model:
 *
 *  - QOpenGLContext::makeCurrent tells which window is about to render; the
 *    eglMakeCurrent that follows gets that window's own pbuffer instead of the
 *    screen surface.
 *  - The size the zone framework asks for (QWindow::setWidth/setHeight) is
 *    kept instead of minimalegl's full-screen geometry, so items lay out as on
 *    a unit and touch coordinates are window-local.
 *  - Each presented window is published as <prefix>.<id>.w: a text header
 *    "NACW1 x y width height visible zone priority order" and, when visible,
 *    width*height top-down RGBA. Position, zone and priority come from the
 *    console logger's /tmp/nac-zones/<surface>.{pos,zone}; the surface name
 *    is the window title the zone framework sets. order is the monotonic time
 *    of the last show or raise. Hiding a window publishes a header only.
 *  - QPlatformScreen::topLevelAt returns the window named in <prefix>.target,
 *    which the host writes before each touch press.
 *
 * Assumes QSG_RENDER_LOOP=basic (windows are shown and rendered on the GUI
 * thread), as every live launch sets. */
struct window_state {
    void *window;            /* QWindow* */
    void *pbuffer;
    int id, visible;
    int want_width, want_height;  /* zone framework's request, 0 = none */
    int width, height;            /* geometry Qt renders at */
    long long order;
    char title[96];
};
#define MAX_WINDOWS 48
static struct window_state windows[MAX_WINDOWS];
static struct window_state screen_window = {0, 0, 0, 1, 0, 0, 800, 480, 0, ""};
static int window_ids;

static const char *live_prefix(void) {
    const char *prefix = getenv("NAC_EGL_LIVE");
    return prefix && *prefix ? prefix : (const char *)0;
}

static long long now_ms(void) {
    struct nac_timespec now = {0, 0};
    clock_gettime(1, &now);  /* CLOCK_MONOTONIC, shared by all processes */
    return (long long)now.sec * 1000 + now.nsec / 1000000;
}

static struct window_state *window_entry(void *window, int create) {
    struct window_state *free_entry = (struct window_state *)0;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (windows[i].window == window) return &windows[i];
        if (!windows[i].window && !free_entry) free_entry = &windows[i];
    }
    if (!create || !free_entry || !window) return (struct window_state *)0;
    free_entry->window = window;
    free_entry->id = ++window_ids;
    free_entry->width = 800;
    free_entry->height = 480;
    return free_entry;
}

static struct window_state *window_for_pbuffer(void *pbuffer) {
    for (int i = 0; pbuffer && i < MAX_WINDOWS; i++)
        if (windows[i].pbuffer == pbuffer) return &windows[i];
    return (struct window_state *)0;
}

static int read_pair(const char *title, const char *kind, int *first, int *second) {
    char path[192];
    if (!title[0] || snprintf(path, sizeof(path), "/tmp/nac-zones/%s.%s", title, kind) >= (int)sizeof(path))
        return 0;
    FILE *file = fopen(path, "r");
    if (!file) return 0;
    int ok = fscanf(file, "%d %d", first, second) == 2;
    fclose(file);
    return ok;
}

/* pixels: bottom-up 800x480 RGBA of the window's pbuffer, or null to publish
 * only the header (hidden window). */
static void publish(struct window_state *w, const unsigned char *pixels) {
    const char *prefix = live_prefix();
    char path[512], temporary[512];
    if (!prefix ||
        snprintf(path, sizeof(path), "%s.%d.w", prefix, w->id) >= (int)sizeof(path) ||
        snprintf(temporary, sizeof(temporary), "%s.%d.part", prefix, w->id) >= (int)sizeof(temporary))
        return;
    int x = 0, y = 0, zone = 0, priority = 0;
    read_pair(w->title, "pos", &x, &y);
    read_pair(w->title, "zone", &zone, &priority);
    int width = w->width > 800 ? 800 : w->width, height = w->height > 480 ? 480 : w->height;
    int visible = pixels && w->visible && width > 0 && height > 0;
    FILE *file = fopen(temporary, "wb");
    if (!file) return;
    int ok = fprintf(file, "NACW1 %d %d %d %d %d %d %d %lld\n", x, y, width, height,
                     visible, zone, priority, w->order) > 0;
    /* The window's top row is GL row height-1 (viewport at the bottom left). */
    for (int row = 0; visible && ok && row < height; row++)
        ok = fwrite(pixels + (height - 1 - row) * 800 * 4, 1, width * 4, file) == (__SIZE_TYPE__)(width * 4);
    if (fclose(file) != 0) ok = 0;
    if (!ok || rename(temporary, path) != 0) unlink(temporary);
}

/* Which QSurface each thread is making current (QOpenGLContext::makeCurrent
 * runs the platform makeCurrent, and so eglMakeCurrent, on the same thread). */
#define SLOTS 16
static struct { unsigned long thread; void *surface; } slots[SLOTS];

static void set_current_surface(void *surface) {
    unsigned long self = pthread_self();
    for (int i = 0; i < SLOTS; i++)
        if (slots[i].thread == self) { slots[i].surface = surface; return; }
    for (int i = 0; i < SLOTS; i++)
        if (__sync_bool_compare_and_swap(&slots[i].thread, 0UL, self)) { slots[i].surface = surface; return; }
}

static void *current_surface(void) {
    unsigned long self = pthread_self();
    for (int i = 0; i < SLOTS; i++)
        if (slots[i].thread == self) return slots[i].surface;
    return (void *)0;
}

_Bool _ZN14QOpenGLContext11makeCurrentEP8QSurface(void *context, void *surface) {
    _Bool (*real)(void *, void *) = dlsym(NEXT, "_ZN14QOpenGLContext11makeCurrentEP8QSurface");
    if (!real) return 0;
    set_current_surface(surface);
    _Bool result = real(context, surface);
    set_current_surface((void *)0);
    return result;
}

unsigned eglMakeCurrent(void *display, void *draw, void *read, void *context) {
    unsigned (*real)(void *, void *, void *, void *) = dlsym(NEXT, "eglMakeCurrent");
    if (!real) return 0;
    void *surface = current_surface();
    if (draw && draw == screen_surface && read == draw && surface && live_prefix()) {
        int (*surface_class)(void *) = dlsym(NEXT, "_ZNK8QSurface12surfaceClassEv");
        /* QWindow derives from QObject (8 bytes on 32-bit ARM), then QSurface. */
        if (surface_class && surface_class(surface) == 0) {
            struct window_state *w = window_entry((char *)surface - 8, 1);
            if (w && !w->pbuffer) w->pbuffer = create_pbuffer(display, screen_config);
            if (w && w->pbuffer) draw = read = w->pbuffer;
        }
    }
    return real(display, draw, read, context);
}

/* minimalegl reports full screen for every window; keep the requested size. */
void _ZN22QWindowSystemInterface20handleGeometryChangeEP7QWindowRK5QRectS4_(void *window, const int *rect, const int *old) {
    void (*real)(void *, const int *, const int *) =
        dlsym(NEXT, "_ZN22QWindowSystemInterface20handleGeometryChangeEP7QWindowRK5QRectS4_");
    if (!real) return;
    int adapted[4];
    struct window_state *w = live_prefix() ? window_entry(window, 1) : (struct window_state *)0;
    if (w && rect) {
        int width = rect[2] - rect[0] + 1, height = rect[3] - rect[1] + 1;
        if (w->want_width > 0 && w->want_width <= 800) width = w->want_width;
        if (w->want_height > 0 && w->want_height <= 480) height = w->want_height;
        adapted[0] = 0; adapted[1] = 0; adapted[2] = width - 1; adapted[3] = height - 1;
        w->width = width;
        w->height = height;
        rect = adapted;
    }
    real(window, rect, old);
}

void _ZN7QWindow8setWidthEi(void *window, int width) {
    void (*real)(void *, int) = dlsym(NEXT, "_ZN7QWindow8setWidthEi");
    struct window_state *w = live_prefix() ? window_entry(window, 1) : (struct window_state *)0;
    if (w) w->want_width = width;
    if (real) real(window, width);
}

void _ZN7QWindow9setHeightEi(void *window, int height) {
    void (*real)(void *, int) = dlsym(NEXT, "_ZN7QWindow9setHeightEi");
    struct window_state *w = live_prefix() ? window_entry(window, 1) : (struct window_state *)0;
    if (w) w->want_height = height;
    if (real) real(window, height);
}

/* QString is one pointer to QArrayData {ref, size, alloc, offset} followed by
 * UTF-16 text at offset bytes from the header. Surface names are ASCII. */
void _ZN7QWindow8setTitleERK7QString(void *window, void *const *title) {
    void (*real)(void *, void *const *) = dlsym(NEXT, "_ZN7QWindow8setTitleERK7QString");
    struct window_state *w = live_prefix() ? window_entry(window, 1) : (struct window_state *)0;
    if (w && title && *title) {
        const int *data = *title;
        const unsigned short *text = (const unsigned short *)((const char *)data + data[3]);
        int length = data[1], n = 0;
        for (; n < length && n < (int)sizeof(w->title) - 1 && text[n] > 32 && text[n] < 127; n++)
            w->title[n] = (char)text[n];
        w->title[n] = 0;
    }
    if (real) real(window, title);
}

static void shown(void *window, int visible) {
    struct window_state *w = live_prefix() ? window_entry(window, 1) : (struct window_state *)0;
    if (!w) return;
    if (visible) {
        if (!w->visible) w->order = now_ms();
        w->visible = 1;
    } else if (w->visible) {
        w->visible = 0;
        publish(w, (const unsigned char *)0);
    }
}

void _ZN7QWindow10setVisibleEb(void *window, _Bool visible) {
    void (*real)(void *, _Bool) = dlsym(NEXT, "_ZN7QWindow10setVisibleEb");
    if (visible) shown(window, 1);
    if (real) real(window, visible);
    if (!visible) shown(window, 0);
}

void _ZN7QWindow4showEv(void *window) {
    void (*real)(void *) = dlsym(NEXT, "_ZN7QWindow4showEv");
    shown(window, 1);
    if (real) real(window);
}

void _ZN7QWindow4hideEv(void *window) {
    void (*real)(void *) = dlsym(NEXT, "_ZN7QWindow4hideEv");
    if (real) real(window);
    shown(window, 0);
}

void _ZN7QWindow5raiseEv(void *window) {
    void (*real)(void *) = dlsym(NEXT, "_ZN7QWindow5raiseEv");
    struct window_state *w = live_prefix() ? window_entry(window, 0) : (struct window_state *)0;
    if (w) w->order = now_ms();
    if (real) real(window);
}

void _ZN7QWindow7destroyEv(void *window) {
    void (*real)(void *) = dlsym(NEXT, "_ZN7QWindow7destroyEv");
    shown(window, 0);
    if (real) real(window);
}

/* Touch presses go to the window the host chose (evdevtouch reports no window,
 * so Qt asks the screen which top-level window is at the point). */
void *_ZNK15QPlatformScreen10topLevelAtERK6QPoint(const void *screen, const int *point) {
    void *(*real)(const void *, const int *) = dlsym(NEXT, "_ZNK15QPlatformScreen10topLevelAtERK6QPoint");
    const char *prefix = live_prefix();
    char path[512];
    int id = 0;
    if (prefix && snprintf(path, sizeof(path), "%s.target", prefix) < (int)sizeof(path)) {
        FILE *file = fopen(path, "r");
        if (file) {
            if (fscanf(file, "%d", &id) != 1) id = 0;
            fclose(file);
        }
        for (int i = 0; id > 0 && i < MAX_WINDOWS; i++)
            if (windows[i].window && windows[i].id == id && windows[i].visible)
                return windows[i].window;
    }
    return real ? real(screen, point) : (void *)0;
}

static int captured_detail;
static unsigned series_count;
static unsigned series_hash;

/* Opt-in history of distinct presented frames. Each new capture whose pixels
 * differ from the previous series entry is hard-linked as <prefix>-NN.ppm,
 * so later renames of the live capture path do not overwrite the history. */
static void record_series(const char *path, const unsigned char *pixels) {
    const char *prefix=getenv("NAC_EGL_CAPTURE_SERIES");
    if (!prefix || !*prefix || series_count>=24) return;
    unsigned hash=2166136261u;
    for (int i=0;i<800*480*4;i+=4)
        hash=((hash^pixels[i])*16777619u^pixels[i+1])*16777619u^pixels[i+2];
    if (series_count && hash==series_hash) return;
    char name[512];
    int length=snprintf(name,sizeof(name),"%s-%02u.ppm",prefix,series_count);
    if (length<0 || length>=(int)sizeof(name) || link(path,name)!=0) return;
    series_hash=hash;
    series_count++;
    fprintf(stderr,"NAC_EGL_SERIES_CAPTURED=%s\n",name);
}

/* Read the presented 800x480 surface as bottom-up RGBA. Returns a calloc'd
 * buffer or null. Preserves the caller's framebuffer and pixel-pack state,
 * including separate read/draw framebuffers in GLES3. */
static unsigned char *read_surface(void *display, void *surface) {
    unsigned (*query)(void *,void *,int,int *)=dlsym(NEXT,"eglQuerySurface");
    void *(*current_surface)(int)=dlsym(NEXT,"eglGetCurrentSurface");
    void (*read_pixels)(int,int,int,int,unsigned,unsigned,void *)=dlsym(NEXT,"glReadPixels");
    void (*get_integer)(unsigned,int *)=dlsym(NEXT,"glGetIntegerv");
    void (*bind_framebuffer)(unsigned,unsigned)=dlsym(NEXT,"glBindFramebuffer");
    void (*bind_buffer)(unsigned,unsigned)=dlsym(NEXT,"glBindBuffer");
    void (*pixel_store)(unsigned,int)=dlsym(NEXT,"glPixelStorei");
    const unsigned char *(*get_string)(unsigned)=dlsym(NEXT,"glGetString");
    int width=0,height=0;
    if (!query || !current_surface || current_surface(0x3059)!=surface ||
        !read_pixels || !get_integer || !bind_framebuffer || !bind_buffer ||
        !pixel_store || !get_string ||
        !query(display,surface,0x3057,&width) || !query(display,surface,0x3056,&height) ||
        width!=800 || height!=480) return (unsigned char *)0;
    const char *version=(const char *)get_string(0x1f02);
    if (!version || strncmp(version,"OpenGL ES ",10)!=0) return (unsigned char *)0;
    int es3=version[10]>='3' && version[10]<='9';
    unsigned char *pixels=calloc(800*480,4);
    if (!pixels) return pixels;
    int framebuffer=0,alignment=4,pack_buffer=0,row_length=0,skip_rows=0,skip_pixels=0;
    unsigned read_target=es3 ? 0x8ca8 : 0x8d40;
    get_integer(es3 ? 0x8caa : 0x8ca6,&framebuffer);
    bind_framebuffer(read_target,0);
    get_integer(0x0d05,&alignment);
    pixel_store(0x0d05,4);
    if (es3) {
        get_integer(0x88ed,&pack_buffer);
        bind_buffer(0x88eb,0);
        get_integer(0x0d02,&row_length);get_integer(0x0d03,&skip_rows);get_integer(0x0d04,&skip_pixels);
        pixel_store(0x0d02,0);pixel_store(0x0d03,0);pixel_store(0x0d04,0);
    }
    read_pixels(0,0,800,480,0x1908,0x1401,pixels);
    if (es3) {
        bind_buffer(0x88eb,(unsigned)pack_buffer);
        pixel_store(0x0d02,row_length);pixel_store(0x0d03,skip_rows);pixel_store(0x0d04,skip_pixels);
    }
    pixel_store(0x0d05,alignment);
    bind_framebuffer(read_target,(unsigned)framebuffer);
    return pixels;
}

/* Opt-in readback of the real presentation surface. Publish complete files by atomic rename.
 * The adapter supports the existing 800x480 diagnostic pbuffer profile only. */
static void capture_surface(void *display, void *surface, const char *path, const char *first_visible) {
    char temporary[512];
    int length=snprintf(temporary,sizeof(temporary),"%s.part",path);
    if (length<0 || length>=(int)sizeof(temporary)) return;
    unsigned char *pixels=read_surface(display,surface);
    if (!pixels) return;
    int has_detail=0;
    for (int i=4;i<800*480*4;i+=4) {
        if (pixels[i]!=pixels[0] || pixels[i+1]!=pixels[1] || pixels[i+2]!=pixels[2]) {
            has_detail=1;
            break;
        }
    }
    if (captured_detail && !has_detail) {
        free(pixels);
        return;
    }
    FILE *file=fopen(temporary,"wb");
    if (file) {
        int ok=fprintf(file,"P6\n800 480\n255\n")>0;
        unsigned char row[800*3];
        for (int y=479;y>=0 && ok;y--) {
            for(int x=0;x<800;x++) {
                unsigned char *pixel=pixels+(y*800+x)*4;
                row[x*3]=pixel[0];row[x*3+1]=pixel[1];row[x*3+2]=pixel[2];
            }
            ok=fwrite(row,1,sizeof(row),file)==sizeof(row);
        }
        if (fclose(file)!=0) ok=0;
        if (ok && rename(temporary,path)==0) {
            if (has_detail && !captured_detail && first_visible && *first_visible && link(path, first_visible) == 0)
                fprintf(stderr,"NAC_EGL_FIRST_VISIBLE_CAPTURED\n");
            if (has_detail) record_series(path,pixels);
            captured_detail=has_detail;
            fprintf(stderr,"NAC_EGL_SWAP_CAPTURE_OK\n");
        }
        else unlink(temporary);
    }
    free(pixels);
}

/* Opt-in profile (NAC_GL_PROFILE=1): where does an app's CPU time go? GL work
 * is timed in thread CPU time per category; every 20 swaps one line compares it
 * with the process CPU time since the previous line:
 *   NAC_PROF pid frames cpu draw upload shader publish swap   (milliseconds)
 * "draw" is glDrawElements, glDrawArrays and glClear (softpipe/llvmpipe rasterize there), "publish" is
 * our own readback + live file write; the rest of cpu is Qt/QML/JS/app logic. */
enum { PROF_DRAW, PROF_UPLOAD, PROF_SHADER, PROF_PUBLISH, PROF_SWAP, PROF_COUNT };
static long long prof_ns[PROF_COUNT];
static int prof_state;  /* 0 unknown, 1 on, 2 off */

static int prof_on(void) {
    if (!prof_state) {
        const char *value=getenv("NAC_GL_PROFILE");
        prof_state=value && *value && *value!='0' ? 1 : 2;
    }
    return prof_state==1;
}

/* With the profile on, log which QML items mark a window dirty in steady state
 * (every dirty item costs a full softpipe frame): one line per dirtyItem()
 * call from 8 minutes after the first, at most 600 per process:
 *   NAC_DIRTY ms= window=<pointer> WxH item=<class> parent=<class> */
static const char *qobject_class(void *object) {
    static const char *(*class_name)(const void *);
    if (!object) return "-";
    if (!class_name) class_name = dlsym(NEXT, "_ZNK11QMetaObject9classNameEv");
    const void *(*meta)(void *) = (const void *(*)(void *))(*(void ***)object)[0];
    const void *meta_object = meta ? meta(object) : 0;
    const char *name = class_name && meta_object ? class_name(meta_object) : 0;
    return name ? name : "?";
}

void _ZN19QQuickWindowPrivate9dirtyItemEP10QQuickItem(void *self, void *item) {
    static void (*real)(void *, void *);
    static void *(*window_of)(const void *), *(*parent_of)(const void *);
    /* QWindow::width()/height() are inline in Qt 5.5; geometry() returns a QRect
     * (x1, y1, x2, y2) through a hidden result pointer passed before this. */
    static void (*geometry_of)(int *, const void *);
    static int logged;
    if (!real) {
        real = dlsym(NEXT, "_ZN19QQuickWindowPrivate9dirtyItemEP10QQuickItem");
        window_of = dlsym(NEXT, "_ZNK10QQuickItem6windowEv");
        parent_of = dlsym(NEXT, "_ZNK10QQuickItem10parentItemEv");
        geometry_of = dlsym(NEXT, "_ZNK7QWindow8geometryEv");
    }
    if (logged < 600 && prof_on() && window_of && geometry_of) {
        void *window = window_of(item);
        int rect[4] = {0, 0, -1, -1};
        if (window) geometry_of(rect, window);
        int width = rect[2]-rect[0]+1, height = rect[3]-rect[1]+1;
        /* Zone windows report a 0x0 geometry (offscreen), so log every window,
         * from 8 minutes after the first call: steady state, not QML loading. */
        static long first_ms;
        struct nac_timespec now;
        clock_gettime(1, &now);
        long ms = now.sec*1000+now.nsec/1000000;
        if (!first_ms) first_ms = ms;
        if (ms-first_ms > 480000) {
            logged++;
            fprintf(stderr, "NAC_DIRTY ms=%ld window=%p %dx%d item=%s parent=%s\n", 
                    now.sec*1000+now.nsec/1000000, window, width, height,
                    qobject_class(item), qobject_class(parent_of ? parent_of(item) : 0));
        }
    }
    if (real) real(self, item);
}

/* Who asks the status bar window to redraw: QQuickWindow::update() callers by
 * library (profile only, at most 400 lines). */
void _ZN12QQuickWindow6updateEv(void *window) {
    static void (*real)(void *);
    static int logged;
    if (!real) real = dlsym(NEXT, "_ZN12QQuickWindow6updateEv");
    if (logged < 400 && prof_on()) {
        nac_dl_info info = {0, 0, 0, 0};
        const void *caller = __builtin_return_address(0);
        struct nac_timespec now;
        clock_gettime(1, &now);
        logged++;
        dladdr(caller, &info);
        fprintf(stderr, "NAC_UPDATE ms=%ld window=%p caller=%s+0x%lx sym=%s\n", now.sec*1000+now.nsec/1000000, window,
                info.dli_fname ? info.dli_fname : "?", (unsigned long)((const char *)caller-(const char *)info.dli_fbase),
                info.dli_sname ? info.dli_sname : "?");
    }
    if (real) real(window);
}

static long long cpu_ns(int clock) {
    struct nac_timespec now;
    clock_gettime(clock,&now);  /* 2 PROCESS_CPUTIME, 3 THREAD_CPUTIME */
    return (long long)now.sec*1000000000LL+now.nsec;
}

#define PROF_CALL(category, call) do { \
    if (prof_on()) { long long prof_start=cpu_ns(3); call; \
        __sync_fetch_and_add(&prof_ns[category], cpu_ns(3)-prof_start); } \
    else { call; } } while (0)

static void prof_frame(void) {
    static unsigned frames;
    static long long last_cpu;
    if (!prof_on() || ++frames%20) return;
    long long cpu=cpu_ns(2), ms[PROF_COUNT];
    for (int i=0;i<PROF_COUNT;i++) ms[i]=__sync_lock_test_and_set(&prof_ns[i],0)/1000000;
    extern int getpid(void);
    fprintf(stderr,"NAC_PROF pid=%d frames=%u cpu=%lld draw=%lld upload=%lld shader=%lld publish=%lld swap=%lld\n",
            getpid(),frames,(cpu-last_cpu)/1000000,ms[PROF_DRAW],ms[PROF_UPLOAD],ms[PROF_SHADER],
            ms[PROF_PUBLISH],ms[PROF_SWAP]);
    last_cpu=cpu;
}

#define GL_FORWARD(name, category, params, args) \
    void name params { \
        static void (*real) params; \
        if (!real) real=dlsym(NEXT,#name); \
        if (real) PROF_CALL(category, real args); \
    }
GL_FORWARD(glDrawElements, PROF_DRAW, (unsigned mode, int count, unsigned type, const void *indices), (mode,count,type,indices))
GL_FORWARD(glDrawArrays, PROF_DRAW, (unsigned mode, int first, int count), (mode,first,count))
GL_FORWARD(glClear, PROF_DRAW, (unsigned mask), (mask))
GL_FORWARD(glTexImage2D, PROF_UPLOAD, (unsigned target, int level, int internal, int width, int height, int border,
           unsigned format, unsigned type, const void *pixels), (target,level,internal,width,height,border,format,type,pixels))
GL_FORWARD(glTexSubImage2D, PROF_UPLOAD, (unsigned target, int level, int x, int y, int width, int height,
           unsigned format, unsigned type, const void *pixels), (target,level,x,y,width,height,format,type,pixels))
GL_FORWARD(glCompileShader, PROF_SHADER, (unsigned shader), (shader))
GL_FORWARD(glLinkProgram, PROF_SHADER, (unsigned program), (program))

static unsigned real_swap(void *display, void *surface) {
    static unsigned (*swap)(void *,void *);
    if (!swap) swap=dlsym(NEXT,"eglSwapBuffers");
    unsigned result=0;
    if (swap) PROF_CALL(PROF_SWAP, result=swap(display,surface));
    prof_frame();
    return result;
}

unsigned eglSwapBuffers(void *display, void *surface) {
    const char *path=getenv("NAC_EGL_CAPTURE");
    static unsigned swaps;
    static int capture_busy;
    static int live_busy;
    long long publish_start=prof_on() ? cpu_ns(3) : 0;
    if (live_prefix() && surface && surface==screen_surface) {
        /* Present the window whose own pbuffer is current; a frame drawn on
         * the shared screen surface (no window known) is published as a
         * full-screen layer with id 0. */
        void *(*get_current)(int)=dlsym(NEXT,"eglGetCurrentSurface");
        void *drawn=get_current ? get_current(0x3059) : (void *)0;
        struct window_state *w=window_for_pbuffer(drawn);
        if (w) surface=drawn;
        else if (drawn==screen_surface) w=&screen_window;
        if (w && !__sync_lock_test_and_set(&live_busy,1)) {
            unsigned char *pixels=read_surface(display,surface);
            if (pixels) {
                if (w==&screen_window) w->visible=1;
                else if (!w->visible) {
                    /* Shown without passing our show hooks (e.g. inside Qt). */
                    unsigned char (*is_visible)(void *)=dlsym(NEXT,"_ZNK7QWindow9isVisibleEv");
                    if (is_visible && is_visible(w->window)) { w->visible=1; w->order=now_ms(); }
                }
                publish(w,pixels);
                free(pixels);
            }
            __sync_lock_release(&live_busy);
        }
    }
    if (path && *path) {
        unsigned count=__sync_add_and_fetch(&swaps,1);
        if (!__sync_lock_test_and_set(&capture_busy,1)) {
            const char *first_visible=getenv("NAC_EGL_CAPTURE_FIRST_VISIBLE");
            if (count<=6 || count%30==0 || (first_visible && *first_visible && !captured_detail))
                capture_surface(display,surface,path,first_visible);
            __sync_lock_release(&capture_busy);
        }
    }
    if (publish_start) __sync_fetch_and_add(&prof_ns[PROF_PUBLISH], cpu_ns(3)-publish_start);
    return real_swap(display,surface);
}
