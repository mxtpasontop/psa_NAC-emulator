typedef struct _IO_FILE FILE;
extern FILE *stderr;
extern int fputs(const char *, FILE *);
extern int fprintf(FILE *, const char *, ...);
extern int snprintf(char *, __SIZE_TYPE__, const char *, ...);
extern int sscanf(const char *, const char *, ...);
extern char *strstr(const char *, const char *);
extern FILE *fopen(const char *, const char *);
extern int fclose(FILE *);
extern int rename(const char *, const char *);
extern int unlink(const char *);
extern int getpid(void);

/* Diagnostic implementation of libOvipLogger's backend ABI, established from
 * the local library's dlsym calls. Only the VM's backend-directory bind mount
 * uses this library; no OEM library or executable is patched. */
static char application[32] = "NAC";
void init(void) { fputs("NAC_CONSOLE_LOGGER_READY\n", stderr); }
void cleanup(void) { }
void registerApplication(const char *name, const char *description) {
    snprintf(application, sizeof(application), "%s", name ? name : "NAC");
    fprintf(stderr, "[%s] %s\n", application, description ? description : "");
}
void registerContext(const char *name, const char *description) {
    (void)name; (void)description;
}

/* Live session only (the directory /tmp/nac-zones exists): keep the zone
 * framework's view of each surface, which a real unit hands to its compositor
 * through shared memory, as small files the EGL bridge reads when it publishes
 * a window: <surface>.zone "zone priority", <surface>.pos "x y". */
static int valid_surface(const char *name) {
    int length = 0;
    for (; name[length]; length++) {
        char c = name[length];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '-'))
            return 0;
    }
    return length > 0 && name[0] != '.';
}

static void record(const char *surface, const char *kind, int first, int second) {
    char path[192], temporary[192];
    if (!valid_surface(surface)) return;
    if (snprintf(path, sizeof(path), "/tmp/nac-zones/%s.%s", surface, kind) >= (int)sizeof(path) ||
        snprintf(temporary, sizeof(temporary), "/tmp/nac-zones/.%d.tmp", getpid()) >= (int)sizeof(temporary))
        return;
    FILE *file = fopen(temporary, "w");
    if (!file) return;  /* not a live session */
    int ok = fprintf(file, "%d %d\n", first, second) > 0;
    if (fclose(file) != 0) ok = 0;
    if (!ok || rename(temporary, path) != 0) unlink(temporary);
}

static void observe(const char *message) {
    char surface[128];
    int first, second;
    const char *found;
    /* ZoneSpy: "GS: <pid>-<ptr> void* (<item>) <zone> <priority> <surface> <screen> ..." */
    if ((found = strstr(message, "GS: ")) &&
        sscanf(found + 4, "%*s %*s %*s %d %d %127s", &first, &second, surface) == 3)
        record(surface, "zone", first, second);
    else if ((found = strstr(message, "SurfaceUser::setPosition( ")) &&
             sscanf(found + 26, "%127s , %d , %d", surface, &first, &second) == 3)
        record(surface, "pos", first, second);
}

void print(const char *context, int level, const char *message) {
    fprintf(stderr, "[%s/%s:%d] %s\n", application, context ? context : "", level,
            message ? message : "");
    if (message) observe(message);
}
