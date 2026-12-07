/*
 * test_dji_vop_display.c — host unit tests for sdr/dji_vop_display.{h,c}
 *
 * SPDX-License-Identifier: MIT
 *
 * Runs the VOP backend against a mock /dev/dji_display + /dev/ion "kernel" injected through
 * dji_vop_ops_t. Fields are checked at RAW BYTE OFFSETS (not through the header's structs), so
 * this suite cross-checks the ioctl ABI documented in
 * findings/mods-and-ui/duss-hardware-display-plane.md independently of dji_vop_display.h.
 *
 * Host-only: proves call sequences, ABI layout and pixel math. It does NOT prove kernel behavior
 * on real goggles (see "Pending hardware checks" in sdr/README.md).
 *
 *   gcc -std=c11 -O2 -Wall -Wextra -DODJI_VOP_HOST_TEST \
 *       sdr/dji_vop_display.c sdr/test_dji_vop_display.c -o /tmp/test_dji_vop && /tmp/test_dji_vop
 */

#include "dji_vop_display.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Minimal test harness                                                       */
/* ------------------------------------------------------------------------- */

static int g_checks, g_failures;

#define CHECK(cond) do {                                                       \
        g_checks++;                                                            \
        if (!(cond)) {                                                         \
            g_failures++;                                                      \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                      \
    } while (0)

static uint32_t rd32(const void *buf, size_t off) { uint32_t v; memcpy(&v, (const uint8_t *)buf + off, 4); return v; }
static uint64_t rd64(const void *buf, size_t off) { uint64_t v; memcpy(&v, (const uint8_t *)buf + off, 8); return v; }
static void wr32(void *buf, size_t off, uint32_t v) { memcpy((uint8_t *)buf + off, &v, 4); }
static void wr64(void *buf, size_t off, uint64_t v) { memcpy((uint8_t *)buf + off, &v, 8); }

/* ------------------------------------------------------------------------- */
/* Mock kernel                                                                */
/* ------------------------------------------------------------------------- */

#define FD_ION   10
#define FD_DISP  11
#define FD_SHARE 100 /* share fd = FD_SHARE + ION handle */
#define MAX_LOG  512

typedef struct {
    uint32_t req;
    int32_t  vop, plane;
    uint8_t  snap[DJI_DISP_IOCTL_SIZE]; /* display ioctl buffer as seen after the call */
} ioctl_rec_t;

typedef struct {
    /* configuration */
    uint32_t planes_bitmap;            /* per-VOP plane bitmap returned by GET_FEATURE */
    uint64_t fmt_bitmap[DJI_VOP_MAX_PLANES];
    uint32_t caps[DJI_VOP_MAX_PLANES];
    uint32_t busy_planes;              /* ACQUIRE returns -EBUSY for these plane bits */
    int      fail_ion_alloc_at;        /* 1-based ALLOC call that fails (0 = never) */
    int      pop_returns_nothing;      /* POP_FRAME never returns cookies */
    int      feature_fails;            /* GET_FEATURE returns -EIO */
    /* state */
    int      open_fds;
    int      ion_allocs, ion_frees, next_handle;
    int      mmaps, munmaps;
    uint64_t inflight[16];             /* cookies pushed and not yet returned */
    int      n_inflight;
    int      slept_ms;
    ioctl_rec_t log[MAX_LOG];
    int      n_log;
} mock_t;

static int mock_open(const char *path, int flags, void *user)
{
    mock_t *m = (mock_t *)user;
    (void)flags;
    if (strcmp(path, DJI_VOP_DEV_ION) == 0) { m->open_fds++; return FD_ION; }
    if (strcmp(path, DJI_VOP_DEV_DISPLAY) == 0) { m->open_fds++; return FD_DISP; }
    return DJI_VOP_ERR_ENOENT;
}

static int mock_close(int fd, void *user)
{
    (void)fd;
    ((mock_t *)user)->open_fds--;
    return 0;
}

static void *mock_mmap(size_t len, int prot, int flags, int fd, int64_t off, void *user)
{
    (void)prot; (void)flags; (void)fd; (void)off;
    ((mock_t *)user)->mmaps++;
    return calloc(1, len);
}

static int mock_munmap(void *addr, size_t len, void *user)
{
    (void)len;
    ((mock_t *)user)->munmaps++;
    free(addr);
    return 0;
}

