/* Diagnostic LD_PRELOAD for one native process: keep the first Qt message handler.
 *
 * The UIFramework installs a Qt message handler that prints to the OVIP logger
 * (console backend in the VM). When the process later loads an AppFwk service
 * client, libModuleTracer installs its own handler that forwards to DLT, which
 * the master never registers with, so every later qDebug line is lost. This
 * shim lets the first non-null handler win and refuses later replacements.
 * No OEM library or executable is changed. */
typedef struct _IO_FILE FILE;
extern FILE *stderr;
extern int fputs(const char *, FILE *);
extern void *dlsym(void *, const char *);
#define RTLD_NEXT ((void *)-1l)

typedef void (*handler_t)(int, const void *, const void *);
#define INSTALL "_Z22qInstallMessageHandlerPFv9QtMsgTypeRK18QMessageLogContextRK7QStringE"

static handler_t kept;

handler_t _Z22qInstallMessageHandlerPFv9QtMsgTypeRK18QMessageLogContextRK7QStringE(handler_t handler) {
    static handler_t (*real)(handler_t);
    if (!real) real = (handler_t (*)(handler_t))dlsym(RTLD_NEXT, INSTALL);
    if (!real) return 0;
    if (kept && handler != kept) {
        fputs("NAC_QT_HANDLER_KEPT\n", stderr);
        return handler;
    }
    handler_t previous = real(handler);
    if (handler) kept = handler;
    return previous;
}
