/*
 * dji_vop_display.c — Clean-room MIT hardware VOP display backend for DJI Goggles 3 (E3T)
 *
 * SPDX-License-Identifier: MIT
 *
 * Implements direct /dev/dji_display + /dev/ion ioctls, 4-buffer ION ring buffer
 * management, automatic plane selection (VIDEO0 -> OSD0..3), hardware scaling,
 * Z-order composition under stock GUI (GRAPH0), and fast freestanding integer-only
 * ARGB8888 -> NV12 / Y-only conversion.
 */

#include "dji_vop_display.h"

/* ============================================================================
 * Internal freestanding helpers (zero libc / libm / builtin libcall emission)
 * ============================================================================ */

#define DJI_VOP_COOKIE_TAG 0x4f444a4900000000ULL /* "ODJI" << 32 */

/* Linux aarch64 open/mmap flags */
#define VOP_O_RDWR         2
#define VOP_O_CLOEXEC      02000000
#define VOP_PROT_READ      0x1
#define VOP_PROT_WRITE     0x2
#define VOP_MAP_SHARED     0x01

static inline void vop_memzero(void *dst, size_t n)
{
    volatile uint8_t *p = (volatile uint8_t *)dst;
    while (n >= 8u && (((uintptr_t)p & 7u) == 0u)) {
        *(volatile uint64_t *)p = 0ULL;
        p += 8u;
        n -= 8u;
    }
    while (n-- > 0u) {
        *p++ = 0u;
    }
}

static inline void vop_memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n-- > 0u) {
        *d++ = *s++;
        __asm__ volatile("" ::: "memory");
    }
}

static inline uint32_t vop_align_up_u32(uint32_t v, uint32_t align)
{
    return (v + align - 1u) & ~(align - 1u);
}

static inline size_t vop_align_up_sz(size_t v, size_t align)
{
    return (v + align - 1u) & ~(align - 1u);
}

static inline uint8_t vop_clamp_u8(int32_t v)
{
    if (v < 0) return 0u;
    if (v > 255) return 255u;
    return (uint8_t)v;
}

/* ============================================================================
 * Default Linux aarch64 direct syscall backend (freestanding, zero libc)
 * ============================================================================ */

#if defined(__aarch64__) && !defined(ODJI_VOP_HOST_TEST)

#define VOP_SYS_ioctl         29u
#define VOP_SYS_openat        56u
#define VOP_SYS_close         57u
#define VOP_SYS_nanosleep     101u
#define VOP_SYS_clock_gettime 113u
#define VOP_SYS_munmap        215u
#define VOP_SYS_mmap          222u
#define VOP_AT_FDCWD          (-100)
#define VOP_CLOCK_MONOTONIC   1u

struct vop_timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

static inline int64_t vop_sc6(uint64_t nr, uint64_t a0, uint64_t a1,
                              uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    register uint64_t x8 __asm__("x8") = nr;
    register uint64_t x0 __asm__("x0") = a0;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    register uint64_t x4 __asm__("x4") = a4;
    register uint64_t x5 __asm__("x5") = a5;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                     : "memory");
    return (int64_t)x0;
}

static int vop_sys_open(const char *path, int flags, void *user)
{
    (void)user;
    return (int)vop_sc6(VOP_SYS_openat, (uint64_t)(int64_t)VOP_AT_FDCWD,
                        (uint64_t)(uintptr_t)path, (uint64_t)(uint32_t)flags,
                        0u, 0u, 0u);
}

static int vop_sys_close(int fd, void *user)
{
    (void)user;
    return (int)vop_sc6(VOP_SYS_close, (uint64_t)(uint32_t)fd, 0u, 0u, 0u, 0u, 0u);
}

static int vop_sys_ioctl(int fd, uint32_t req, void *arg, void *user)
{
    (void)user;
    return (int)vop_sc6(VOP_SYS_ioctl, (uint64_t)(uint32_t)fd, (uint64_t)req,
                        (uint64_t)(uintptr_t)arg, 0u, 0u, 0u);
}

static void *vop_sys_mmap(size_t len, int prot, int flags, int fd, int64_t offset, void *user)
{
    (void)user;
    int64_t r = vop_sc6(VOP_SYS_mmap, 0u, (uint64_t)len, (uint64_t)(uint32_t)prot,
                        (uint64_t)(uint32_t)flags, (uint64_t)(uint32_t)fd,
                        (uint64_t)offset);
    if ((uint64_t)r >= (uint64_t)(-4095LL)) {
        return NULL;
    }
    return (void *)(uintptr_t)r;
}

static int vop_sys_munmap(void *addr, size_t len, void *user)
{
    (void)user;
    return (int)vop_sc6(VOP_SYS_munmap, (uint64_t)(uintptr_t)addr, (uint64_t)len,
                        0u, 0u, 0u, 0u);
}

static void vop_sys_sleep_ms(uint32_t ms, void *user)
{
    (void)user;
    struct vop_timespec ts;
    ts.tv_sec  = (int64_t)(ms / 1000u);
    ts.tv_nsec = (int64_t)((ms % 1000u) * 1000000u);
    (void)vop_sc6(VOP_SYS_nanosleep, (uint64_t)(uintptr_t)&ts, 0u, 0u, 0u, 0u, 0u);
}

