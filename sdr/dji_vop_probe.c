/*
 * dji_vop_probe.c — freestanding aarch64 test CLI for sdr/dji_vop_display.{h,c}
 *
 * SPDX-License-Identifier: MIT
 *
 *   dji_vop_probe --query [vop]                 read-only: DISP_GET_FEATURE dump, changes nothing
 *   dji_vop_probe --bars [seconds] [options]    SMPTE bars on a VOP plane under the stock GUI,
 *                                               then full teardown (blend off, release, free)
 *       --fmt nv12|yonly|argb   pixel format (default nv12)
 *       --plane N               force plane 0..8 (default auto: VIDEO0, then OSD0..3)
 *       --aspect 43|169         4:3 pillarbox (default) or 16:9 full panel
 *       --size WxH              source size (default 640x240)
 *       --order N               blending Z-order 0..8 (default 0 = under GUI)
 *
 * UNTESTED ON HARDWARE. Run --query first. --bars never touches VOP timing or DSI ports; the
 * picture disappears when the program exits (or after `seconds`, max 60).
 *
 * Build (static, no libc):
 *   clang --target=aarch64-linux-gnu -mcpu=cortex-a53 -O2 -Wall -Wextra -ffreestanding \
 *         -fno-builtin -fno-stack-protector -nostdlib -static -o dji_vop_probe \
 *         dji_vop_probe.c dji_vop_display.c
 */

#include "dji_vop_display.h"

#define SYS_write 64u
#define SYS_exit  93u

static long probe_sc3(unsigned long nr, unsigned long a0, unsigned long a1, unsigned long a2)
{
    register unsigned long x8 __asm__("x8") = nr;
    register unsigned long x0 __asm__("x0") = a0;
    register unsigned long x1 __asm__("x1") = a1;
    register unsigned long x2 __asm__("x2") = a2;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
    return (long)x0;
}

static size_t slen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { (void)probe_sc3(SYS_write, 1, (unsigned long)s, slen(s)); }
static void err(const char *s) { (void)probe_sc3(SYS_write, 2, (unsigned long)s, slen(s)); }

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void out_dec(long v)
{
    char b[24];
    int i = 23;
    int neg = v < 0;
    unsigned long u = neg ? (unsigned long)(-v) : (unsigned long)v;
    b[i] = 0;
    do { b[--i] = (char)('0' + (u % 10u)); u /= 10u; } while (u && i > 1);
    if (neg) b[--i] = '-';
    out(&b[i]);
}

static void out_hex(unsigned long long v)
{
    static const char d[] = "0123456789abcdef";
    char b[19];
    b[0] = '0'; b[1] = 'x';
    int n = 0;
    unsigned long long t = v;
    do { n++; t >>= 4; } while (t);
    for (int i = 0; i < n; i++) b[2 + n - 1 - i] = d[(v >> (4 * i)) & 0xfu];
    b[2 + n] = 0;
    out(b);
}

static int parse_u32(const char *s, uint32_t *v)
{
    uint32_t r = 0;
    if (!s || !*s) return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || r > 429496729u) return -1;
        r = r * 10u + (uint32_t)(*s - '0');
    }
    *v = r;
    return 0;
}

static int parse_size(const char *s, uint32_t *w, uint32_t *h)
{
    char a[12], b[12];
    size_t i = 0, j = 0;
    while (*s && *s != 'x' && i < sizeof(a) - 1) a[i++] = *s++;
    if (*s != 'x') return -1;
    s++;
    while (*s && j < sizeof(b) - 1) b[j++] = *s++;
    a[i] = 0; b[j] = 0;
    return (parse_u32(a, w) == 0 && parse_u32(b, h) == 0) ? 0 : -1;
}

static void usage(void)
{
    err("usage: dji_vop_probe --query [vop]\n"
        "       dji_vop_probe --bars [seconds<=60] [--fmt nv12|yonly|argb] [--plane N]\n"
        "                     [--aspect 43|169] [--size WxH] [--order N]\n"
        "UNTESTED ON HARDWARE: run --query first.\n");
}

static int cmd_query(uint32_t vop)
{
    dji_vop_features_t f;
    int rc = dji_vop_query_features(NULL, (int32_t)vop, &f);
    if (rc < 0) {
        err("query failed: errno "); out_dec(-rc); out("\n");
        return 1;
    }
    out("vops: nums="); out_dec(f.vop_nums); out(" bitmap="); out_hex(f.vop_bitmap); out("\n");
    out("vop "); out_dec(f.vop_id);
    out(": planes="); out_hex(f.planes_bitmap);
    out(" workmodes="); out_hex(f.workmodes_bitmap);
    out(" ports="); out_hex(f.ports_bitmap);
    out(" caps="); out_hex(f.caps_bitmap);
    out(" src="); out_hex(f.src_bitmap);
    out(" (+0x1c="); out_dec(f.plane_nums); out(")\n");
    for (uint32_t p = 0; p < DJI_VOP_MAX_PLANES; p++) {
        if (!f.planes[p].present) continue;
        out("  plane "); out_dec(p); out(" "); out(dji_vop_plane_name((int32_t)p));
        out(": fmts="); out_hex(f.planes[p].fmt_bitmap);
        out(" caps="); out_hex(f.planes[p].caps);
        out((f.planes[p].caps & DJI_VOP_CAP_SCALE) ? " [hw-scaler]" : "");
        out(" src="); out_hex(f.planes[p].src);
        out(" ->");
        static const dji_vop_kapi_fmt_t known[] = {
            DJI_VOP_KAPI_I420, DJI_VOP_KAPI_NV12, DJI_VOP_KAPI_NV16, DJI_VOP_KAPI_Y_ONLY,
            DJI_VOP_KAPI_RGB565, DJI_VOP_KAPI_ARGB8888, DJI_VOP_KAPI_RGBA8888
        };
        for (size_t k = 0; k < sizeof(known) / sizeof(known[0]); k++) {
            if (f.planes[p].fmt_bitmap & (1ull << (uint32_t)known[k])) {
                out(" "); out(dji_vop_fmt_name(known[k]));
            }
        }
        out("\n");
    }
    return 0;
}