static void mock_sleep(uint32_t ms, void *user) { ((mock_t *)user)->slept_ms += (int)ms; }
static uint64_t mock_now(void *user) { (void)user; return 1234u; }

static int mock_ion(mock_t *m, uint32_t req, void *arg)
{
    switch (req) {
    case DJI_ION_IOC_ALLOC:
        /* { u64 len @0, u64 align @8, u32 heap_id_mask @0x10, u32 flags @0x14, s32 handle @0x18 } */
        m->ion_allocs++;
        if (m->fail_ion_alloc_at && m->ion_allocs == m->fail_ion_alloc_at) return DJI_VOP_ERR_ENOMEM;
        if (rd32(arg, 0x10) != 0xff04u || rd64(arg, 0x08) != 0x400u || rd32(arg, 0x14) != 0u)
            return DJI_VOP_ERR_EINVAL;
        if ((rd64(arg, 0x00) & 0xfffu) != 0u) return DJI_VOP_ERR_EINVAL; /* page-aligned length */
        wr32(arg, 0x18, (uint32_t)(++m->next_handle));
        return 0;
    case DJI_ION_IOC_SHARE: /* { s32 handle @0, s32 fd @4 } */
        wr32(arg, 0x04, (uint32_t)(FD_SHARE + (int32_t)rd32(arg, 0x00)));
        m->open_fds++;
        return 0;
    case DJI_ION_IOC_FREE:
        m->ion_frees++;
        return 0;
    case DJI_ION_IOC_CUSTOM: { /* { u32 cmd @0, u64 arg @8 } */
        uint32_t cmd = rd32(arg, 0x00);
        void *carg = (void *)(uintptr_t)rd64(arg, 0x08);
        if (cmd == DJI_ION_CUSTOM_GET_PA) {          /* { u64 share_fd, phys, size } */
            wr64(carg, 0x08, 0x80000000ull + (rd64(carg, 0x00) << 24));
            wr64(carg, 0x10, 0x40000u);
            return 0;
        }
        if (cmd == DJI_ION_CUSTOM_EXPORT_SHARE_HANDLE) { /* { s32 share_fd; u64 handle @8 } */
            wr64(carg, 0x08, 0xabc00000ull + rd32(carg, 0x00));
            return 0;
        }
        if (cmd == DJI_ION_CUSTOM_PART_SYNC) return 0;
        return DJI_VOP_ERR_EINVAL;
    }
    default:
        return DJI_VOP_ERR_EINVAL;
    }
}