static uint64_t vop_sys_now_us(void *user)
{
    (void)user;
    struct vop_timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 0;
    (void)vop_sc6(VOP_SYS_clock_gettime, VOP_CLOCK_MONOTONIC,
                  (uint64_t)(uintptr_t)&ts, 0u, 0u, 0u, 0u);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

static int vop_resolve_ops(const dji_vop_ops_t *in_ops, dji_vop_ops_t *out_ops)
{
    if (in_ops != NULL) {
        *out_ops = *in_ops;
    } else {
        out_ops->open_dev   = vop_sys_open;
        out_ops->close_fd   = vop_sys_close;
        out_ops->ioctl_fd   = vop_sys_ioctl;
        out_ops->mmap_fd    = vop_sys_mmap;
        out_ops->munmap_mem = vop_sys_munmap;
        out_ops->sleep_ms   = vop_sys_sleep_ms;
        out_ops->now_us     = vop_sys_now_us;
        out_ops->user       = NULL;
    }
    if (!out_ops->open_dev || !out_ops->close_fd || !out_ops->ioctl_fd ||
        !out_ops->mmap_fd || !out_ops->munmap_mem) {
        return DJI_VOP_ERR_EINVAL;
    }
    return 0;
}

#else /* Host build / ODJI_VOP_HOST_TEST */

static int vop_resolve_ops(const dji_vop_ops_t *in_ops, dji_vop_ops_t *out_ops)
{
    if (in_ops == NULL) {
        return DJI_VOP_ERR_ENOTSUP;
    }
    *out_ops = *in_ops;
    if (!out_ops->open_dev || !out_ops->close_fd || !out_ops->ioctl_fd ||
        !out_ops->mmap_fd || !out_ops->munmap_mem) {
        return DJI_VOP_ERR_EINVAL;
    }
    return 0;
}

#endif

/* ============================================================================
 * Public metadata & layout helpers
 * ============================================================================ */

void dji_vop_cfg_default(dji_vop_cfg_t *cfg)
{
    if (!cfg) return;
    vop_memzero(cfg, sizeof(*cfg));
    cfg->vop_id          = DJI_VOP_LCDC0;
    cfg->preferred_plane = DJI_VOP_PLANE_AUTO;
    cfg->pix_fmt         = DJI_VOP_KAPI_NV12;
    cfg->src_w           = 640u;
    cfg->src_h           = 240u;
    cfg->aspect          = DJI_VOP_ASPECT_4_3;
    cfg->dst_x           = 240u;
    cfg->dst_y           = 0u;
    cfg->dst_w           = 1440u;
    cfg->dst_h           = 1080u;
    cfg->z_order         = 0;    /* Underneath stock GUI GRAPH0 (order=2) and GRAPH1 (order=1) */
    cfg->glb_alpha_val   = 255u;
    cfg->per_pixel_alpha = 0u;
    cfg->use_cached_ion  = 0u;   /* Uncached DMA-coherent by default */
    cfg->swap_uv         = 0u;
    cfg->ops             = NULL;
}

const char *dji_vop_plane_name(int32_t plane_id)
{
    switch (plane_id) {
    case DJI_VOP_PLANE_OSD0:   return "OSD0";
    case DJI_VOP_PLANE_OSD1:   return "OSD1";
    case DJI_VOP_PLANE_OSD2:   return "OSD2";
    case DJI_VOP_PLANE_OSD3:   return "OSD3";
    case DJI_VOP_PLANE_VIDEO0: return "VIDEO0";
    case DJI_VOP_PLANE_GRAPH0: return "GRAPH0";
    case DJI_VOP_PLANE_GRAPH1: return "GRAPH1";
    case DJI_VOP_PLANE_WRB:    return "WRB";
    case DJI_VOP_PLANE_NBLD:   return "NBLD";
    default:                   return "UNKNOWN";
    }
}

const char *dji_vop_fmt_name(dji_vop_kapi_fmt_t fmt)
{
    switch (fmt) {
    case DJI_VOP_KAPI_I420:     return "I420";
    case DJI_VOP_KAPI_NV12:     return "NV12";
    case DJI_VOP_KAPI_NV16:     return "NV16";
    case DJI_VOP_KAPI_Y_ONLY:   return "Y_ONLY";
    case DJI_VOP_KAPI_RGB565:   return "RGB565";
    case DJI_VOP_KAPI_ARGB8888: return "ARGB8888";
    case DJI_VOP_KAPI_RGBA8888: return "RGBA8888";
    case DJI_VOP_KAPI_AUTO:     return "AUTO";
    default:                    return "UNKNOWN";
    }
}

int dji_vop_calc_layout(dji_vop_kapi_fmt_t fmt, uint32_t w, uint32_t h,
                        uint32_t *out_plane_count,
                        dji_disp_ioctl_plane_t out_planes[4],
                        uint32_t *out_total_bytes)
{
    if (w == 0u || h == 0u || w > 4096u || h > 4096u) {
        return DJI_VOP_ERR_EINVAL;
    }

    dji_disp_ioctl_plane_t p[4];
    vop_memzero(p, sizeof(p));
    uint32_t nplanes = 0u;
    uint32_t total = 0u;

    switch (fmt) {
    case DJI_VOP_KAPI_NV12: {
        if ((w & 1u) != 0u || (h & 1u) != 0u) {
            return DJI_VOP_ERR_EINVAL;
        }
        uint32_t stride = vop_align_up_u32(w, 64u);
        uint32_t y_size = stride * h;
        uint32_t uv_h   = h >> 1;
        uint32_t uv_sz  = stride * uv_h;
        p[0].stride = stride;
        p[0].offset = 0u;
        p[0].height = h;
        p[0].size   = y_size;
        p[1].stride = stride;
        p[1].offset = y_size;
        p[1].height = uv_h;
        p[1].size   = uv_sz;
        nplanes = 2u;
        total   = y_size + uv_sz;
        break;
    }
    case DJI_VOP_KAPI_Y_ONLY: {
        uint32_t stride = vop_align_up_u32(w, 64u);
        uint32_t y_size = stride * h;
        p[0].stride = stride;
        p[0].offset = 0u;
        p[0].height = h;
        p[0].size   = y_size;
        nplanes = 1u;
        total   = y_size;
        break;
    }
    case DJI_VOP_KAPI_ARGB8888:
    case DJI_VOP_KAPI_RGBA8888: {
        uint32_t stride = vop_align_up_u32(w * 4u, 64u);
        uint32_t sz     = stride * h;
        p[0].stride = stride;
        p[0].offset = 0u;
        p[0].height = h;
        p[0].size   = sz;
        nplanes = 1u;
        total   = sz;
        break;
    }
    default:
        return DJI_VOP_ERR_EINVAL;
    }

    if (out_plane_count) *out_plane_count = nplanes;
    if (out_planes) {
        for (uint32_t i = 0u; i < 4u; i++) {
            out_planes[i] = p[i];
        }
    }
    if (out_total_bytes) *out_total_bytes = total;
    return 0;
}

/* ============================================================================
 * Internal ioctl & ION helpers
 * ============================================================================ */

static int vop_disp_ioctl(const dji_vop_ops_t *ops, int fd, uint32_t req,
                          dji_disp_ioctl_buf_t *buf)
{
    return ops->ioctl_fd(fd, req, buf, ops->user);
}

static int vop_query_features_fd(const dji_vop_ops_t *ops, int disp_fd,
                                 int32_t vop_id, dji_vop_features_t *out)
{
    if (!out || vop_id < 0 || vop_id >= (int32_t)DJI_VOP_MAX_VOPS) {
        return DJI_VOP_ERR_EINVAL;
    }
    vop_memzero(out, sizeof(*out));
    out->vop_id = vop_id;

    dji_disp_ioctl_buf_t req;

    /* 1. Global VOP enumeration (vop=4, plane=9) */
    vop_memzero(&req, sizeof(req));
    req.hdr.vop_id   = DJI_VOP_QUERY_ALL;
    req.hdr.plane_id = DJI_VOP_PLANE_QUERY_VOP;
    int rc = vop_disp_ioctl(ops, disp_fd, DJI_DISP_IOC_GET_FEATURE, &req);
    if (rc < 0) return rc;

    out->vop_nums   = req.feat_global.vop_nums;
    out->vop_bitmap = req.feat_global.vop_bitmap;

    if ((out->vop_bitmap & (1u << (uint32_t)vop_id)) == 0u) {
        return DJI_VOP_ERR_ENODEV;
    }

    /* 2. Target VOP capabilities & plane bitmap (vop=vop_id, plane=9) */
    vop_memzero(&req, sizeof(req));
    req.hdr.vop_id   = vop_id;
    req.hdr.plane_id = DJI_VOP_PLANE_QUERY_VOP;
    rc = vop_disp_ioctl(ops, disp_fd, DJI_DISP_IOC_GET_FEATURE, &req);
    if (rc < 0) return rc;

    out->plane_nums       = req.feat_vop.plane_nums;
    out->planes_bitmap    = req.feat_vop.planes_bitmap;
    out->ports_bitmap     = req.feat_vop.ports_bitmap;
    out->workmodes_bitmap = req.feat_vop.workmodes_bitmap;
    out->src_bitmap       = req.feat_vop.src_bitmap;
    out->caps_bitmap      = req.feat_vop.caps_bitmap;

    /* 3. Per-plane format bitmask & caps (vop=vop_id, plane=0..8) */
    for (uint32_t p = 0u; p < DJI_VOP_MAX_PLANES; p++) {
        if ((out->planes_bitmap & (1u << p)) == 0u) {
            continue;
        }
        vop_memzero(&req, sizeof(req));
        req.hdr.vop_id   = vop_id;
        req.hdr.plane_id = (int32_t)p;
        rc = vop_disp_ioctl(ops, disp_fd, DJI_DISP_IOC_GET_FEATURE, &req);
        if (rc < 0) return rc;

        out->planes[p].present    = 1u;
        out->planes[p].plane_id   = (int8_t)p;
        out->planes[p].fmt_bitmap = req.feat_plane.fmt_bitmap;
        out->planes[p].caps       = req.feat_plane.caps;
        out->planes[p].src        = req.feat_plane.src;
    }

    return 0;
}

int dji_vop_query_features(const dji_vop_ops_t *in_ops, int32_t vop_id, dji_vop_features_t *out)
{
    if (!out) return DJI_VOP_ERR_EINVAL;

    dji_vop_ops_t ops;
    int rc = vop_resolve_ops(in_ops, &ops);
    if (rc < 0) return rc;

    int fd = ops.open_dev(DJI_VOP_DEV_DISPLAY, VOP_O_RDWR | VOP_O_CLOEXEC, ops.user);
    if (fd < 0) return fd;

    dji_disp_ioctl_buf_t buf;
    vop_memzero(&buf, sizeof(buf));
    rc = vop_disp_ioctl(&ops, fd, DJI_DISP_IOC_INIT, &buf);
    if (rc < 0) {
        (void)ops.close_fd(fd, ops.user);
        return rc;
    }

    rc = vop_query_features_fd(&ops, fd, vop_id, out);

    vop_memzero(&buf, sizeof(buf));
    (void)vop_disp_ioctl(&ops, fd, DJI_DISP_IOC_CLOSE, &buf);
    (void)ops.close_fd(fd, ops.user);
    return rc;
}

static void vop_ion_free_slot(dji_vop_ctx_t *ctx, dji_vop_ion_slot_t *s)
{
    if (!ctx || !s) return;

    if (s->vaddr != NULL) {
        (void)ctx->ops.munmap_mem(s->vaddr, s->alloc_len, ctx->ops.user);
        s->vaddr = NULL;
    }
    if (s->share_fd >= 0) {
        (void)ctx->ops.close_fd(s->share_fd, ctx->ops.user);
        s->share_fd = -1;
    }
    if (s->ion_handle > 0 && ctx->ion_fd >= 0) {
        dji_ion_handle_data_t hd;
        hd.handle = s->ion_handle;
        (void)ctx->ops.ioctl_fd(ctx->ion_fd, DJI_ION_IOC_FREE, &hd, ctx->ops.user);
        s->ion_handle = 0;
    }
    s->share_handle = 0u;
    s->phys_addr    = 0u;
    s->mem_size     = 0u;
    s->alloc_len    = 0u;
    s->state        = DJI_VOP_SLOT_FREE;
}

static int vop_ion_alloc_slot(dji_vop_ctx_t *ctx, uint32_t idx, size_t req_bytes)
{
    dji_vop_ion_slot_t *s = &ctx->ring[idx];
    vop_memzero(s, sizeof(*s));
    s->share_fd = -1;
    s->cookie   = DJI_VOP_COOKIE_TAG | (uint64_t)idx;

    size_t alloc_len = vop_align_up_sz(req_bytes, 4096u);
    if (alloc_len == 0u) return DJI_VOP_ERR_EINVAL;

    /* 1. ION_IOC_ALLOC */
    dji_ion_alloc_data_t ad;
    vop_memzero(&ad, sizeof(ad));
    ad.len          = (uint64_t)alloc_len;
    ad.align        = (uint64_t)DJI_ION_ALIGN_DEFAULT;
    ad.heap_id_mask = DJI_ION_HEAP_MASK_DEFAULT;
    ad.flags        = ctx->use_cached_ion ? DJI_ION_FLAG_CACHED_SYNC : DJI_ION_FLAG_UNCACHED;

    int rc = ctx->ops.ioctl_fd(ctx->ion_fd, DJI_ION_IOC_ALLOC, &ad, ctx->ops.user);
    if (rc < 0) return rc;
    s->ion_handle = ad.handle;
    s->alloc_len  = alloc_len;

    /* 2. ION_IOC_SHARE -> dmabuf share_fd */
    dji_ion_fd_data_t fdd;
    vop_memzero(&fdd, sizeof(fdd));
    fdd.handle = s->ion_handle;
    fdd.fd     = -1;
    rc = ctx->ops.ioctl_fd(ctx->ion_fd, DJI_ION_IOC_SHARE, &fdd, ctx->ops.user);
    if (rc < 0 || fdd.fd < 0) {
        vop_ion_free_slot(ctx, s);
        return (rc < 0) ? rc : DJI_VOP_ERR_EIO;
    }
    s->share_fd = fdd.fd;

    /* 3. mmap(share_fd) */
    void *va = ctx->ops.mmap_fd(alloc_len, VOP_PROT_READ | VOP_PROT_WRITE,
                                VOP_MAP_SHARED, s->share_fd, 0, ctx->ops.user);
    if (va == NULL) {
        vop_ion_free_slot(ctx, s);
        return DJI_VOP_ERR_ENOMEM;
    }
    s->vaddr = va;

    /* 4. ION_IOC_CUSTOM -> ION_CUSTOM_GET_PA */
    dji_ion_get_pa_t gpa;
    vop_memzero(&gpa, sizeof(gpa));
    gpa.share_fd = (uint64_t)(uint32_t)s->share_fd;

    dji_ion_custom_data_t cd;
    vop_memzero(&cd, sizeof(cd));
    cd.cmd = DJI_ION_CUSTOM_GET_PA;
    cd.arg = (uint64_t)(uintptr_t)&gpa;
    rc = ctx->ops.ioctl_fd(ctx->ion_fd, DJI_ION_IOC_CUSTOM, &cd, ctx->ops.user);
    if (rc < 0) {
        vop_ion_free_slot(ctx, s);
        return rc;
    }
    s->phys_addr = gpa.phys_addr;
    s->mem_size  = (gpa.size != 0u) ? gpa.size : (uint64_t)alloc_len;

    /* 5. ION_IOC_CUSTOM -> ION_CUSTOM_EXPORT_SHARE_HANDLE */
    dji_ion_share_handle_t sh;
    vop_memzero(&sh, sizeof(sh));
    sh.share_fd = s->share_fd;

    vop_memzero(&cd, sizeof(cd));
    cd.cmd = DJI_ION_CUSTOM_EXPORT_SHARE_HANDLE;
    cd.arg = (uint64_t)(uintptr_t)&sh;
    rc = ctx->ops.ioctl_fd(ctx->ion_fd, DJI_ION_IOC_CUSTOM, &cd, ctx->ops.user);
    if (rc < 0) {
        vop_ion_free_slot(ctx, s);
        return rc;
    }
    s->share_handle = sh.share_handle;

    /* Clear newly mapped buffer to deterministic black/zero */
    vop_memzero(s->vaddr, alloc_len);
    s->state = DJI_VOP_SLOT_FREE;
    return 0;
}

static int vop_ion_sync_slot(dji_vop_ctx_t *ctx, const dji_vop_ion_slot_t *s, uint32_t dir)
{
    if (!ctx->use_cached_ion) return 0;

    dji_ion_part_sync_t ps;
    vop_memzero(&ps, sizeof(ps));
    ps.share_fd = s->share_fd;
    ps.dir      = dir;
    ps.vaddr    = (uint64_t)(uintptr_t)s->vaddr;
    ps.len      = (uint64_t)s->alloc_len;

    dji_ion_custom_data_t cd;
    vop_memzero(&cd, sizeof(cd));
    cd.cmd = DJI_ION_CUSTOM_PART_SYNC;
    cd.arg = (uint64_t)(uintptr_t)&ps;
    return ctx->ops.ioctl_fd(ctx->ion_fd, DJI_ION_IOC_CUSTOM, &cd, ctx->ops.user);
}

static int vop_fmt_supported(uint64_t fmt_bitmap, dji_vop_kapi_fmt_t fmt)
{
    uint32_t bit = (uint32_t)fmt;
    if (bit == 0u || bit >= 64u) return 0;
    if (fmt_bitmap == 0u) return 1; /* fallback when GET_FEATURE bitmap is absent */
    return ((fmt_bitmap & (1ULL << bit)) != 0u) ? 1 : 0;
}

static dji_vop_kapi_fmt_t vop_pick_auto_fmt(uint64_t fmt_bitmap)
{
    static const dji_vop_kapi_fmt_t pref[3] = {
        DJI_VOP_KAPI_NV12,
        DJI_VOP_KAPI_ARGB8888,
        DJI_VOP_KAPI_Y_ONLY
    };
    for (uint32_t i = 0u; i < 3u; i++) {
        if (vop_fmt_supported(fmt_bitmap, pref[i])) {
            return pref[i];
        }
    }
    return DJI_VOP_KAPI_AUTO;
}

static uint32_t vop_recycle_cookies(dji_vop_ctx_t *ctx, const dji_disp_pop_release_t *pr)
{
    uint32_t n = pr->num_frames;
    if (n > DJI_VOP_MAX_POP_FRAMES) {
        n = DJI_VOP_MAX_POP_FRAMES;
    }
    uint32_t freed = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        uint64_t c = pr->cookies[i];
        if (c == 0u) continue;
        for (uint32_t s = 0u; s < ctx->ring_count; s++) {
            if (ctx->ring[s].cookie == c) {
                if (ctx->ring[s].state == DJI_VOP_SLOT_IN_FLIGHT) {
                    ctx->ring[s].state = DJI_VOP_SLOT_FREE;
                    ctx->frames_recycled++;
                    freed++;
                }
                break;
            }
        }
    }
    return freed;
}

