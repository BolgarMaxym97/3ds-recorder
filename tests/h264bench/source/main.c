/*
 * h264bench: how long the console's H.264 encoder (minih264e, as prep/prep.c runs it) takes with
 * a few settings, on the same pictures each run: 400 x 480 YUV 4:2:0 frames made on a PC from a
 * recording (sdmc:/3ds/h264bench.yuv on the console).
 *
 * On the console it is started over the network (3dslink): the results go back to the PC that
 * sent it (TCP port 5555, `nc -l 5555`), to the screen and to sdmc:/3ds/h264bench.log; it ends by
 * itself. On a PC the same source writes each variant's stream (the bytes the console makes: the
 * plain C path), to measure its size and quality there:
 *   cc -O2 -I../../third_party/minih264 source/main.c -o h264bench-host
 *   ./h264bench-host frames.yuv outdir      ->  outdir/v0.h264 ...
 */
#ifdef __3DS__
#include <3ds.h>

#include <arpa/inet.h>
#include <malloc.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#else
#include <stdint.h>
#include <time.h>
#undef __ARM_NEON   /* the console's plain C path */
#undef __aarch64__
#undef __SSE2__
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#define SYSCLOCK_ARM11 1000000000ull
static u64 svcGetSystemTick(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u64)t.tv_sec * 1000000000ull + (u64)t.tv_nsec;
}
#endif
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ADJUSTABLE static   /* the tables a variant changes (g_skip_thr_inter) */
#define MINIH264_IMPLEMENTATION
#include "minih264e.h"

#define W 400
#define H 480
#define FRAME (W * H * 3 / 2)
#define MAX_FRAMES 60
#define YUV_PATHS {"sdmc:/3ds/h264bench.yuv", "sdmc:/3ds/h264bench2.yuv"}
#define LOG_PATH "sdmc:/3ds/h264bench.log"
#define PORT 5555

typedef struct {
    const char *name;
    int kbps, qpMin, qpMax, skipPct;   /* skipPct: g_skip_thr_inter scaled (100: as it is) */
} Variant;
static const Variant VARIANTS[] = {
    {"now: 3500k QP 18-32", 3500, 18, 32, 100},
    {"skip x1.5", 3500, 18, 32, 150},
    {"skip x2", 3500, 18, 32, 200},
    {"QP 22-32", 3500, 22, 32, 100},
    {"2500k QP 20-34", 2500, 20, 34, 100},
    {"2500k QP 20-34 skip x1.5", 2500, 20, 34, 150},
};
#define VARIANT_COUNT ((int)(sizeof(VARIANTS) / sizeof(VARIANTS[0])))

static u8 *g_frames[MAX_FRAMES];
static int g_count;
static uint16_t g_skipOrig[52];
static char g_out[4096];
static size_t g_outLen;

static void out(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    printf("%s\n", line);
    g_outLen += (size_t)snprintf(g_out + g_outLen, sizeof(g_out) - g_outLen, "%s\n", line);
    if (g_outLen >= sizeof(g_out))
        g_outLen = sizeof(g_out) - 1;
#ifdef __3DS__
    gfxFlushBuffers();
    gfxSwapBuffers();
#endif
}

static double ms(u64 ticks) { return ticks / (double)(SYSCLOCK_ARM11 / 1000); }

static int load(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    while (g_count < MAX_FRAMES) {
        u8 *p = malloc(FRAME);
        if (!p)
            break;
        if (fread(p, 1, FRAME, f) != FRAME) {
            free(p);
            break;
        }
        g_frames[g_count++] = p;
    }
    fclose(f);
    return g_count;
}