static int mock_disp(mock_t *m, uint32_t req, void *arg)
{
    int32_t vop = (int32_t)rd32(arg, 0x00);
    int32_t plane = (int32_t)rd32(arg, 0x10);

    switch (req) {
    case DJI_DISP_IOC_INIT:
    case DJI_DISP_IOC_CLOSE:
    case DJI_DISP_IOC_VOP_INIT:
    case DJI_DISP_IOC_VOP_CLOSE:
    case DJI_DISP_IOC_VOP_GET_VSYNC:
    case DJI_DISP_IOC_OVL_SET_SCALE:
    case DJI_DISP_IOC_OVL_SET_BLENDING:
    case DJI_DISP_IOC_OVL_SET_CROP:
        return 0;
    case DJI_DISP_IOC_GET_FEATURE:
        if (m->feature_fails) return DJI_VOP_ERR_EIO;
        if (vop == 4 && plane == 9) {          /* global: +0x18 vop_nums, +0x1c vop_bitmap */
            wr32(arg, 0x18, 1u);
            wr32(arg, 0x1c, 0x1u);
        } else if (plane == 9) {               /* per VOP (libduml_hal 0x77f1c..0x77f5c) */
            wr32(arg, 0x18, (uint32_t)vop);
            wr32(arg, 0x1c, 9u);
            wr32(arg, 0x20, m->planes_bitmap); /* planes */
            wr32(arg, 0x30, 0x4u);             /* ports */
            wr32(arg, 0x34, 0x3u);             /* workmodes */
            wr32(arg, 0x38, 0x1u);             /* src */
            wr32(arg, 0x3c, 0x7u);             /* caps */
        } else if (plane >= 0 && plane < (int32_t)DJI_VOP_MAX_PLANES) { /* per plane */
            wr32(arg, 0x18, (uint32_t)plane);
            wr64(arg, 0x20, m->fmt_bitmap[plane]); /* 64-bit format bitmap */
            wr32(arg, 0x30, m->caps[plane]);       /* caps (bit 6 = HW scaler) */
            wr32(arg, 0x34, 0x1u);                 /* src */
        } else {
            return DJI_VOP_ERR_EINVAL;
        }
        return 0;
    case DJI_DISP_IOC_OVL_ACQUIRE:
        return (m->busy_planes & (1u << plane)) ? DJI_VOP_ERR_EBUSY : 0;
    case DJI_DISP_IOC_OVL_PUSH_FRAME:
        if (m->n_inflight < 16) m->inflight[m->n_inflight++] = rd64(arg, 0x90);
        return 0;
    case DJI_DISP_IOC_OVL_POP_FRAME:
    case DJI_DISP_IOC_OVL_RELEASE: {
        /* Hardware keeps the newest frame on scanout: POP returns all but the last pushed one;
         * RELEASE returns everything still held. Cookies at +0x20 (u64[6]), count at +0x18. */
        int keep = (req == DJI_DISP_IOC_OVL_POP_FRAME) ? 1 : 0;
        uint32_t n = 0;
        if (!(m->pop_returns_nothing && req == DJI_DISP_IOC_OVL_POP_FRAME)) {
            while (m->n_inflight > keep && n < DJI_VOP_MAX_POP_FRAMES) {
                wr64(arg, 0x20 + 8u * n, m->inflight[0]);
                memmove(&m->inflight[0], &m->inflight[1], sizeof(uint64_t) * (size_t)(m->n_inflight - 1));
                m->n_inflight--;
                n++;
            }
        }
        wr32(arg, 0x18, n);
        return 0;
    }
    default:
        return DJI_VOP_ERR_EINVAL;   /* anything unexpected (e.g. timing/port ioctls) fails */
    }
}

static int mock_ioctl(int fd, uint32_t req, void *arg, void *user)
{
    mock_t *m = (mock_t *)user;
    int rc = (fd == FD_ION) ? mock_ion(m, req, arg)
           : (fd == FD_DISP) ? mock_disp(m, req, arg) : DJI_VOP_ERR_EINVAL;
    if (m->n_log < MAX_LOG) {
        ioctl_rec_t *r = &m->log[m->n_log++];
        r->req = req;
        r->vop = r->plane = -1;
        if (fd == FD_DISP) {
            r->vop = (int32_t)rd32(arg, 0x00);
            r->plane = (int32_t)rd32(arg, 0x10);
            memcpy(r->snap, arg, DJI_DISP_IOCTL_SIZE);
        }
    }
    return rc;
}

static void mock_init(mock_t *m)
{
    memset(m, 0, sizeof(*m));
    m->planes_bitmap = 0x7fu;                          /* OSD0..3, VIDEO0, GRAPH0, GRAPH1 */
    for (uint32_t p = 0; p < DJI_VOP_MAX_PLANES; p++) m->fmt_bitmap[p] = (1ull << 32); /* ARGB8888 */
    m->fmt_bitmap[4] = (1ull << 1) | (1ull << 2) | (1ull << 4) | (1ull << 6) | (1ull << 32);
    m->caps[4] = 0x40u;                                /* VIDEO0 has the HW scaler */
}

static dji_vop_ops_t mock_ops(mock_t *m)
{
    dji_vop_ops_t o;
    o.open_dev = mock_open;
    o.close_fd = mock_close;
    o.ioctl_fd = mock_ioctl;
    o.mmap_fd = mock_mmap;
    o.munmap_mem = mock_munmap;
    o.sleep_ms = mock_sleep;
    o.now_us = mock_now;
    o.user = m;
    return o;
}

static int count_req(const mock_t *m, uint32_t req)
{
    int n = 0;
    for (int i = 0; i < m->n_log; i++) n += (m->log[i].req == req);
    return n;
}

static const ioctl_rec_t *last_req(const mock_t *m, uint32_t req)
{
    for (int i = m->n_log - 1; i >= 0; i--)
        if (m->log[i].req == req) return &m->log[i];
    return NULL;
}