/* ============================================================================
 * Open / Close / Scale / Blending
 * ============================================================================ */

static int vop_apply_geometry(dji_vop_ctx_t *ctx, dji_vop_aspect_t aspect,
                              uint32_t cx, uint32_t cy, uint32_t cw, uint32_t ch)
{
    uint32_t dst_x = 0u, dst_y = 0u, dst_w = 0u, dst_h = 0u;

    if (aspect == DJI_VOP_ASPECT_4_3) {
        dst_w = 1440u;
        dst_h = 1080u;
        dst_x = 240u;
        dst_y = 0u;
    } else if (aspect == DJI_VOP_ASPECT_16_9) {
        dst_w = 1920u;
        dst_h = 1080u;
        dst_x = 0u;
        dst_y = 0u;
    } else {
        dst_w = (cw != 0u) ? cw : ctx->src_w;
        dst_h = (ch != 0u) ? ch : ctx->src_h;
        dst_x = cx;
        dst_y = cy;
    }

    ctx->scale_active = 0;

    if (ctx->has_hw_scaler) {
        dji_disp_ioctl_buf_t req;
        vop_memzero(&req, sizeof(req));
        req.hdr.vop_id           = ctx->vop_id;
        req.hdr.plane_id         = ctx->plane_id;
        req.scale.scale_enable   = 1u;
        req.scale.scale_vsfirst  = 0u;
        req.scale.type           = DJI_VOP_SCALE_FIX_OUTPUT;
        req.scale.hsize          = dst_w;
        req.scale.vsize          = dst_h;
        int rc = vop_disp_ioctl(&ctx->ops, ctx->disp_fd, DJI_DISP_IOC_OVL_SET_SCALE, &req);
        if (rc < 0) return rc;
        ctx->scale_active = 1;
    } else if (aspect != DJI_VOP_ASPECT_CUSTOM) {
        /* Fallback plane without HW scaler: center native frame inside 1920x1080 panel */
        dst_w = ctx->src_w;
        dst_h = ctx->src_h;
        dst_x = (DJI_VOP_PANEL_W > dst_w) ? ((DJI_VOP_PANEL_W - dst_w) >> 1) : 0u;
        dst_y = (DJI_VOP_PANEL_H > dst_h) ? ((DJI_VOP_PANEL_H - dst_h) >> 1) : 0u;
    }

    ctx->dst_x = dst_x;
    ctx->dst_y = dst_y;
    ctx->dst_w = dst_w;
    ctx->dst_h = dst_h;

    return dji_vop_set_blending(ctx, 1u, ctx->z_order,
                                ctx->glb_alpha_en, ctx->glb_alpha_val,
                                ctx->dst_x, ctx->dst_y);
}

