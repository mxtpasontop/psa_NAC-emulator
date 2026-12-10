/* LD_PRELOAD for UIFwkMasterProcess: scale the last-user-context (LUC) timeout
 * to emulator speed.
 *
 * HMIMaster::sltBlackPanelRequest (display on) starts a QTimer with
 * start(100000); its timeout() is connected to HMIMaster::sltLucTimedOut in the
 * HMIMaster constructor. If the LUC application has not shown its main screen
 * within those 100 s, the master shows the internal "loading" panel in zone 0
 * (fallbackLUC). Under TCG Radio needs longer, so the panel displaced Radio's
 * main screen and the master ended on the loading panel.
 *
 * Only that call is changed: start(100000) called from libHMIMasterLib. The
 * new interval is NAC_LUC_TIMEOUT_MS (default 1800000, 30 minutes). The
 * separate 5.5 s LUC delay in notifyAlive is left as it is. */
typedef struct _IO_FILE FILE;
extern FILE *stderr;
extern int fprintf(FILE *, const char *, ...);
extern char *getenv(const char *);
extern int atoi(const char *);
extern char *strstr(const char *, const char *);
extern void *dlsym(void *, const char *);
typedef struct { const char *dli_fname; void *dli_fbase; const char *dli_sname; void *dli_saddr; } nac_dl_info;
extern int dladdr(const void *, nac_dl_info *);
#define NEXT ((void *)-1)

void _ZN6QTimer5startEi(void *timer, int interval) {
    void (*real)(void *, int) = dlsym(NEXT, "_ZN6QTimer5startEi");
    nac_dl_info info = {0, 0, 0, 0};
    if (interval == 100000 && dladdr(__builtin_return_address(0), &info) && info.dli_fname &&
        strstr(info.dli_fname, "libHMIMasterLib")) {
        const char *configured = getenv("NAC_LUC_TIMEOUT_MS");
        int scaled = configured && atoi(configured) > 0 ? atoi(configured) : 1800000;
        fprintf(stderr, "NAC_LUC_TIMEOUT_SCALED=%d (firmware %d)\n", scaled, interval);
        interval = scaled;
    }
    if (real) real(timer, interval);
}

/* Soft keys that start an application: the Launcher shows the "Please wait"
 * panel (internal app, ONOFF_0017_PleaseWait, zone 1), caches the key and,
 * when the started app registers that command, re-fires it from
 * Launcher::triggerCachedKey through the signal sgnInputCommand(int). On that
 * path processInputEvent sees cmd == cached and never closes the panel: the
 * firmware relies on the app's screen pushing it out of zone 1 (on the unit the
 * apps are already running, so the panel rarely appears). Audio's source list
 * is in zone 2, which the zone rules refuse while zone 1 is taken, so SOURCES
 * left "Please wait" on screen. Close PleaseWait (panel 2) and TryAgain (1)
 * right before the cached key goes out, as processInputEvent does for a fresh
 * key. Launcher::m_cachedCommand is the int at +16; zonesChanged's deferred
 * re-fire clears it first and closes the panel itself, so it is not matched.
 * The boot ModuleIsCharging panel is panel 0 and cannot be hidden this way. */
void _ZN8Launcher15sgnInputCommandEi(void *launcher, int command) {
    static void (*real)(void *, int);
    static void (*close_panel)(void *, int);
    if (!real) real = dlsym(NEXT, "_ZN8Launcher15sgnInputCommandEi");
    if (!close_panel) close_panel = dlsym(NEXT, "_ZN8Launcher20sgnCloseLoadingPanelEN5uifwk11internalapp5PanelE");
    int cached = *(volatile int *)((char *)launcher + 16);
    if (command != -1 && command == cached && close_panel) {
        fprintf(stderr, "NAC_LOADING_PANEL_CLOSE command=0x%x\n", command);
        close_panel(launcher, 2);
        close_panel(launcher, 1);
    }
    if (real) real(launcher, command);
}