static int index_of(const mock_t *m, uint32_t req, int from)
{
    for (int i = from; i < m->n_log; i++)
        if (m->log[i].req == req) return i;
    return -1;
}

/* ioctls the backend must NEVER issue while dji_glasses owns VOP 0 */
static int forbidden_seen(const mock_t *m)
{
    static const uint32_t bad[] = {
        0xc4204421u, /* DISP_VOP_S_TIMING */
        0xc4204430u, /* port enable */
        0xc4204431u, /* port disable */
        0xc4204470u, /* set_disp_win (blocked for dji_services by allowx) */
        0xc4204464u, /* plane_src_set (blocked for dji_services by allowx) */
    };
    for (int i = 0; i < m->n_log; i++)
        for (size_t j = 0; j < sizeof(bad) / sizeof(bad[0]); j++)
            if (m->log[i].req == bad[j]) return 1;
    return 0;
}

static void open_default(mock_t *m, dji_vop_ops_t *ops, dji_vop_cfg_t *cfg)
{
    mock_init(m);
    *ops = mock_ops(m);
    dji_vop_cfg_default(cfg);
    cfg->ops = ops;
}

/* ------------------------------------------------------------------------- */
/* Tests                                                                      */
/* ------------------------------------------------------------------------- */

static void test_abi(void)
{
    printf("[abi] ioctl numbers and buffer size\n");
    CHECK(sizeof(dji_disp_ioctl_buf_t) == 0x420u);
    /* _IOWR('D', nr, 0x420) = 0xc0000000 | (0x420 << 16) | ('D' << 8) | nr */
#define IOWR_D(nr) (0xc0000000u | (0x420u << 16) | ((uint32_t)'D' << 8) | (uint32_t)(nr))
    CHECK(DJI_DISP_IOC_INIT == IOWR_D(0x00) && DJI_DISP_IOC_GET_FEATURE == IOWR_D(0x03));
    CHECK(DJI_DISP_IOC_VOP_INIT == IOWR_D(0x10) && DJI_DISP_IOC_VOP_GET_VSYNC == IOWR_D(0x15));
    CHECK(DJI_DISP_IOC_OVL_ACQUIRE == IOWR_D(0x60) && DJI_DISP_IOC_OVL_PUSH_FRAME == IOWR_D(0x62));
    CHECK(DJI_DISP_IOC_OVL_POP_FRAME == IOWR_D(0x63) && DJI_DISP_IOC_OVL_SET_BLENDING == IOWR_D(0x73));
    CHECK(DJI_DISP_IOC_OVL_SET_SCALE == IOWR_D(0x76));
    /* legacy ION: _IOWR('I', nr, size) */
    CHECK(DJI_ION_IOC_ALLOC == (0xc0000000u | (0x20u << 16) | ('I' << 8) | 0x00));
    CHECK(DJI_ION_IOC_CUSTOM == (0xc0000000u | (0x10u << 16) | ('I' << 8) | 0x06));
}

static void test_layout(void)
{
    printf("[layout] plane geometry\n");
    uint32_t pc = 0, total = 0;
    dji_disp_ioctl_plane_t p[4];

    CHECK(dji_vop_calc_layout(DJI_VOP_KAPI_NV12, 640, 240, &pc, p, &total) == 0);
    CHECK(pc == 2 && p[0].stride == 640 && p[0].size == 640u * 240u && p[0].height == 240);
    CHECK(p[1].offset == 640u * 240u && p[1].height == 120 && p[1].size == 640u * 120u);
    CHECK(total == 640u * 240u * 3u / 2u);

    CHECK(dji_vop_calc_layout(DJI_VOP_KAPI_NV12, 720, 288, &pc, p, &total) == 0);
    CHECK(p[0].stride == 768); /* 64-byte aligned */

    CHECK(dji_vop_calc_layout(DJI_VOP_KAPI_ARGB8888, 640, 360, &pc, p, &total) == 0);
    CHECK(pc == 1 && p[0].stride == 2560 && total == 2560u * 360u);

    CHECK(dji_vop_calc_layout(DJI_VOP_KAPI_Y_ONLY, 100, 10, &pc, p, &total) == 0);
    CHECK(p[0].stride == 128 && total == 1280);

    CHECK(dji_vop_calc_layout(DJI_VOP_KAPI_NV12, 641, 240, &pc, p, &total) == DJI_VOP_ERR_EINVAL);
    CHECK(dji_vop_calc_layout(DJI_VOP_KAPI_NV12, 0, 240, &pc, p, &total) == DJI_VOP_ERR_EINVAL);
    CHECK(dji_vop_calc_layout(DJI_VOP_KAPI_I420, 640, 240, &pc, p, &total) == DJI_VOP_ERR_EINVAL);
}