int dji_vop_set_blending(dji_vop_ctx_t *ctx, uint32_t enable, int8_t z_order,
                         uint8_t glb_alpha_en, uint8_t glb_alpha_val,
                         uint32_t hoffset, uint32_t voffset)
{
    if (!ctx || !ctx->plane_acquired || z_order < 0 || z_order >= (int8_t)DJI_VOP_MAX_PLANES) {
        return DJI_VOP_ERR_EINVAL;
    }

    dji_disp_ioctl_buf_t req;
    vop_memzero(&req, sizeof(req));
    req.hdr.vop_id               = ctx->vop_id;
    req.hdr.plane_id             = ctx->plane_id;
    req.blending.blending_enable = enable ? 1u : 0u;
    req.blending.glb_alpha_en    = glb_alpha_en ? 1u : 0u;
    req.blending.glb_alpha_val   = (uint32_t)glb_alpha_val;
    req.blending.alg             = 0u;
    req.blending.order           = (int32_t)z_order;
    req.blending.pos_mode        = DJI_VOP_POS_FREE;
    req.blending.hoffset         = hoffset;
    req.blending.voffset         = voffset;

    int rc = vop_disp_ioctl(&ctx->ops, ctx->disp_fd, DJI_DISP_IOC_OVL_SET_BLENDING, &req);
    if (rc == 0) {
        ctx->z_order       = z_order;
        ctx->glb_alpha_en  = glb_alpha_en ? 1u : 0u;
        ctx->glb_alpha_val = glb_alpha_val;
        ctx->dst_x         = hoffset;
        ctx->dst_y         = voffset;
    }
    return rc;
}

int dji_vop_set_aspect(dji_vop_ctx_t *ctx, dji_vop_aspect_t aspect,
                       uint32_t custom_x, uint32_t custom_y,
                       uint32_t custom_w, uint32_t custom_h)
{
    if (!ctx || !ctx->plane_acquired) return DJI_VOP_ERR_EINVAL;
    return vop_apply_geometry(ctx, aspect, custom_x, custom_y, custom_w, custom_h);
}

