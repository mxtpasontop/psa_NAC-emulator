#include "runtime.h"

/* Guest compositor for a QEMU-visible display. The EGL bridge publishes every
 * native window as <dir>/<app>.<id>.w ("NACW1 x y w h visible zone priority
 * order\n" + premultiplied RGBA rows, top-down). This daemon waits on inotify,
 * reloads only the window that changed, stacks the visible windows by zone,
 * priority and show order (as tools/live.py does on the host) and writes the
 * result to the framebuffer (mxsfb on the patched QEMU LCDIF, see
 * patches/qemu-11.1.0-imx6-lcdif.patch and tools/dtb.py --lcdif).
 *
 * Usage: nac-fbcompd <live dir> [/dev/fb0] */
extern int open(const char *, int, ...);
extern int close(int);
extern long read(int, void *, unsigned long);
extern int ioctl(int, unsigned long, ...);
extern void *mmap(void *, unsigned long, int, int, int, long);
extern int inotify_init(void);
extern int inotify_add_watch(int, const char *, unsigned);
extern void *opendir(const char *);
extern void *readdir(void *);
extern int closedir(void *);
extern int snprintf(char *, __SIZE_TYPE__, const char *, ...);
extern int sscanf(const char *, const char *, ...);
extern int strcmp(const char *, const char *);
extern char *strncpy(char *, const char *, __SIZE_TYPE__);
extern __SIZE_TYPE__ strlen(const char *);
extern void *memcpy(void *, const void *, __SIZE_TYPE__);
extern void *memset(void *, int, __SIZE_TYPE__);
extern void *realloc(void *, __SIZE_TYPE__);

#define WIDTH 800
#define HEIGHT 480
#define MAX_LAYERS 48
#define FBIOGET_VSCREENINFO 0x4600
#define FBIOGET_FSCREENINFO 0x4602
#define IN_CLOSE_WRITE 0x8
#define IN_MOVED_TO 0x80
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 1
#define O_RDONLY 0
#define O_RDWR 2

struct layer {
    char name[64];
    int x, y, width, height, visible, zone, priority;
    long long order;
    unsigned char *rgba;
};

static struct layer layers[MAX_LAYERS];
static int layer_count;
static unsigned int screen[WIDTH*HEIGHT];
static const char *directory;

static int is_window_file(const char *name) {
    __SIZE_TYPE__ length=strlen(name);
    return length>2 && length<60 && name[0]!='.' && !strcmp(name+length-2, ".w");
}

static struct layer *find_layer(const char *name) {
    for (int i=0;i<layer_count;i++)
        if (!strcmp(layers[i].name, name)) return &layers[i];
    if (layer_count==MAX_LAYERS) return NULL;
    struct layer *layer=&layers[layer_count++];
    memset(layer, 0, sizeof *layer);
    strncpy(layer->name, name, sizeof layer->name-1);
    return layer;
}

/* Read the whole file: header line, then width*height*4 bytes when visible. */
static void load(const char *name) {
    char path[256], header[160];
    if (!is_window_file(name)) return;
    snprintf(path, sizeof path, "%s/%s", directory, name);
    int fd=open(path, O_RDONLY);
    if (fd<0) return;
    long got=read(fd, header, sizeof header-1);
    if (got<=0) { close(fd); return; }
    header[got]=0;
    int newline=0;
    while (newline<got && header[newline]!='\n') newline++;
    struct layer parsed;
    memset(&parsed, 0, sizeof parsed);
    if (newline==got ||
        sscanf(header, "NACW1 %d %d %d %d %d %d %d %lld", &parsed.x, &parsed.y, &parsed.width, &parsed.height,
               &parsed.visible, &parsed.zone, &parsed.priority, &parsed.order)!=8 ||
        parsed.width<0 || parsed.width>WIDTH || parsed.height<0 || parsed.height>HEIGHT) {
        close(fd);
        return;
    }
    struct layer *layer=find_layer(name);
    if (!layer) { close(fd); return; }
    unsigned long size=(unsigned long)parsed.width*parsed.height*4;
    if (parsed.visible && size) {
        unsigned char *pixels=realloc(layer->rgba, size);
        if (!pixels) { close(fd); return; }
        layer->rgba=pixels;
        unsigned long have=(unsigned long)(got-newline-1);
        if (have>size) have=size;
        memcpy(pixels, header+newline+1, have);
        while (have<size) {
            long more=read(fd, pixels+have, size-have);
            if (more<=0) break;
            have+=more;
        }
        if (have<size) parsed.visible=0;  /* truncated: keep it hidden */
    }
    close(fd);
    unsigned char *keep=layer->rgba;
    layer->x=parsed.x; layer->y=parsed.y; layer->width=parsed.width; layer->height=parsed.height;
    layer->visible=parsed.visible && size; layer->zone=parsed.zone; layer->priority=parsed.priority;
    layer->order=parsed.order; layer->rgba=keep;
}

static int below(const struct layer *a, const struct layer *b) {
    if (a->zone!=b->zone) return a->zone<b->zone;
    if (a->priority!=b->priority) return a->priority<b->priority;
    return a->order<b->order;
}

