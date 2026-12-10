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