static void test_query_features(void)
{
    printf("[query] DISP_GET_FEATURE parsing (read-only path)\n");
    mock_t m; mock_init(&m);
    dji_vop_ops_t ops = mock_ops(&m);
    dji_vop_features_t f;

    CHECK(dji_vop_query_features(&ops, 0, &f) == 0);
    CHECK(f.vop_nums == 1 && f.vop_bitmap == 1);
    CHECK(f.planes_bitmap == 0x7f && f.ports_bitmap == 0x4 && f.workmodes_bitmap == 0x3);
    CHECK(f.src_bitmap == 0x1 && f.caps_bitmap == 0x7);
    CHECK(f.planes[4].present && f.planes[4].caps == 0x40u);
    CHECK((f.planes[4].fmt_bitmap >> 2) & 1u);
    CHECK(!f.planes[7].present && !f.planes[8].present);
    /* read-only: INIT, 2 + 7 GET_FEATURE, CLOSE — nothing that changes display state */
    CHECK(count_req(&m, DJI_DISP_IOC_GET_FEATURE) == 2 + 7);
    CHECK(count_req(&m, DJI_DISP_IOC_VOP_INIT) == 0);
    CHECK(count_req(&m, DJI_DISP_IOC_OVL_ACQUIRE) == 0);
    CHECK(count_req(&m, DJI_DISP_IOC_CLOSE) == 1);
    CHECK(m.open_fds == 0);

    mock_init(&m);
    ops = mock_ops(&m);
    CHECK(dji_vop_query_features(&ops, 2, &f) == DJI_VOP_ERR_ENODEV); /* VOP 2 not in bitmap */
    CHECK(m.open_fds == 0);
}

static void test_open_default(void)
{
    printf("[open] default config: VIDEO0, NV12, 4:3 pillarbox, order 0\n");
    mock_t m; dji_vop_ops_t ops; dji_vop_cfg_t cfg; dji_vop_ctx_t ctx;
    open_default(&m, &ops, &cfg);

    CHECK(dji_vop_open(&ctx, &cfg) == 0);
    CHECK(ctx.plane_id == DJI_VOP_PLANE_VIDEO0 && ctx.kapi_fmt == DJI_VOP_KAPI_NV12);
    CHECK(ctx.has_hw_scaler == 1 && ctx.ring_count == DJI_VOP_RING_SIZE);
    CHECK(m.ion_allocs == 4 && m.mmaps == 4);

    /* order: INIT < VOP_INIT < ACQUIRE < SET_SCALE < SET_BLENDING */
    int i_init = index_of(&m, DJI_DISP_IOC_INIT, 0);
    int i_vop = index_of(&m, DJI_DISP_IOC_VOP_INIT, 0);
    int i_acq = index_of(&m, DJI_DISP_IOC_OVL_ACQUIRE, 0);
    int i_scl = index_of(&m, DJI_DISP_IOC_OVL_SET_SCALE, 0);
    int i_bld = index_of(&m, DJI_DISP_IOC_OVL_SET_BLENDING, 0);
    CHECK(i_init >= 0 && i_init < i_vop && i_vop < i_acq && i_acq < i_scl && i_scl < i_bld);

    const ioctl_rec_t *s = last_req(&m, DJI_DISP_IOC_OVL_SET_SCALE);
    CHECK(s && s->vop == 0 && s->plane == 4);
    CHECK(s && rd32(s->snap, 0x18) == 1 && rd32(s->snap, 0x1c) == 0 && rd32(s->snap, 0x20) == 1);
    CHECK(s && rd32(s->snap, 0x24) == 1440 && rd32(s->snap, 0x28) == 1080);

    const ioctl_rec_t *b = last_req(&m, DJI_DISP_IOC_OVL_SET_BLENDING);
    CHECK(b && rd32(b->snap, 0x18) == 1 && rd32(b->snap, 0x1c) == 1 && rd32(b->snap, 0x20) == 255);
    CHECK(b && rd32(b->snap, 0x24) == 0 && rd32(b->snap, 0x28) == 0); /* alg 0, order 0: under GUI */
    CHECK(b && rd32(b->snap, 0x2c) == 0 && rd32(b->snap, 0x30) == 240 && rd32(b->snap, 0x34) == 0);
    CHECK(!forbidden_seen(&m));

    dji_vop_close(&ctx);
    CHECK(m.open_fds == 0);
}