int dji_vop_open(dji_vop_ctx_t *ctx, const dji_vop_cfg_t *in_cfg)
{
    if (!ctx) return DJI_VOP_ERR_EINVAL;

    dji_vop_cfg_t cfg;
    if (in_cfg != NULL) {
        cfg = *in_cfg;
    } else {
        dji_vop_cfg_default(&cfg);
    }

    if (cfg.vop_id < 0 || cfg.vop_id >= (int32_t)DJI_VOP_MAX_VOPS ||
        cfg.src_w == 0u || cfg.src_h == 0u ||
        cfg.z_order < 0 || cfg.z_order >= (int8_t)DJI_VOP_MAX_PLANES) {
        return DJI_VOP_ERR_EINVAL;
    }
    if (cfg.preferred_plane != DJI_VOP_PLANE_AUTO &&
        (cfg.preferred_plane < 0 || cfg.preferred_plane >= (int32_t)DJI_VOP_MAX_PLANES)) {
        return DJI_VOP_ERR_EINVAL;
    }

    vop_memzero(ctx, sizeof(*ctx));
    ctx->disp_fd  = -1;
    ctx->ion_fd   = -1;
    ctx->plane_id = -1;
    for (uint32_t i = 0u; i < DJI_VOP_RING_SIZE; i++) {
        ctx->ring[i].share_fd = -1;
    }

    int rc = vop_resolve_ops(cfg.ops, &ctx->ops);
    if (rc < 0) return rc;

    ctx->vop_id         = cfg.vop_id;
    ctx->src_w          = cfg.src_w;
    ctx->src_h          = cfg.src_h;
    ctx->z_order        = cfg.z_order;
    ctx->glb_alpha_val  = cfg.glb_alpha_val;
    ctx->use_cached_ion = cfg.use_cached_ion ? 1u : 0u;
    ctx->swap_uv        = cfg.swap_uv ? 1u : 0u;

    /* 1. Open /dev/ion and /dev/dji_display */
    ctx->ion_fd = ctx->ops.open_dev(DJI_VOP_DEV_ION, VOP_O_RDWR | VOP_O_CLOEXEC, ctx->ops.user);
    if (ctx->ion_fd < 0) {
        rc = ctx->ion_fd;
        goto fail;
    }

    ctx->disp_fd = ctx->ops.open_dev(DJI_VOP_DEV_DISPLAY, VOP_O_RDWR | VOP_O_CLOEXEC, ctx->ops.user);
    if (ctx->disp_fd < 0) {
        rc = ctx->disp_fd;
        goto fail;
    }

    /* 2. DISP_INIT (0xc4204400) */
    dji_disp_ioctl_buf_t req;
    vop_memzero(&req, sizeof(req));
    rc = vop_disp_ioctl(&ctx->ops, ctx->disp_fd, DJI_DISP_IOC_INIT, &req);
    if (rc < 0) goto fail;
    ctx->disp_inited = 1;

    /* 3. Read-only feature discovery via DISP_GET_FEATURE (0xc4204403) */
    dji_vop_features_t feat;
    int feat_ok = (vop_query_features_fd(&ctx->ops, ctx->disp_fd, ctx->vop_id, &feat) == 0);

    /* 4. Open VOP via DISP_VOP_INIT (0xc4204410) — NEVER call timing_set or port_enable */
    vop_memzero(&req, sizeof(req));
    req.hdr.vop_id    = ctx->vop_id;
    req.vop_init.mode = 0u;
    rc = vop_disp_ioctl(&ctx->ops, ctx->disp_fd, DJI_DISP_IOC_VOP_INIT, &req);
    if (rc < 0) goto fail;
    ctx->vop_opened = 1;

    /* 5. Plane selection & acquisition (auto: VIDEO0 -> OSD0..3) */
    int32_t candidates[5];
    uint32_t num_candidates = 0u;
    if (cfg.preferred_plane == DJI_VOP_PLANE_AUTO) {
        candidates[0] = DJI_VOP_PLANE_VIDEO0;
        candidates[1] = DJI_VOP_PLANE_OSD0;
        candidates[2] = DJI_VOP_PLANE_OSD1;
        candidates[3] = DJI_VOP_PLANE_OSD2;
        candidates[4] = DJI_VOP_PLANE_OSD3;
        num_candidates = 5u;
    } else {
        candidates[0] = cfg.preferred_plane;
        num_candidates = 1u;
    }

    int last_err = DJI_VOP_ERR_ENODEV;
    uint32_t passes = (cfg.preferred_plane == DJI_VOP_PLANE_AUTO && cfg.pix_fmt != DJI_VOP_KAPI_AUTO) ? 2u : 1u;

    for (uint32_t pass = 0u; pass < passes && !ctx->plane_acquired; pass++) {
        for (uint32_t ci = 0u; ci < num_candidates; ci++) {
            int32_t pid = candidates[ci];
            uint64_t fmt_bmp = 0u;
            uint32_t pcaps = DJI_VOP_CAP_SCALE; /* conservative default only if feat_ok == 0 */

            if (feat_ok) {
                if (!feat.planes[pid].present) continue;
                fmt_bmp = feat.planes[pid].fmt_bitmap;
                pcaps   = feat.planes[pid].caps;
            }

            dji_vop_kapi_fmt_t chosen_fmt = cfg.pix_fmt;
            if (chosen_fmt == DJI_VOP_KAPI_AUTO || pass == 1u) {
                chosen_fmt = vop_pick_auto_fmt(fmt_bmp);
                if (chosen_fmt == DJI_VOP_KAPI_AUTO) {
                    last_err = DJI_VOP_ERR_ENOTSUP;
                    continue;
                }
            } else if (feat_ok && !vop_fmt_supported(fmt_bmp, chosen_fmt)) {
                last_err = DJI_VOP_ERR_ENOTSUP;
                continue;
            }

            /* Validate geometry for this format before acquiring */
            uint32_t test_pc = 0u, test_bytes = 0u;
            dji_disp_ioctl_plane_t test_planes[4];
            if (dji_vop_calc_layout(chosen_fmt, ctx->src_w, ctx->src_h,
                                    &test_pc, test_planes, &test_bytes) < 0) {
                last_err = DJI_VOP_ERR_EINVAL;
                continue;
            }

            vop_memzero(&req, sizeof(req));
            req.hdr.vop_id   = ctx->vop_id;
            req.hdr.plane_id = pid;
            rc = vop_disp_ioctl(&ctx->ops, ctx->disp_fd, DJI_DISP_IOC_OVL_ACQUIRE, &req);
            if (rc == 0) {
                ctx->plane_acquired   = 1;
                ctx->plane_id         = pid;
                ctx->kapi_fmt         = chosen_fmt;
                ctx->plane_caps       = pcaps;
                ctx->plane_fmt_bitmap = fmt_bmp;
                ctx->has_hw_scaler    = ((pcaps & DJI_VOP_CAP_SCALE) != 0u) ? 1 : 0;
                ctx->plane_count      = test_pc;
                ctx->frame_bytes      = test_bytes;
                for (uint32_t j = 0u; j < 4u; j++) {
                    ctx->planes[j] = test_planes[j];
                }
                break;
            }
            last_err = rc;
        }
    }

    if (!ctx->plane_acquired) {
        rc = last_err;
        goto fail;
    }

    ctx->glb_alpha_en = (ctx->kapi_fmt == DJI_VOP_KAPI_ARGB8888 && cfg.per_pixel_alpha) ? 0u : 1u;

    /* 6. Allocate 4-buffer ION ring */
    for (uint32_t i = 0u; i < DJI_VOP_RING_SIZE; i++) {
        rc = vop_ion_alloc_slot(ctx, i, (size_t)ctx->frame_bytes);
        if (rc < 0) goto fail;
        ctx->ring_count = i + 1u;
    }

    /* 7. Configure hardware scaling (SET_SCALE) & Z-order blending (SET_BLENDING) */
    rc = vop_apply_geometry(ctx, cfg.aspect, cfg.dst_x, cfg.dst_y, cfg.dst_w, cfg.dst_h);
    if (rc < 0) goto fail;

    return 0;

fail:
    dji_vop_close(ctx);
    return rc;
}