static void compose(unsigned char *fb, int line_length, int red_shift, int blue_shift) {
    struct layer *stack[MAX_LAYERS];
    int count=0;
    for (int i=0;i<layer_count;i++)
        if (layers[i].visible && layers[i].rgba) stack[count++]=&layers[i];
    for (int i=1;i<count;i++)          /* insertion sort, bottom to top */
        for (int j=i;j>0 && below(stack[j], stack[j-1]);j--) {
            struct layer *swap=stack[j]; stack[j]=stack[j-1]; stack[j-1]=swap;
        }
    for (int i=0;i<WIDTH*HEIGHT;i++) screen[i]=0;
    for (int n=0;n<count;n++) {
        struct layer *layer=stack[n];
        for (int row=0;row<layer->height;row++) {
            int y=layer->y+row;
            if (y<0 || y>=HEIGHT) continue;
            const unsigned char *source=layer->rgba+(unsigned long)row*layer->width*4;
            for (int column=0;column<layer->width;column++,source+=4) {
                int x=layer->x+column;
                if (x<0 || x>=WIDTH) continue;
                unsigned alpha=source[3];
                if (!alpha) continue;
                unsigned *target=&screen[y*WIDTH+x];
                unsigned r=source[0], g=source[1], b=source[2];
                if (alpha!=255) {      /* premultiplied: out = src + dst*(1-a) */
                    unsigned keep=255-alpha, old=*target;
                    r+=(((old>>16)&255)*keep+127)/255;
                    g+=(((old>>8)&255)*keep+127)/255;
                    b+=((old&255)*keep+127)/255;
                    if (r>255) r=255;
                    if (g>255) g=255;
                    if (b>255) b=255;
                }
                *target=(r<<16)|(g<<8)|b;
            }
        }
    }
    for (int y=0;y<HEIGHT;y++) {
        unsigned *out=(unsigned *)(fb+(unsigned long)y*line_length);
        const unsigned *in=&screen[y*WIDTH];
        if (red_shift==16 && blue_shift==0) { memcpy(out, in, WIDTH*4); continue; }
        for (int x=0;x<WIDTH;x++) {
            unsigned p=in[x];
            out[x]=(((p>>16)&255)<<red_shift)|(((p>>8)&255)<<8)|((p&255)<<blue_shift);
        }
    }
}

/* One line per 20 compositions: which windows are stacked, bottom to top. */
static void report(void) {
    static unsigned compositions;
    if (++compositions%20 && compositions>3) return;
    printf("NAC_FBCOMPD_FRAME=%u layers=%d", compositions, layer_count);
    for (int i=0;i<layer_count;i++)
        printf(" %s:%s:z%d", layers[i].name, layers[i].visible ? "on" : "off", layers[i].zone);
    printf("\n");
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    if (argc<2) { fprintf(stderr, "usage: nac-fbcompd <live dir> [/dev/fb0]\n"); return 2; }
    directory=argv[1];
    const char *device=argc>2 ? argv[2] : "/dev/fb0";
    int fb=open(device, O_RDWR);
    if (fb<0) { fprintf(stderr, "NAC_FBCOMPD_NO_FB=%s\n", device); return 1; }
    unsigned var[40], fix[20];
    memset(var, 0, sizeof var); memset(fix, 0, sizeof fix);
    if (ioctl(fb, FBIOGET_VSCREENINFO, var) || ioctl(fb, FBIOGET_FSCREENINFO, fix)) {
        fprintf(stderr, "NAC_FBCOMPD_FBINFO_FAILED\n");
        return 1;
    }
    /* fb_var_screeninfo: xres, yres, ..., bits_per_pixel [6], red.offset [8],
     * blue.offset [14]; fb_fix_screeninfo: smem_len at byte 20, line_length at 44. */
    unsigned xres=var[0], yres=var[1], bpp=var[6], red=var[8], blue=var[14];
    unsigned smem_len=fix[5], line_length=fix[11];
    if (xres<WIDTH || yres<HEIGHT || bpp!=32 || line_length<WIDTH*4 || smem_len<line_length*HEIGHT) {
        fprintf(stderr, "NAC_FBCOMPD_UNSUPPORTED=%ux%u bpp=%u line=%u\n", xres, yres, bpp, line_length);
        return 1;
    }
    unsigned char *pixels=mmap(NULL, smem_len, PROT_READ|PROT_WRITE, MAP_SHARED, fb, 0);
    if (pixels==(void *)-1) { fprintf(stderr, "NAC_FBCOMPD_MMAP_FAILED\n"); return 1; }
    int notify=inotify_init();
    if (notify<0 || inotify_add_watch(notify, directory, IN_CLOSE_WRITE|IN_MOVED_TO)<0) {
        fprintf(stderr, "NAC_FBCOMPD_INOTIFY_FAILED\n");
        return 1;
    }
    void *dir=opendir(directory);      /* windows published before we started */
    if (dir) {
        char *entry;
        while ((entry=readdir(dir))) load(entry+11);  /* 32-bit glibc dirent: d_name at 11 */
        closedir(dir);
    }
    compose(pixels, (int)line_length, (int)red, (int)blue);
    printf("NAC_FBCOMPD_READY=%ux%u line=%u red=%u\n", xres, yres, line_length, red);
    static char events[4096] __attribute__((aligned(4)));
    for (;;) {
        long got=read(notify, events, sizeof events);
        if (got<=0) break;
        for (long offset=0;offset+16<=got;) {
            /* struct inotify_event { int wd; u32 mask, cookie, len; char name[]; } */
            unsigned length=*(unsigned *)(events+offset+12);
            if (length) load(events+offset+16);
            offset+=16+length;
        }
        compose(pixels, (int)line_length, (int)red, (int)blue);
        report();
    }
    fprintf(stderr, "NAC_FBCOMPD_EXIT inotify read failed\n");
    return 0;
}