static void test_push_cycle(void)
{
    printf("[push] 20 frames through the 4-buffer ring, PUSH_FRAME raw offsets\n");
    mock_t m; dji_vop_ops_t ops; dji_vop_cfg_t cfg; dji_vop_ctx_t ctx;
    open_default(&m, &ops, &cfg);
    CHECK(dji_vop_open(&ctx, &cfg) == 0);

    static uint32_t fb[640 * 240];
    for (size_t i = 0; i < sizeof(fb) / sizeof(fb[0]); i++) fb[i] = 0xffffffffu;
    for (uint32_t f = 0; f < 20; f++) CHECK(dji_vop_push_argb(&ctx, fb, 640, 640, 240, 1000u + f) == 0);
    CHECK(ctx.frames_pushed == 20);
    CHECK(ctx.frames_recycled >= 16);
    CHECK(count_req(&m, DJI_DISP_IOC_OVL_PUSH_FRAME) == 20);

    const ioctl_rec_t *p = last_req(&m, DJI_DISP_IOC_OVL_PUSH_FRAME);
    CHECK(p && p->vop == 0 && p->plane == 4);
    CHECK(p && rd32(p->snap, 0x18) == 20);                                    /* frame_id */
    CHECK(p && rd64(p->snap, 0x20) == 0x40000u);                              /* mem_size (GET_PA) */
    CHECK(p && (rd64(p->snap, 0x28) >> 31) == 1u);                            /* phys_addr (GET_PA) */
    CHECK(p && rd64(p->snap, 0x30) == 0);                                     /* virt_addr */
    CHECK(p && rd32(p->snap, 0x38) == 640 && rd32(p->snap, 0x3c) == 240);     /* width, height */
    CHECK(p && rd64(p->snap, 0x40) == 1019u);                                 /* timestamp */
    CHECK(p && rd32(p->snap, 0x48) == 2);                                     /* plane_count */
    CHECK(p && rd32(p->snap, 0x4c) == 640 && rd32(p->snap, 0x50) == 0);       /* p0 stride, offset */
    CHECK(p && rd32(p->snap, 0x54) == 240 && rd32(p->snap, 0x58) == 153600);  /* p0 height, size */
    CHECK(p && rd32(p->snap, 0x5c) == 640 && rd32(p->snap, 0x60) == 153600);  /* p1 stride, offset */
    CHECK(p && rd32(p->snap, 0x64) == 120 && rd32(p->snap, 0x68) == 76800);   /* p1 height, size */
    CHECK(p && rd32(p->snap, 0x8c) == 2);                                     /* kapi_fmt NV12 */
    CHECK(p && (rd64(p->snap, 0x90) >> 32) == 0x4f444a49u);                   /* cookie tag "ODJI" */
    CHECK(p && (rd64(p->snap, 0x98) & 0xfff00000ull) == 0xabc00000ull);       /* ion_share_handle */
    CHECK(p && rd32(p->snap, 0xa0) == 0);                                     /* is_tiled */

    /* white ARGB -> NV12 studio range: Y=235, U=V=128 */
    const uint8_t *y = (const uint8_t *)ctx.ring[0].vaddr;
    CHECK(y[0] == 235 && y[639] == 235);
    CHECK(y[153600] == 128 && y[153601] == 128);

    dji_vop_close(&ctx);
    CHECK(m.open_fds == 0);
    CHECK(m.ion_frees == 4 && m.munmaps == 4);
}