void dji_vop_close(dji_vop_ctx_t *ctx)
{
    if (!ctx) return;

    dji_disp_ioctl_buf_t req;

    /* 1. Release plane first so hardware stops scanning out & drains in-flight cookies */
    if (ctx->plane_acquired && ctx->disp_fd >= 0) {
        /* Best-effort hide plane before releasing */
        vop_memzero(&req, sizeof(req));
        req.hdr.vop_id               = ctx->vop_id;
        req.hdr.plane_id             = ctx->plane_id;
        req.blending.blending_enable = 0u;
        req.blending.glb_alpha_en    = ctx->glb_alpha_en;
        req.blending.glb_alpha_val   = 0u;
        req.blending.order           = (int32_t)ctx->z_order;
        req.blending.pos_mode        = DJI_VOP_POS_FREE;
        (void)vop_disp_ioctl(&ctx->ops, ctx->disp_fd, DJI_DISP_IOC_OVL_SET_BLENDING, &req);

        /* Let >= 1 frame period elapse (~40 ms covers 25..60 Hz) so the VOP stops
         * scanning out the last pushed buffer before it is released and freed. */
        if (ctx->ops.sleep_ms) {
            ctx->ops.sleep_ms(40u, ctx->ops.user);
        }

        /* Release plane and reclaim any frames still held by VOP DMA */
        vop_memzero(&req, sizeof(req));
        req.hdr.vop_id   = ctx->vop_id;
        req.hdr.plane_id = ctx->plane_id;
        if (vop_disp_ioctl(&ctx->ops, ctx->disp_fd, DJI_DISP_IOC_OVL_RELEASE, &req) == 0) {
            ctx->frames_drained_on_close += vop_recycle_cookies(ctx, &req.pop_release);
        }
        ctx->plane_acquired = 0;
    }

    /* 2. Close VOP instance (refcounted in kernel; never alters timing/ports) */
    if (ctx->vop_opened && ctx->disp_fd >= 0) {
        vop_memzero(&req, sizeof(req));
        req.hdr.vop_id = ctx->vop_id;
        (void)vop_disp_ioctl(&ctx->ops, ctx->disp_fd, DJI_DISP_IOC_VOP_CLOSE, &req);
        ctx->vop_opened = 0;
    }

    /* 3. Unmap and free all ION ring buffers now that DMA scanout has stopped */
    for (uint32_t i = 0u; i < DJI_VOP_RING_SIZE; i++) {
        vop_ion_free_slot(ctx, &ctx->ring[i]);
    }
    ctx->ring_count = 0u;

    if (ctx->ion_fd >= 0) {
        (void)ctx->ops.close_fd(ctx->ion_fd, ctx->ops.user);
        ctx->ion_fd = -1;
    }

    /* 4. DISP_CLOSE + close /dev/dji_display */
    if (ctx->disp_inited && ctx->disp_fd >= 0) {
        vop_memzero(&req, sizeof(req));
        (void)vop_disp_ioctl(&ctx->ops, ctx->disp_fd, DJI_DISP_IOC_CLOSE, &req);
        ctx->disp_inited = 0;
    }
    if (ctx->disp_fd >= 0) {
        (void)ctx->ops.close_fd(ctx->disp_fd, ctx->ops.user);
        ctx->disp_fd = -1;
    }
}

/* ============================================================================
 * Frame lifecycle: VSYNC, POP_FRAME recycling, slot acquisition, PUSH_FRAME
 * ============================================================================ */

int dji_vop_wait_vsync(dji_vop_ctx_t *ctx)
{
    if (!ctx || !ctx->vop_opened || ctx->disp_fd < 0) {
        return DJI_VOP_ERR_EINVAL;
    }
    dji_disp_ioctl_buf_t req;
    vop_memzero(&req, sizeof(req));
    req.hdr.vop_id = ctx->vop_id;
    return vop_disp_ioctl(&ctx->ops, ctx->disp_fd, DJI_DISP_IOC_VOP_GET_VSYNC, &req);
}

int dji_vop_poll_recycle(dji_vop_ctx_t *ctx)
{
    if (!ctx || !ctx->plane_acquired || ctx->disp_fd < 0) {
        return DJI_VOP_ERR_EINVAL;
    }
    dji_disp_ioctl_buf_t req;
    vop_memzero(&req, sizeof(req));
    req.hdr.vop_id   = ctx->vop_id;
    req.hdr.plane_id = ctx->plane_id;
    int rc = vop_disp_ioctl(&ctx->ops, ctx->disp_fd, DJI_DISP_IOC_OVL_POP_FRAME, &req);
    ctx->pop_calls++;
    if (rc < 0) return rc;
    if (req.pop_release.num_frames > DJI_VOP_MAX_POP_FRAMES) {
        return DJI_VOP_ERR_EIO;
    }
    return (int)vop_recycle_cookies(ctx, &req.pop_release);
}

int dji_vop_acquire_slot(dji_vop_ctx_t *ctx, uint32_t *out_slot_idx, int wait_vsync)
{
    if (!ctx || !out_slot_idx || !ctx->plane_acquired || ctx->ring_count == 0u) {
        return DJI_VOP_ERR_EINVAL;
    }

    for (uint32_t attempt = 0u; attempt < 3u; attempt++) {
        /* Always drain completed frames first */
        (void)dji_vop_poll_recycle(ctx);

        for (uint32_t k = 0u; k < ctx->ring_count; k++) {
            uint32_t idx = (ctx->next_slot + k) % ctx->ring_count;
            if (ctx->ring[idx].state == DJI_VOP_SLOT_FREE) {
                *out_slot_idx = idx;
                return 0;
            }
        }

        if (!wait_vsync) {
            break;
        }
        int vrc = dji_vop_wait_vsync(ctx);
        if (vrc < 0) {
            break;
        }
    }

    return DJI_VOP_ERR_EAGAIN;
}

int dji_vop_submit_slot(dji_vop_ctx_t *ctx, uint32_t slot_idx,
                        uint32_t frame_w, uint32_t frame_h, uint64_t timestamp_us)
{
    if (!ctx || !ctx->plane_acquired || slot_idx >= ctx->ring_count) {
        return DJI_VOP_ERR_EINVAL;
    }
    dji_vop_ion_slot_t *s = &ctx->ring[slot_idx];
    if (s->state != DJI_VOP_SLOT_FREE) {
        return DJI_VOP_ERR_EBUSY;
    }

    uint32_t w = (frame_w != 0u) ? frame_w : ctx->src_w;
    uint32_t h = (frame_h != 0u) ? frame_h : ctx->src_h;

    uint32_t pcount = 0u;
    uint32_t fbytes = 0u;
    dji_disp_ioctl_plane_t planes[4];
    int rc = dji_vop_calc_layout(ctx->kapi_fmt, w, h, &pcount, planes, &fbytes);
    if (rc < 0 || (size_t)fbytes > s->alloc_len) {
        return DJI_VOP_ERR_EINVAL;
    }

    /* Clean CPU cache to RAM if ION buffer is cached */
    rc = vop_ion_sync_slot(ctx, s, DJI_ION_SYNC_DIR_CLEAN);
    if (rc < 0) return rc;

    dji_disp_ioctl_buf_t req;
    vop_memzero(&req, sizeof(req));
    req.hdr.vop_id                   = ctx->vop_id;
    req.hdr.plane_id                 = ctx->plane_id;
    req.push_frame.frame_id          = ++ctx->frame_seq;
    req.push_frame.mem_size          = s->mem_size;
    req.push_frame.phys_addr         = s->phys_addr;
    req.push_frame.virt_addr         = 0ULL;
    req.push_frame.width             = w;
    req.push_frame.height            = h;
    req.push_frame.timestamp         = timestamp_us;
    req.push_frame.plane_count       = pcount;
    for (uint32_t i = 0u; i < 4u; i++) {
        req.push_frame.planes[i] = planes[i];
    }
    req.push_frame.kapi_fmt          = (int32_t)ctx->kapi_fmt;
    req.push_frame.user_cookie       = s->cookie;
    req.push_frame.ion_share_handle  = s->share_handle;
    req.push_frame.is_tiled          = 0u;

    rc = vop_disp_ioctl(&ctx->ops, ctx->disp_fd, DJI_DISP_IOC_OVL_PUSH_FRAME, &req);
    if (rc < 0) return rc;

    s->state       = DJI_VOP_SLOT_IN_FLIGHT;
    ctx->next_slot = (slot_idx + 1u) % ctx->ring_count;
    ctx->frames_pushed++;
    return 0;
}