/* One pass over the frames with prep.c's encoder settings and the variant's; the encoder's ticks */
static u64 encode_all(const Variant *v, size_t *bytes, FILE *stream)
{
    for (int q = 0; q < 52; q++)
        g_skip_thr_inter[q] = (uint16_t)(g_skipOrig[q] * v->skipPct / 100);
    H264E_create_param_t cp;
    memset(&cp, 0, sizeof(cp));
    cp.width = W;
    cp.height = H;
    cp.gop = 120;
    cp.const_input_flag = 1;
    cp.max_threads = 1;
    int sp = 0, ss = 0;
    if (H264E_sizeof(&cp, &sp, &ss))
        return 0;
    H264E_persist_t *enc = malloc(sp);
    H264E_scratch_t *scratch = malloc(ss);
    if (!enc || !scratch || H264E_init(enc, &cp)) {
        free(enc);
        free(scratch);
        return 0;
    }
    H264E_run_param_t run;
    memset(&run, 0, sizeof(run));
    run.encode_speed = 10;
    run.qp_min = v->qpMin;
    run.qp_max = v->qpMax;
    run.desired_frame_bytes = v->kbps * 1000 / 8 / 30;
    u64 total = 0;
    *bytes = 0;
    for (int i = 0; i < g_count; i++) {
        H264E_io_yuv_t io = {{g_frames[i], g_frames[i] + W * H, g_frames[i] + W * H + W * H / 4}, {W, W / 2, W / 2}};
        unsigned char *coded = NULL;
        int size = 0;
        const u64 t0 = svcGetSystemTick();
        H264E_encode(enc, scratch, &run, &io, &coded, &size);
        total += svcGetSystemTick() - t0;
        *bytes += (size_t)size;
        if (stream)
            fwrite(coded, 1, (size_t)size, stream);
    }
    free(enc);
    free(scratch);
    return total;
}

static void run_all(const char *outDir)
{
    static int saved;
    if (!saved++)
        memcpy(g_skipOrig, g_skip_thr_inter, sizeof(g_skipOrig));
    size_t bytes = 0;
    encode_all(&VARIANTS[0], &bytes, NULL);   /* warm up */
    for (int i = 0; i < VARIANT_COUNT; i++) {
        FILE *stream = NULL;
        if (outDir) {
            char path[512];
            snprintf(path, sizeof(path), "%s/v%d.h264", outDir, i);
            stream = fopen(path, "wb");
        }
        const u64 t = encode_all(&VARIANTS[i], &bytes, stream);
        if (stream)
            fclose(stream);
        out("v%d %-26s %6.2f ms a frame, %5.1f KB a frame", i, VARIANTS[i].name, ms(t) / g_count,
            bytes / 1024.0 / g_count);
    }
}

#ifdef __3DS__
static void send_results(void)
{
    FILE *f = fopen(LOG_PATH, "w");
    if (f) {
        fwrite(g_out, 1, g_outLen, f);
        fclose(f);
    }
    if (!__3dslink_host.s_addr)
        return;
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
        return;
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(PORT);
    a.sin_addr = __3dslink_host;
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) == 0)
        send(s, g_out, g_outLen, 0);
    close(s);
}

int main(void)
{
    gfxInitDefault();
    consoleInit(GFX_TOP, NULL);
    osSetSpeedupEnable(false);   /* the Old 3DS's clock on a New 3DS too: comparable runs */
    u32 *socBuf = memalign(0x1000, 0x40000);
    const bool net = socBuf && R_SUCCEEDED(socInit(socBuf, 0x40000));
    out("h264bench (%s %s)", __DATE__, __TIME__);
    static const char *const PATHS[] = YUV_PATHS;
    for (int f = 0; f < 2; f++) {
        if (!load(PATHS[f])) {
            out("no %s", PATHS[f]);
            continue;
        }
        out("%s: %d frames", PATHS[f], g_count);
        run_all(NULL);
        while (g_count)
            free(g_frames[--g_count]);
    }
    send_results();
    if (net)
        socExit();
    for (int i = 0; i < 180 && aptMainLoop(); i++)
        gspWaitForVBlank();
    gfxExit();
    return 0;
}
#else
int main(int argc, char **argv)
{
    if (argc < 3 || !load(argv[1])) {
        fprintf(stderr, "usage: %s frames.yuv outdir\n", argv[0]);
        return 1;
    }
    run_all(argv[2]);
    return 0;
}
#endif