static void test_ring_exhaustion(void)
{
    printf("[ring] no POP returns -> EAGAIN after 4 frames, in-flight buffers never reused\n");
    mock_t m; dji_vop_ops_t ops; dji_vop_cfg_t cfg; dji_vop_ctx_t ctx;
    open_default(&m, &ops, &cfg);
    m.pop_returns_nothing = 1;
    CHECK(dji_vop_open(&ctx, &cfg) == 0);

    static uint32_t fb[640 * 240];
    for (int f = 0; f < 4; f++) CHECK(dji_vop_push_argb(&ctx, fb, 640, 640, 240, 0) == 0);
    CHECK(dji_vop_push_argb(&ctx, fb, 640, 640, 240, 0) == DJI_VOP_ERR_EAGAIN);
    CHECK(count_req(&m, DJI_DISP_IOC_OVL_PUSH_FRAME) == 4);

    dji_vop_close(&ctx); /* RELEASE drains the 4 in-flight frames */
    CHECK(ctx.frames_drained_on_close == 4);
    CHECK(m.open_fds == 0);
}

static void test_fallback_plane(void)
{
    printf("[fallback] VIDEO0 busy -> OSD0 (ARGB, no scaler), centered native size\n");
    mock_t m; dji_vop_ops_t ops; dji_vop_cfg_t cfg; dji_vop_ctx_t ctx;
    open_default(&m, &ops, &cfg);
    m.busy_planes = 1u << 4;

    CHECK(dji_vop_open(&ctx, &cfg) == 0);
    CHECK(ctx.plane_id == DJI_VOP_PLANE_OSD0);
    CHECK(ctx.kapi_fmt == DJI_VOP_KAPI_ARGB8888);
    CHECK(ctx.has_hw_scaler == 0);
    CHECK(count_req(&m, DJI_DISP_IOC_OVL_SET_SCALE) == 0);
    const ioctl_rec_t *b = last_req(&m, DJI_DISP_IOC_OVL_SET_BLENDING);
    CHECK(b && b->plane == 0);
    CHECK(b && rd32(b->snap, 0x30) == (1920 - 640) / 2 && rd32(b->snap, 0x34) == (1080 - 240) / 2);
    dji_vop_close(&ctx);
    CHECK(m.open_fds == 0);
}

static void test_teardown_order(void)
{
    printf("[close] hide -> wait -> RELEASE -> VOP_CLOSE -> ION free -> DISP_CLOSE\n");
    mock_t m; dji_vop_ops_t ops; dji_vop_cfg_t cfg; dji_vop_ctx_t ctx;
    open_default(&m, &ops, &cfg);
    CHECK(dji_vop_open(&ctx, &cfg) == 0);
    int start = m.n_log;
    int frees_before = m.ion_frees;
    dji_vop_close(&ctx);

    int i_bld = index_of(&m, DJI_DISP_IOC_OVL_SET_BLENDING, start);
    int i_rel = index_of(&m, DJI_DISP_IOC_OVL_RELEASE, start);
    int i_vcl = index_of(&m, DJI_DISP_IOC_VOP_CLOSE, start);
    int i_fre = index_of(&m, DJI_ION_IOC_FREE, start);
    int i_dcl = index_of(&m, DJI_DISP_IOC_CLOSE, start);
    CHECK(i_bld >= 0 && i_bld < i_rel && i_rel < i_vcl && i_vcl < i_fre && i_fre < i_dcl);
    CHECK(i_bld >= 0 && rd32(m.log[i_bld].snap, 0x18) == 0); /* blending disabled before release */
    CHECK(m.slept_ms >= 40);
    CHECK(m.ion_frees - frees_before == 4);
    CHECK(m.open_fds == 0);
    CHECK(!forbidden_seen(&m));

    int n = m.n_log;
    dji_vop_close(&ctx); /* idempotent: no further syscalls */
    CHECK(m.n_log == n && m.open_fds == 0);
}