/* ============================================================================
 * Fast integer-only pixel converters (zero libm, zero floating point)
 * ============================================================================ */

void dji_vop_argb_to_nv12(const uint32_t *src_argb, uint32_t src_stride_px,
                          uint32_t width, uint32_t height,
                          uint8_t *dst_y, uint32_t y_stride,
                          uint8_t *dst_uv, uint32_t uv_stride,
                          int swap_uv)
{
    if (!src_argb || !dst_y || !dst_uv) return;
    uint32_t w2 = width & ~1u;
    uint32_t h2 = height & ~1u;

    for (uint32_t y = 0u; y < h2; y += 2u) {
        const uint32_t *s0 = src_argb + (size_t)y * src_stride_px;
        const uint32_t *s1 = src_argb + (size_t)(y + 1u) * src_stride_px;
        uint8_t *dy0 = dst_y + (size_t)y * y_stride;
        uint8_t *dy1 = dst_y + (size_t)(y + 1u) * y_stride;
        uint8_t *duv = dst_uv + (size_t)(y >> 1) * uv_stride;

        for (uint32_t x = 0u; x < w2; x += 2u) {
            uint32_t p00 = s0[x];
            uint32_t p01 = s0[x + 1u];
            uint32_t p10 = s1[x];
            uint32_t p11 = s1[x + 1u];

            int32_t r00 = (int32_t)((p00 >> 16) & 0xffu);
            int32_t g00 = (int32_t)((p00 >>  8) & 0xffu);
            int32_t b00 = (int32_t)( p00        & 0xffu);

            int32_t r01 = (int32_t)((p01 >> 16) & 0xffu);
            int32_t g01 = (int32_t)((p01 >>  8) & 0xffu);
            int32_t b01 = (int32_t)( p01        & 0xffu);

            int32_t r10 = (int32_t)((p10 >> 16) & 0xffu);
            int32_t g10 = (int32_t)((p10 >>  8) & 0xffu);
            int32_t b10 = (int32_t)( p10        & 0xffu);

            int32_t r11 = (int32_t)((p11 >> 16) & 0xffu);
            int32_t g11 = (int32_t)((p11 >>  8) & 0xffu);
            int32_t b11 = (int32_t)( p11        & 0xffu);

            /* BT.601 studio range: Y in [16..235] */
            dy0[x]      = (uint8_t)(((66 * r00 + 129 * g00 + 25 * b00 + 128) >> 8) + 16);
            dy0[x + 1u] = (uint8_t)(((66 * r01 + 129 * g01 + 25 * b01 + 128) >> 8) + 16);
            dy1[x]      = (uint8_t)(((66 * r10 + 129 * g10 + 25 * b10 + 128) >> 8) + 16);
            dy1[x + 1u] = (uint8_t)(((66 * r11 + 129 * g11 + 25 * b11 + 128) >> 8) + 16);

            /* 2x2 box-averaged RGB for 4:2:0 chroma subsampling (U, V in [16..240]) */
            int32_t ra = (r00 + r01 + r10 + r11 + 2) >> 2;
            int32_t ga = (g00 + g01 + g10 + g11 + 2) >> 2;
            int32_t ba = (b00 + b01 + b10 + b11 + 2) >> 2;

            uint8_t u = vop_clamp_u8(((-38 * ra - 74 * ga + 112 * ba + 128) >> 8) + 128);
            uint8_t v = vop_clamp_u8(((112 * ra - 94 * ga -  18 * ba + 128) >> 8) + 128);

            if (swap_uv) {
                duv[x]      = v;
                duv[x + 1u] = u;
            } else {
                duv[x]      = u;
                duv[x + 1u] = v;
            }
        }
    }
}