static int cmd_bars(uint32_t seconds, const dji_vop_cfg_t *cfg)
{
    dji_vop_ctx_t ctx;
    int rc = dji_vop_open(&ctx, cfg);
    if (rc < 0) {
        err("open failed: errno "); out_dec(-rc); out("\n");
        return 1;
    }
    out("plane "); out_dec(ctx.plane_id); out(" "); out(dji_vop_plane_name(ctx.plane_id));
    out(" fmt="); out(dji_vop_fmt_name(ctx.kapi_fmt));
    out(" src="); out_dec(ctx.src_w); out("x"); out_dec(ctx.src_h);
    out(" dst="); out_dec(ctx.dst_w); out("x"); out_dec(ctx.dst_h);
    out("@"); out_dec(ctx.dst_x); out(","); out_dec(ctx.dst_y);
    out(ctx.scale_active ? " hw-scale" : " no-scale");
    out(" order="); out_dec(ctx.z_order); out("\n");

    uint32_t frames = seconds * 60u; /* paced by VSYNC; the panel runs at ~60 Hz */
    int status = 0;
    for (uint32_t f = 0; f < frames; f++) {
        uint32_t slot;
        rc = dji_vop_acquire_slot(&ctx, &slot, 1);
        if (rc < 0) { err("acquire_slot failed: errno "); out_dec(-rc); out("\n"); status = 1; break; }
        rc = dji_vop_fill_smpte_bars(ctx.kapi_fmt, (uint8_t *)ctx.ring[slot].vaddr, ctx.planes,
                                     ctx.src_w, ctx.src_h, f, ctx.swap_uv);
        if (rc == 0) rc = dji_vop_submit_slot(&ctx, slot, ctx.src_w, ctx.src_h, 0);
        if (rc < 0) { err("push failed: errno "); out_dec(-rc); out("\n"); status = 1; break; }
        rc = dji_vop_wait_vsync(&ctx);
        if (rc < 0) { err("vsync failed (LCDC stopped?): errno "); out_dec(-rc); out("\n"); status = 1; break; }
    }
    out("pushed="); out_dec(ctx.frames_pushed); out(" recycled="); out_dec(ctx.frames_recycled);
    out(" pop_calls="); out_dec(ctx.pop_calls);
    dji_vop_close(&ctx);
    out(" drained_on_close="); out_dec(ctx.frames_drained_on_close); out("\n");
    return status;
}

static int c_main(int argc, char **argv)
{
    if (argc >= 2 && streq(argv[1], "--query")) {
        uint32_t vop = 0;
        if (argc >= 3 && parse_u32(argv[2], &vop) < 0) { usage(); return 2; }
        return cmd_query(vop);
    }
    if (argc >= 2 && streq(argv[1], "--bars")) {
        dji_vop_cfg_t cfg;
        dji_vop_cfg_default(&cfg);
        uint32_t seconds = 5, v = 0;
        int i = 2;
        if (i < argc && argv[i][0] != '-') {
            if (parse_u32(argv[i], &seconds) < 0 || seconds == 0 || seconds > 60) { usage(); return 2; }
            i++;
        }
        for (; i < argc; i += 2) { /* every option takes exactly one value */
            const char *a = argv[i];
            const char *n = (i + 1 < argc) ? argv[i + 1] : NULL;
            if (!n) { usage(); return 2; }
            if (streq(a, "--fmt")) {
                if (streq(n, "nv12")) cfg.pix_fmt = DJI_VOP_KAPI_NV12;
                else if (streq(n, "yonly")) cfg.pix_fmt = DJI_VOP_KAPI_Y_ONLY;
                else if (streq(n, "argb")) cfg.pix_fmt = DJI_VOP_KAPI_ARGB8888;
                else { usage(); return 2; }
            } else if (streq(a, "--plane")) {
                if (parse_u32(n, &v) < 0 || v >= DJI_VOP_MAX_PLANES) { usage(); return 2; }
                cfg.preferred_plane = (int32_t)v;
            } else if (streq(a, "--aspect")) {
                if (streq(n, "43")) cfg.aspect = DJI_VOP_ASPECT_4_3;
                else if (streq(n, "169")) cfg.aspect = DJI_VOP_ASPECT_16_9;
                else { usage(); return 2; }
            } else if (streq(a, "--size")) {
                if (parse_size(n, &cfg.src_w, &cfg.src_h) < 0) { usage(); return 2; }
            } else if (streq(a, "--order")) {
                if (parse_u32(n, &v) < 0 || v >= DJI_VOP_MAX_PLANES) { usage(); return 2; }
                cfg.z_order = (int8_t)v;
            } else {
                usage();
                return 2;
            }
        }
        return cmd_bars(seconds, &cfg);
    }
    usage();
    return 2;
}

__attribute__((used)) static void probe_entry(long *sp)
{
    int argc = (int)sp[0];
    char **argv = (char **)(sp + 1);
    int rc = c_main(argc, argv);
    (void)probe_sc3(SYS_exit, (unsigned long)rc, 0, 0);
    for (;;) { }
}

__attribute__((naked)) void _start(void)
{
    __asm__ volatile(
        "mov x0, sp\n"
        "and sp, x0, #~15\n"
        "bl probe_entry\n"
    );
}