static void test_failures(void)
{
    printf("[fail] ION alloc #3 fails -> full cleanup, plane released\n");
    mock_t m; dji_vop_ops_t ops; dji_vop_cfg_t cfg; dji_vop_ctx_t ctx;
    open_default(&m, &ops, &cfg);
    m.fail_ion_alloc_at = 3;
    CHECK(dji_vop_open(&ctx, &cfg) == DJI_VOP_ERR_ENOMEM);
    CHECK(count_req(&m, DJI_DISP_IOC_OVL_RELEASE) == 1);
    CHECK(count_req(&m, DJI_DISP_IOC_VOP_CLOSE) == 1);
    CHECK(m.mmaps == 2 && m.munmaps == 2 && m.ion_frees == 2);
    CHECK(m.open_fds == 0);

    printf("[fail] GET_FEATURE unavailable -> still opens VIDEO0 with conservative defaults\n");
    open_default(&m, &ops, &cfg);
    m.feature_fails = 1;
    CHECK(dji_vop_open(&ctx, &cfg) == 0);
    CHECK(ctx.plane_id == DJI_VOP_PLANE_VIDEO0 && ctx.kapi_fmt == DJI_VOP_KAPI_NV12);
    dji_vop_close(&ctx);
    CHECK(m.open_fds == 0);

    printf("[fail] invalid config rejected before any syscall\n");
    open_default(&m, &ops, &cfg);
    cfg.z_order = 9;
    CHECK(dji_vop_open(&ctx, &cfg) == DJI_VOP_ERR_EINVAL);
    CHECK(m.n_log == 0 && m.open_fds == 0);
}

static void test_color(void)
{
    printf("[color] BT.601 studio-range conversion\n");
    uint32_t px[4] = { 0xff000000u, 0xff000000u, 0xff000000u, 0xff000000u };
    uint8_t y[4], uv[2];
    dji_vop_argb_to_nv12(px, 2, 2, 2, y, 2, uv, 2, 0);
    CHECK(y[0] == 16 && y[3] == 16 && uv[0] == 128 && uv[1] == 128);

    for (int i = 0; i < 4; i++) px[i] = 0xffff0000u; /* pure red */
    dji_vop_argb_to_nv12(px, 2, 2, 2, y, 2, uv, 2, 0);
    CHECK(y[0] == 82 && uv[0] == 90 && uv[1] == 240);
    dji_vop_argb_to_nv12(px, 2, 2, 2, y, 2, uv, 2, 1);  /* NV21 order */
    CHECK(uv[0] == 240 && uv[1] == 90);

    uint8_t yo[2];
    uint32_t gb[2] = { 0xff00ff00u, 0xff0000ffu };     /* pure green, pure blue */
    dji_vop_argb_to_yonly(gb, 2, 2, 1, yo, 2);
    CHECK(yo[0] == 144 && yo[1] == 41);
}

static void test_bars(void)
{
    printf("[bars] SMPTE 75%% bars in NV12 / ARGB\n");
    uint32_t pc, total;
    dji_disp_ioctl_plane_t p[4];
    CHECK(dji_vop_calc_layout(DJI_VOP_KAPI_NV12, 640, 240, &pc, p, &total) == 0);
    uint8_t *buf = (uint8_t *)calloc(1, total);
    CHECK(dji_vop_fill_smpte_bars(DJI_VOP_KAPI_NV12, buf, p, 640, 240, 0, 0) == 0);
    CHECK(buf[0] == 180);                                                 /* gray bar luma */
    CHECK(buf[640 * 10 + 100] == 162);                                    /* yellow bar luma */
    CHECK(buf[p[1].offset + 100] == 44 && buf[p[1].offset + 101] == 142); /* yellow U, V */
    free(buf);

    CHECK(dji_vop_calc_layout(DJI_VOP_KAPI_ARGB8888, 64, 8, &pc, p, &total) == 0);
    buf = (uint8_t *)calloc(1, total);
    CHECK(dji_vop_fill_smpte_bars(DJI_VOP_KAPI_ARGB8888, buf, p, 64, 8, 0, 0) == 0);
    CHECK(rd32(buf, 0) == 0xffc0c0c0u);
    free(buf);
    CHECK(dji_vop_fill_smpte_bars(DJI_VOP_KAPI_I420, NULL, p, 64, 8, 0, 0) == DJI_VOP_ERR_EINVAL);
}

int main(void)
{
    test_abi();
    test_layout();
    test_query_features();
    test_open_default();
    test_push_cycle();
    test_ring_exhaustion();
    test_fallback_plane();
    test_teardown_order();
    test_failures();
    test_color();
    test_bars();
    printf("\n%d checks, %d failures -> %s\n", g_checks, g_failures, g_failures ? "FAILED" : "ALL PASS");
    return g_failures ? 1 : 0;
}