void dji_vop_argb_to_yonly(const uint32_t *src_argb, uint32_t src_stride_px,
                           uint32_t width, uint32_t height,
                           uint8_t *dst_y, uint32_t y_stride)
{
    if (!src_argb || !dst_y) return;

    for (uint32_t y = 0u; y < height; y++) {
        const uint32_t *s = src_argb + (size_t)y * src_stride_px;
        uint8_t *d = dst_y + (size_t)y * y_stride;
        for (uint32_t x = 0u; x < width; x++) {
            uint32_t px = s[x];
            int32_t r = (int32_t)((px >> 16) & 0xffu);
            int32_t g = (int32_t)((px >>  8) & 0xffu);
            int32_t b = (int32_t)( px        & 0xffu);
            d[x] = (uint8_t)(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
        }
    }
}

void dji_vop_argb_copy(const uint32_t *src_argb, uint32_t src_stride_px,
                       uint32_t width, uint32_t height,
                       uint8_t *dst_argb, uint32_t dst_stride_bytes)
{
    if (!src_argb || !dst_argb) return;

    for (uint32_t y = 0u; y < height; y++) {
        const uint32_t *s = src_argb + (size_t)y * src_stride_px;
        uint32_t *d = (uint32_t *)(dst_argb + (size_t)y * dst_stride_bytes);
        for (uint32_t x = 0u; x < width; x++) {
            d[x] = s[x];
        }
        __asm__ volatile("" ::: "memory");
    }
}

int dji_vop_push_argb(dji_vop_ctx_t *ctx,
                      const uint32_t *src_argb, uint32_t src_stride_px,
                      uint32_t src_w, uint32_t src_h,
                      uint64_t timestamp_us)
{
    if (!ctx || !src_argb || !ctx->plane_acquired || src_w == 0u || src_h == 0u) {
        return DJI_VOP_ERR_EINVAL;
    }

    uint32_t pcount = 0u, fbytes = 0u;
    dji_disp_ioctl_plane_t planes[4];
    int rc = dji_vop_calc_layout(ctx->kapi_fmt, src_w, src_h, &pcount, planes, &fbytes);
    if (rc < 0) return rc;

    uint32_t slot_idx = 0u;
    rc = dji_vop_acquire_slot(ctx, &slot_idx, 1);
    if (rc < 0) return rc;

    dji_vop_ion_slot_t *s = &ctx->ring[slot_idx];
    if ((size_t)fbytes > s->alloc_len) {
        return DJI_VOP_ERR_EINVAL;
    }

    uint8_t *base = (uint8_t *)s->vaddr;
    switch (ctx->kapi_fmt) {
    case DJI_VOP_KAPI_NV12:
        dji_vop_argb_to_nv12(src_argb, src_stride_px, src_w, src_h,
                             base + planes[0].offset, planes[0].stride,
                             base + planes[1].offset, planes[1].stride,
                             (int)ctx->swap_uv);
        break;
    case DJI_VOP_KAPI_Y_ONLY:
        dji_vop_argb_to_yonly(src_argb, src_stride_px, src_w, src_h,
                              base + planes[0].offset, planes[0].stride);
        break;
    case DJI_VOP_KAPI_ARGB8888:
        dji_vop_argb_copy(src_argb, src_stride_px, src_w, src_h,
                          base + planes[0].offset, planes[0].stride);
        break;
    default:
        return DJI_VOP_ERR_ENOTSUP;
    }

    return dji_vop_submit_slot(ctx, slot_idx, src_w, src_h, timestamp_us);
}

int dji_vop_push_nv12(dji_vop_ctx_t *ctx,
                      const uint8_t *src_y, uint32_t src_y_stride,
                      const uint8_t *src_uv, uint32_t src_uv_stride,
                      uint32_t w, uint32_t h,
                      uint64_t timestamp_us)
{
    if (!ctx || !src_y || !src_uv || !ctx->plane_acquired ||
        ctx->kapi_fmt != DJI_VOP_KAPI_NV12) {
        return DJI_VOP_ERR_EINVAL;
    }

    uint32_t pcount = 0u, fbytes = 0u;
    dji_disp_ioctl_plane_t planes[4];
    int rc = dji_vop_calc_layout(DJI_VOP_KAPI_NV12, w, h, &pcount, planes, &fbytes);
    if (rc < 0) return rc;

    uint32_t slot_idx = 0u;
    rc = dji_vop_acquire_slot(ctx, &slot_idx, 1);
    if (rc < 0) return rc;

    dji_vop_ion_slot_t *s = &ctx->ring[slot_idx];
    if ((size_t)fbytes > s->alloc_len) {
        return DJI_VOP_ERR_EINVAL;
    }

    uint8_t *dst_y  = (uint8_t *)s->vaddr + planes[0].offset;
    uint8_t *dst_uv = (uint8_t *)s->vaddr + planes[1].offset;

    for (uint32_t y = 0u; y < h; y++) {
        vop_memcpy(dst_y + (size_t)y * planes[0].stride,
                   src_y + (size_t)y * src_y_stride, w);
    }
    uint32_t uv_h = h >> 1;
    for (uint32_t y = 0u; y < uv_h; y++) {
        vop_memcpy(dst_uv + (size_t)y * planes[1].stride,
                   src_uv + (size_t)y * src_uv_stride, w);
    }

    return dji_vop_submit_slot(ctx, slot_idx, w, h, timestamp_us);
}

/* ============================================================================
 * SMPTE 75% color bars generator (NV12, Y_ONLY, ARGB8888)
 * ============================================================================ */

int dji_vop_fill_smpte_bars(dji_vop_kapi_fmt_t fmt, uint8_t *buf,
                            const dji_disp_ioctl_plane_t planes[4],
                            uint32_t width, uint32_t height,
                            uint32_t frame_idx, int swap_uv)
{
    if (!buf || !planes || width == 0u || height == 0u) {
        return DJI_VOP_ERR_EINVAL;
    }

    /* 75% SMPTE top 7 bars: Gray, Yellow, Cyan, Green, Magenta, Red, Blue */
    static const uint32_t TOP_ARGB[7] = {
        0xffc0c0c0u, 0xffc0c000u, 0xff00c0c0u, 0xff00c000u,
        0xffc000c0u, 0xffc00000u, 0xff0000c0u
    };
    /* BT.601 studio-range equivalents (Y, U, V) for the 7 bars */
    static const uint8_t TOP_YUV[7][3] = {
        { 180u, 128u, 128u }, /* 75% White/Gray */
        { 162u,  44u, 142u }, /* 75% Yellow */
        { 131u, 156u,  44u }, /* 75% Cyan */
        { 112u,  72u,  58u }, /* 75% Green */
        {  84u, 184u, 198u }, /* 75% Magenta */
        {  65u, 100u, 212u }, /* 75% Red */
        {  35u, 212u, 114u }  /* 75% Blue */
    };
    /* Bottom PLUGE / luminance ramp strip (4 blocks: -I, 100% White, +Q, Black) */
    static const uint32_t BOT_ARGB[4] = {
        0xff00214cu, 0xffffffffu, 0xff32006au, 0xff101010u
    };
    static const uint8_t BOT_YUV[4][3] = {
        {  38u, 155u, 108u }, /* -I */
        { 235u, 128u, 128u }, /* 100% White */
        {  32u, 174u, 146u }, /* +Q */
        {  16u, 128u, 128u }  /* Black */
    };

    uint32_t split_y  = (height * 3u) / 4u;
    uint32_t marker_x = (width > 16u) ? ((frame_idx * 8u) % (width - 16u)) : 0u;
    marker_x &= ~1u; /* keep even for 4:2:0 */

    if (fmt == DJI_VOP_KAPI_NV12) {
        if ((width & 1u) != 0u || (height & 1u) != 0u) return DJI_VOP_ERR_EINVAL;
        uint8_t *py  = buf + planes[0].offset;
        uint8_t *puv = buf + planes[1].offset;
        uint32_t ys  = planes[0].stride;
        uint32_t uvs = planes[1].stride;

        for (uint32_t y = 0u; y < height; y++) {
            uint8_t *dy = py + (size_t)y * ys;
            uint8_t *duv = ((y & 1u) == 0u) ? (puv + (size_t)(y >> 1) * uvs) : NULL;
            int in_marker_y = (y >= split_y + 4u && y + 4u < height);

            for (uint32_t x = 0u; x < width; x++) {
                uint8_t vy, vu, vv;
                if (in_marker_y && x >= marker_x && x < marker_x + 16u) {
                    vy = 235u; vu = 128u; vv = 128u;
                } else if (y < split_y) {
                    uint32_t bar = (x * 7u) / width;
                    if (bar > 6u) bar = 6u;
                    vy = TOP_YUV[bar][0];
                    vu = TOP_YUV[bar][1];
                    vv = TOP_YUV[bar][2];
                } else {
                    uint32_t blk = (x * 4u) / width;
                    if (blk > 3u) blk = 3u;
                    vy = BOT_YUV[blk][0];
                    vu = BOT_YUV[blk][1];
                    vv = BOT_YUV[blk][2];
                }
                dy[x] = vy;
                if (duv && ((x & 1u) == 0u)) {
                    duv[x]      = swap_uv ? vv : vu;
                    duv[x + 1u] = swap_uv ? vu : vv;
                }
            }
        }
        return 0;
    }

    if (fmt == DJI_VOP_KAPI_Y_ONLY) {
        uint8_t *py = buf + planes[0].offset;
        uint32_t ys = planes[0].stride;
        for (uint32_t y = 0u; y < height; y++) {
            uint8_t *dy = py + (size_t)y * ys;
            int in_marker_y = (y >= split_y + 4u && y + 4u < height);
            for (uint32_t x = 0u; x < width; x++) {
                if (in_marker_y && x >= marker_x && x < marker_x + 16u) {
                    dy[x] = 235u;
                } else if (y < split_y) {
                    uint32_t bar = (x * 7u) / width;
                    if (bar > 6u) bar = 6u;
                    dy[x] = TOP_YUV[bar][0];
                } else {
                    uint32_t blk = (x * 4u) / width;
                    if (blk > 3u) blk = 3u;
                    dy[x] = BOT_YUV[blk][0];
                }
            }
        }
        return 0;
    }

    if (fmt == DJI_VOP_KAPI_ARGB8888) {
        uint8_t *pa = buf + planes[0].offset;
        uint32_t st = planes[0].stride;
        for (uint32_t y = 0u; y < height; y++) {
            uint32_t *d = (uint32_t *)(pa + (size_t)y * st);
            int in_marker_y = (y >= split_y + 4u && y + 4u < height);
            for (uint32_t x = 0u; x < width; x++) {
                if (in_marker_y && x >= marker_x && x < marker_x + 16u) {
                    d[x] = 0xffffffffu;
                } else if (y < split_y) {
                    uint32_t bar = (x * 7u) / width;
                    if (bar > 6u) bar = 6u;
                    d[x] = TOP_ARGB[bar];
                } else {
                    uint32_t blk = (x * 4u) / width;
                    if (blk > 3u) blk = 3u;
                    d[x] = BOT_ARGB[blk];
                }
            }
        }
        return 0;
    }

    return DJI_VOP_ERR_ENOTSUP;
}
