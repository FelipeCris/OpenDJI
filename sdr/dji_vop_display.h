/*
 * dji_vop_display.h — Clean-room MIT hardware VOP display backend for DJI Goggles 3 (E3T)
 *
 * SPDX-License-Identifier: MIT
 *
 * Direct Linux ioctl backend for /dev/dji_display and /dev/ion:
 *   - Freestanding C11 (-ffreestanding -fno-builtin -nostdlib compatible on aarch64)
 *   - Zero proprietary DJI shared library (.so) dependencies
 *   - Zero libm / libc runtime dependencies
 *   - Injectable OS/syscall backend (dji_vop_ops_t) for host unit testing
 *
 * Safety invariants for coexisting with stock GUI (dji_glasses on VOP 0 / GRAPH0):
 *   - NEVER invokes DISP_VOP_S_TIMING (0xc4204421) or DISP_VOP_PORT_ENABLE (0xc4204430/31)
 *   - Defaults to Z-order 0 (underneath GRAPH0 at order 2 and GRAPH1 at order 1)
 *   - Uses a 4-buffer ION ring with POP_FRAME recycling and RELEASE_PLANE drain on close
 */

#ifndef ODJI_DJI_VOP_DISPLAY_H
#define ODJI_DJI_VOP_DISPLAY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Device paths & Linux ABI constants (aarch64 freestanding safe)
 * ============================================================================ */

#define DJI_VOP_DEV_DISPLAY         "/dev/dji_display"
#define DJI_VOP_DEV_ION             "/dev/ion"

#define DJI_VOP_RING_SIZE           4u
#define DJI_VOP_MAX_VOPS            4u
#define DJI_VOP_MAX_PLANES          9u
#define DJI_VOP_MAX_POP_FRAMES      6u

#define DJI_VOP_PANEL_W             1920u
#define DJI_VOP_PANEL_H             1080u

/* Linux errno values returned negated by direct syscalls & backend functions */
#define DJI_VOP_ERR_EPERM           (-1)
#define DJI_VOP_ERR_ENOENT          (-2)
#define DJI_VOP_ERR_EINTR           (-4)
#define DJI_VOP_ERR_EIO             (-5)
#define DJI_VOP_ERR_EAGAIN          (-11)
#define DJI_VOP_ERR_ENOMEM          (-12)
#define DJI_VOP_ERR_EACCES          (-13)
#define DJI_VOP_ERR_EBUSY           (-16)
#define DJI_VOP_ERR_ENODEV          (-19)
#define DJI_VOP_ERR_EINVAL          (-22)
#define DJI_VOP_ERR_ENOTSUP         (-95)

/* ============================================================================
 * /dev/dji_display verified ioctl numbers (_IOWR('D', nr, 0x420))
 * ============================================================================ */

#define DJI_DISP_IOCTL_SIZE         0x420u

#define DJI_DISP_IOC_INIT           0xc4204400u
#define DJI_DISP_IOC_CLOSE          0xc4204401u
#define DJI_DISP_IOC_GET_FEATURE    0xc4204403u
#define DJI_DISP_IOC_VOP_INIT       0xc4204410u
#define DJI_DISP_IOC_VOP_CLOSE      0xc4204411u
#define DJI_DISP_IOC_VOP_GET_VSYNC  0xc4204415u
#define DJI_DISP_IOC_OVL_ACQUIRE    0xc4204460u
#define DJI_DISP_IOC_OVL_RELEASE    0xc4204461u
#define DJI_DISP_IOC_OVL_PUSH_FRAME 0xc4204462u
#define DJI_DISP_IOC_OVL_POP_FRAME  0xc4204463u
#define DJI_DISP_IOC_OVL_SET_CROP   0xc4204472u
#define DJI_DISP_IOC_OVL_SET_BLENDING 0xc4204473u
#define DJI_DISP_IOC_OVL_SET_SCALE  0xc4204476u

/* ============================================================================
 * /dev/ion verified ioctl numbers (legacy Android ION + DJI custom subcommands)
 * ============================================================================ */

#define DJI_ION_IOC_ALLOC           0xc0204900u
#define DJI_ION_IOC_FREE            0xc0044901u
#define DJI_ION_IOC_MAP             0xc0084902u
#define DJI_ION_IOC_SHARE           0xc0084904u
#define DJI_ION_IOC_IMPORT          0xc0084905u
#define DJI_ION_IOC_CUSTOM          0xc0104906u

#define DJI_ION_CUSTOM_GET_PA              0xc018490au
#define DJI_ION_CUSTOM_EXPORT_SHARE_HANDLE 0xc010490cu
#define DJI_ION_CUSTOM_IMPORT_SHARE_HANDLE 0xc010490du
#define DJI_ION_CUSTOM_PART_SYNC           0xc018490eu

#define DJI_ION_HEAP_MASK_DEFAULT   0x0000ff04u
#define DJI_ION_FLAG_UNCACHED       0x00000000u
#define DJI_ION_FLAG_CACHED_SYNC    0x00000003u /* ION_FLAG_CACHED | ION_FLAG_CACHED_NEEDS_SYNC */
#define DJI_ION_SYNC_DIR_CLEAN      1u          /* CPU -> Device */
#define DJI_ION_SYNC_DIR_INVALIDATE 2u          /* Device -> CPU */
#define DJI_ION_ALIGN_DEFAULT       0x400u

/* ============================================================================
 * VOP IDs, Plane IDs, Capability Bits, Scale/Pos Modes, KAPI Pixel Formats
 * ============================================================================ */

typedef enum {
    DJI_VOP_LCDC0 = 0,  /* Primary dual OLED (1920x1080 DSI2DSI on Goggles 3) */
    DJI_VOP_LCDC1 = 1,
    DJI_VOP_LCDC2 = 2,
    DJI_VOP_QUERY_ALL = 4
} dji_vop_id_t;

typedef enum {
    DJI_VOP_PLANE_AUTO   = -1, /* Auto-select: VIDEO0 (4), fallback OSD0..3 (0..3) */
    DJI_VOP_PLANE_OSD0   = 0,
    DJI_VOP_PLANE_OSD1   = 1,
    DJI_VOP_PLANE_OSD2   = 2,
    DJI_VOP_PLANE_OSD3   = 3,
    DJI_VOP_PLANE_VIDEO0 = 4,  /* Main video plane with HW scaler */
    DJI_VOP_PLANE_GRAPH0 = 5,  /* Stock GUI/OSD (order=2) */
    DJI_VOP_PLANE_GRAPH1 = 6,  /* Stock AR layer (order=1) */
    DJI_VOP_PLANE_WRB    = 7,  /* Writeback */
    DJI_VOP_PLANE_NBLD   = 8,  /* Non-blending */
    DJI_VOP_PLANE_QUERY_VOP = 9
} dji_vop_plane_id_t;

/* Plane capability flags from DISP_GET_FEATURE (+0x30) */
#define DJI_VOP_CAP_SCALE           (1u << 6)   /* 0x40: Hardware scaler supported */

/* Blending position mode */
typedef enum {
    DJI_VOP_POS_FREE         = 0,
    DJI_VOP_POS_CENTER       = 1,
    DJI_VOP_POS_LEFT_TOP     = 2,
    DJI_VOP_POS_RIGHT_TOP    = 3,
    DJI_VOP_POS_LEFT_BOTTOM  = 4,
    DJI_VOP_POS_RIGHT_BOTTOM = 5
} dji_vop_pos_mode_t;

/* Hardware scaler mode */
typedef enum {
    DJI_VOP_SCALE_FIX_SIZE   = 0,
    DJI_VOP_SCALE_FIX_OUTPUT = 1,
    DJI_VOP_SCALE_FULL_RATIO = 2
} dji_vop_scale_type_t;

/* Aspect ratio presets for 1920x1080 panel */
typedef enum {
    DJI_VOP_ASPECT_4_3    = 0, /* 1440x1080 @ hoffset=240, voffset=0 */
    DJI_VOP_ASPECT_16_9   = 1, /* 1920x1080 @ hoffset=0,   voffset=0 */
    DJI_VOP_ASPECT_CUSTOM = 2  /* Caller-defined dst_w/dst_h/dst_x/dst_y */
} dji_vop_aspect_t;

/* KAPI pixel format indices (used in PUSH_FRAME +0x8c and GET_FEATURE fmt_bitmap) */
typedef enum {
    DJI_VOP_KAPI_AUTO     = 0,  /* Auto-pick best format supported by plane (NV12 -> ARGB8888 -> Y_ONLY) */
    DJI_VOP_KAPI_I420     = 1,  /* DUSS_PIXFMT_YUV8_P420_YUV (3 planes) */
    DJI_VOP_KAPI_NV12     = 2,  /* DUSS_PIXFMT_YUV8_SP420_YUV (2 planes: Y + UV) */
    DJI_VOP_KAPI_NV16     = 4,  /* DUSS_PIXFMT_YUV8_SP422_YUV (2 planes) */
    DJI_VOP_KAPI_Y_ONLY   = 6,  /* DUSS_PIXFMT_YUV8_Y_ONLY (1 plane: Y) */
    DJI_VOP_KAPI_RGB565   = 21, /* DUSS_PIXFMT_RGB565 (1 plane) */
    DJI_VOP_KAPI_ARGB8888 = 32, /* DUSS_PIXFMT_ARGB8_I32 (1 plane, 0xAARRGGBB) */
    DJI_VOP_KAPI_RGBA8888 = 33  /* DUSS_PIXFMT_RGBA8_I32 (1 plane) */
} dji_vop_kapi_fmt_t;

/* ============================================================================
 * Kernel ABI wire structs (exact byte layouts verified against stock HAL)
 * ============================================================================ */

/* Per-color-plane descriptor inside PUSH_FRAME (16 bytes) */
typedef struct {
    uint32_t stride;    /* +0x00: bytes per line */
    uint32_t offset;    /* +0x04: byte offset from start of ION buffer */
    uint32_t height;    /* +0x08: line count of this plane */
    uint32_t size;      /* +0x0c: byte size of this plane (stride * height) */
} dji_disp_ioctl_plane_t;

/* Common header (+0x00..+0x17) */
typedef struct {
    int32_t  vop_id;    /* +0x00 */
    uint32_t pad_04[3]; /* +0x04..+0x0f */
    int32_t  plane_id;  /* +0x10 */
    uint32_t pad_14;    /* +0x14 */
} dji_disp_ioctl_hdr_t;

/* DISP_VOP_INIT (0xc4204410) */
typedef struct {
    dji_disp_ioctl_hdr_t hdr;     /* +0x00..+0x17 */
    uint32_t mode;                /* +0x18: bit 0 = mode flag (0 = normal) */
    uint32_t pad_1c;              /* +0x1c */
    uint8_t  iq_buf[0x400];       /* +0x20..+0x41f: zero when IQ unused */
} dji_disp_vop_init_t;

/* DISP_GET_FEATURE (0xc4204403) — global (vop=4, plane=9) */
typedef struct {
    dji_disp_ioctl_hdr_t hdr;     /* +0x00..+0x17 */
    uint32_t vop_nums;            /* +0x18 */
    uint32_t vop_bitmap;          /* +0x1c */
} dji_disp_feat_global_t;

/* DISP_GET_FEATURE (0xc4204403) — per-VOP (vop=v, plane=9).
 * Offsets verified in libduml_hal.so G3 01.00.1600 ioctl_disp_get_feature (0x77d74..0x77fd0)
 * against its log "vop[%d]: planes: 0x%x, workmodes: 0x%x, ports: 0x%x, caps: 0x%x, src: 0x%x".
 * +0x1c is copied by the HAL but never logged: the name plane_nums is a hypothesis. */
typedef struct {
    dji_disp_ioctl_hdr_t hdr;     /* +0x00..+0x17 */
    uint32_t vop_id_out;          /* +0x18 */
    uint32_t plane_nums;          /* +0x1c (name unverified) */
    uint32_t planes_bitmap;       /* +0x20 */
    uint32_t pad_24[3];           /* +0x24..+0x2f */
    uint32_t ports_bitmap;        /* +0x30 */
    uint32_t workmodes_bitmap;    /* +0x34 */
    uint32_t src_bitmap;          /* +0x38 */
    uint32_t caps_bitmap;         /* +0x3c */
} dji_disp_feat_vop_t;

/* DISP_GET_FEATURE (0xc4204403) — per-Plane (vop=v, plane=p) */
typedef struct {
    dji_disp_ioctl_hdr_t hdr;     /* +0x00..+0x17 */
    uint32_t plane_id_out;        /* +0x18 */
    uint32_t pad_1c;              /* +0x1c */
    uint64_t fmt_bitmap;          /* +0x20: bit k = kapi_fmt k supported */
    uint32_t pad_28[2];           /* +0x28..+0x2f */
    uint32_t caps;                /* +0x30: bit 6 (0x40) = HW scaler */
    uint32_t src;                 /* +0x34 */
} dji_disp_feat_plane_t;

/* DISP_VOP_OVL_PUSH_FRAME (0xc4204462) */
typedef struct {
    dji_disp_ioctl_hdr_t   hdr;              /* +0x00..+0x17 */
    uint32_t               frame_id;         /* +0x18 */
    uint32_t               pad_1c;           /* +0x1c */
    uint64_t               mem_size;         /* +0x20 */
    uint64_t               phys_addr;        /* +0x28 */
    uint64_t               virt_addr;        /* +0x30 (0) */
    uint32_t               width;            /* +0x38 */
    uint32_t               height;           /* +0x3c */
    uint64_t               timestamp;        /* +0x40 */
    uint32_t               plane_count;      /* +0x48 */
    dji_disp_ioctl_plane_t planes[4];        /* +0x4c..+0x8b */
    int32_t                kapi_fmt;         /* +0x8c */
    uint64_t               user_cookie;      /* +0x90 */
    uint64_t               ion_share_handle; /* +0x98 */
    uint32_t               is_tiled;         /* +0xa0 */
    uint32_t               pad_a4[3];        /* +0xa4..+0xaf */
    uint8_t                iq_payload[0x58]; /* +0xb0..+0x107 */
} dji_disp_push_frame_t;

/* DISP_VOP_OVL_POP_FRAME (0xc4204463) & DISP_VOP_OVL_RELEASE (0xc4204461) */
typedef struct {
    dji_disp_ioctl_hdr_t hdr;                              /* +0x00..+0x17 */
    uint32_t             num_frames;                       /* +0x18 (0..6) */
    uint32_t             pad_1c;                           /* +0x1c */
    uint64_t             cookies[DJI_VOP_MAX_POP_FRAMES];  /* +0x20..+0x4f */
} dji_disp_pop_release_t;

/* DISP_VOP_OVL_SET_BLENDING (0xc4204473) */
typedef struct {
    dji_disp_ioctl_hdr_t hdr;             /* +0x00..+0x17 */
    uint32_t             blending_enable; /* +0x18 (0/1) */
    uint32_t             glb_alpha_en;    /* +0x1c (0/1) */
    uint32_t             glb_alpha_val;   /* +0x20 (0..255) */
    uint32_t             alg;             /* +0x24 (0) */
    int32_t              order;           /* +0x28 (Z-order 0..8) */
    uint32_t             pos_mode;        /* +0x2c (0 = free) */
    uint32_t             hoffset;         /* +0x30 (dest X) */
    uint32_t             voffset;         /* +0x34 (dest Y) */
} dji_disp_set_blending_t;

/* DISP_VOP_OVL_SET_SCALE (0xc4204476) */
typedef struct {
    dji_disp_ioctl_hdr_t hdr;           /* +0x00..+0x17 */
    uint32_t             scale_enable;  /* +0x18 (0/1) */
    uint32_t             scale_vsfirst; /* +0x1c (0 = H-first, 1 = V-first) */
    uint32_t             type;          /* +0x20 (dji_vop_scale_type_t) */
    uint32_t             hsize;         /* +0x24 (scaled width) */
    uint32_t             vsize;         /* +0x28 (scaled height) */
} dji_disp_set_scale_t;

/* DISP_VOP_OVL_SET_CROP (0xc4204472) */
typedef struct {
    dji_disp_ioctl_hdr_t hdr;         /* +0x00..+0x17 */
    uint32_t             crop_enable; /* +0x18 (0/1) */
    uint32_t             hoffset;     /* +0x1c */
    uint32_t             voffset;     /* +0x20 */
    uint32_t             hsize;       /* +0x24 */
    uint32_t             vsize;       /* +0x28 */
} dji_disp_set_crop_t;

/* Unified 0x420-byte (1056 B) ioctl buffer for /dev/dji_display */
typedef union {
    uint8_t                 raw[DJI_DISP_IOCTL_SIZE];
    dji_disp_ioctl_hdr_t    hdr;
    dji_disp_vop_init_t     vop_init;
    dji_disp_feat_global_t  feat_global;
    dji_disp_feat_vop_t     feat_vop;
    dji_disp_feat_plane_t   feat_plane;
    dji_disp_push_frame_t   push_frame;
    dji_disp_pop_release_t  pop_release;
    dji_disp_set_blending_t blending;
    dji_disp_set_scale_t    scale;
    dji_disp_set_crop_t     crop;
} dji_disp_ioctl_buf_t;

/* ION ioctl structs */
typedef struct {
    uint64_t len;          /* +0x00 */
    uint64_t align;        /* +0x08 */
    uint32_t heap_id_mask; /* +0x10 */
    uint32_t flags;        /* +0x14 */
    int32_t  handle;       /* +0x18 */
    uint32_t pad;          /* +0x1c */
} dji_ion_alloc_data_t;

typedef struct {
    int32_t handle;        /* +0x00 */
} dji_ion_handle_data_t;

typedef struct {
    int32_t handle;        /* +0x00 */
    int32_t fd;            /* +0x04 */
} dji_ion_fd_data_t;

typedef struct {
    uint32_t cmd;          /* +0x00 */
    uint32_t pad;          /* +0x04 */
    uint64_t arg;          /* +0x08 (pointer to custom arg struct) */
} dji_ion_custom_data_t;

typedef struct {
    uint64_t share_fd;     /* +0x00 */
    uint64_t phys_addr;    /* +0x08 */
    uint64_t size;         /* +0x10 */
} dji_ion_get_pa_t;

typedef struct {
    int32_t  share_fd;     /* +0x00 */
    uint32_t pad;          /* +0x04 */
    uint64_t share_handle; /* +0x08 */
} dji_ion_share_handle_t;

typedef struct {
    int32_t  share_fd;     /* +0x00 */
    uint32_t dir;          /* +0x04 (1=clean, 2=invalidate) */
    uint64_t vaddr;        /* +0x08 */
    uint64_t len;          /* +0x10 */
} dji_ion_part_sync_t;

/* ============================================================================
 * Compile-time ABI layout verification (_Static_assert)
 * ============================================================================ */

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(dji_disp_ioctl_buf_t) == 0x420u, "dji_disp_ioctl_buf_t must be 0x420 bytes");
_Static_assert(sizeof(dji_disp_ioctl_plane_t) == 0x10u, "dji_disp_ioctl_plane_t must be 16 bytes");

/* Common header */
_Static_assert(offsetof(dji_disp_ioctl_hdr_t, vop_id) == 0x00u, "hdr.vop_id @ 0x00");
_Static_assert(offsetof(dji_disp_ioctl_hdr_t, plane_id) == 0x10u, "hdr.plane_id @ 0x10");

/* VOP_INIT */
_Static_assert(offsetof(dji_disp_vop_init_t, mode) == 0x18u, "vop_init.mode @ 0x18");
_Static_assert(offsetof(dji_disp_vop_init_t, iq_buf) == 0x20u, "vop_init.iq_buf @ 0x20");
_Static_assert(sizeof(dji_disp_vop_init_t) == 0x420u, "vop_init size == 0x420");

/* GET_FEATURE */
_Static_assert(offsetof(dji_disp_feat_global_t, vop_nums) == 0x18u, "feat_global.vop_nums @ 0x18");
_Static_assert(offsetof(dji_disp_feat_global_t, vop_bitmap) == 0x1cu, "feat_global.vop_bitmap @ 0x1c");
_Static_assert(offsetof(dji_disp_feat_vop_t, planes_bitmap) == 0x20u, "feat_vop.planes_bitmap @ 0x20");
_Static_assert(offsetof(dji_disp_feat_vop_t, ports_bitmap) == 0x30u, "feat_vop.ports_bitmap @ 0x30");
_Static_assert(offsetof(dji_disp_feat_vop_t, workmodes_bitmap) == 0x34u, "feat_vop.workmodes_bitmap @ 0x34");
_Static_assert(offsetof(dji_disp_feat_vop_t, src_bitmap) == 0x38u, "feat_vop.src_bitmap @ 0x38");
_Static_assert(offsetof(dji_disp_feat_vop_t, caps_bitmap) == 0x3cu, "feat_vop.caps_bitmap @ 0x3c");
_Static_assert(offsetof(dji_disp_feat_plane_t, plane_id_out) == 0x18u, "feat_plane.plane_id_out @ 0x18");
_Static_assert(offsetof(dji_disp_feat_plane_t, fmt_bitmap) == 0x20u, "feat_plane.fmt_bitmap @ 0x20");
_Static_assert(offsetof(dji_disp_feat_plane_t, caps) == 0x30u, "feat_plane.caps @ 0x30");
_Static_assert(offsetof(dji_disp_feat_plane_t, src) == 0x34u, "feat_plane.src @ 0x34");

/* PUSH_FRAME */
_Static_assert(offsetof(dji_disp_push_frame_t, frame_id) == 0x18u, "push.frame_id @ 0x18");
_Static_assert(offsetof(dji_disp_push_frame_t, mem_size) == 0x20u, "push.mem_size @ 0x20");
_Static_assert(offsetof(dji_disp_push_frame_t, phys_addr) == 0x28u, "push.phys_addr @ 0x28");
_Static_assert(offsetof(dji_disp_push_frame_t, virt_addr) == 0x30u, "push.virt_addr @ 0x30");
_Static_assert(offsetof(dji_disp_push_frame_t, width) == 0x38u, "push.width @ 0x38");
_Static_assert(offsetof(dji_disp_push_frame_t, height) == 0x3cu, "push.height @ 0x3c");
_Static_assert(offsetof(dji_disp_push_frame_t, timestamp) == 0x40u, "push.timestamp @ 0x40");
_Static_assert(offsetof(dji_disp_push_frame_t, plane_count) == 0x48u, "push.plane_count @ 0x48");
_Static_assert(offsetof(dji_disp_push_frame_t, planes[0]) == 0x4cu, "push.planes[0] @ 0x4c");
_Static_assert(offsetof(dji_disp_push_frame_t, planes[1]) == 0x5cu, "push.planes[1] @ 0x5c");
_Static_assert(offsetof(dji_disp_push_frame_t, planes[2]) == 0x6cu, "push.planes[2] @ 0x6c");
_Static_assert(offsetof(dji_disp_push_frame_t, planes[3]) == 0x7cu, "push.planes[3] @ 0x7c");
_Static_assert(offsetof(dji_disp_push_frame_t, kapi_fmt) == 0x8cu, "push.kapi_fmt @ 0x8c");
_Static_assert(offsetof(dji_disp_push_frame_t, user_cookie) == 0x90u, "push.user_cookie @ 0x90");
_Static_assert(offsetof(dji_disp_push_frame_t, ion_share_handle) == 0x98u, "push.ion_share_handle @ 0x98");
_Static_assert(offsetof(dji_disp_push_frame_t, is_tiled) == 0xa0u, "push.is_tiled @ 0xa0");
_Static_assert(offsetof(dji_disp_push_frame_t, iq_payload) == 0xb0u, "push.iq_payload @ 0xb0");

/* POP_FRAME / RELEASE */
_Static_assert(offsetof(dji_disp_pop_release_t, num_frames) == 0x18u, "pop.num_frames @ 0x18");
_Static_assert(offsetof(dji_disp_pop_release_t, cookies[0]) == 0x20u, "pop.cookies[0] @ 0x20");
_Static_assert(offsetof(dji_disp_pop_release_t, cookies[5]) == 0x48u, "pop.cookies[5] @ 0x48");

/* SET_BLENDING */
_Static_assert(offsetof(dji_disp_set_blending_t, blending_enable) == 0x18u, "blend.enable @ 0x18");
_Static_assert(offsetof(dji_disp_set_blending_t, glb_alpha_en) == 0x1cu, "blend.glb_alpha_en @ 0x1c");
_Static_assert(offsetof(dji_disp_set_blending_t, glb_alpha_val) == 0x20u, "blend.glb_alpha_val @ 0x20");
_Static_assert(offsetof(dji_disp_set_blending_t, alg) == 0x24u, "blend.alg @ 0x24");
_Static_assert(offsetof(dji_disp_set_blending_t, order) == 0x28u, "blend.order @ 0x28");
_Static_assert(offsetof(dji_disp_set_blending_t, pos_mode) == 0x2cu, "blend.pos_mode @ 0x2c");
_Static_assert(offsetof(dji_disp_set_blending_t, hoffset) == 0x30u, "blend.hoffset @ 0x30");
_Static_assert(offsetof(dji_disp_set_blending_t, voffset) == 0x34u, "blend.voffset @ 0x34");

/* SET_SCALE */
_Static_assert(offsetof(dji_disp_set_scale_t, scale_enable) == 0x18u, "scale.enable @ 0x18");
_Static_assert(offsetof(dji_disp_set_scale_t, scale_vsfirst) == 0x1cu, "scale.vsfirst @ 0x1c");
_Static_assert(offsetof(dji_disp_set_scale_t, type) == 0x20u, "scale.type @ 0x20");
_Static_assert(offsetof(dji_disp_set_scale_t, hsize) == 0x24u, "scale.hsize @ 0x24");
_Static_assert(offsetof(dji_disp_set_scale_t, vsize) == 0x28u, "scale.vsize @ 0x28");

/* SET_CROP */
_Static_assert(offsetof(dji_disp_set_crop_t, crop_enable) == 0x18u, "crop.enable @ 0x18");
_Static_assert(offsetof(dji_disp_set_crop_t, hoffset) == 0x1cu, "crop.hoffset @ 0x1c");
_Static_assert(offsetof(dji_disp_set_crop_t, voffset) == 0x20u, "crop.voffset @ 0x20");
_Static_assert(offsetof(dji_disp_set_crop_t, hsize) == 0x24u, "crop.hsize @ 0x24");
_Static_assert(offsetof(dji_disp_set_crop_t, vsize) == 0x28u, "crop.vsize @ 0x28");

/* ION structs */
_Static_assert(sizeof(dji_ion_alloc_data_t) == 0x20u, "ion_alloc_data == 0x20");
_Static_assert(offsetof(dji_ion_alloc_data_t, heap_id_mask) == 0x10u, "ion_alloc.heap_id_mask @ 0x10");
_Static_assert(offsetof(dji_ion_alloc_data_t, flags) == 0x14u, "ion_alloc.flags @ 0x14");
_Static_assert(offsetof(dji_ion_alloc_data_t, handle) == 0x18u, "ion_alloc.handle @ 0x18");
_Static_assert(sizeof(dji_ion_handle_data_t) == 0x04u, "ion_handle_data == 0x04");
_Static_assert(sizeof(dji_ion_fd_data_t) == 0x08u, "ion_fd_data == 0x08");
_Static_assert(sizeof(dji_ion_custom_data_t) == 0x10u, "ion_custom_data == 0x10");
_Static_assert(offsetof(dji_ion_custom_data_t, arg) == 0x08u, "ion_custom.arg @ 0x08");
_Static_assert(sizeof(dji_ion_get_pa_t) == 0x18u, "ion_get_pa == 0x18");
_Static_assert(offsetof(dji_ion_get_pa_t, phys_addr) == 0x08u, "ion_get_pa.phys_addr @ 0x08");
_Static_assert(offsetof(dji_ion_get_pa_t, size) == 0x10u, "ion_get_pa.size @ 0x10");
_Static_assert(sizeof(dji_ion_share_handle_t) == 0x10u, "ion_share_handle == 0x10");
_Static_assert(offsetof(dji_ion_share_handle_t, share_handle) == 0x08u, "ion_share_handle.share_handle @ 0x08");
_Static_assert(sizeof(dji_ion_part_sync_t) == 0x18u, "ion_part_sync == 0x18");
_Static_assert(offsetof(dji_ion_part_sync_t, dir) == 0x04u, "ion_part_sync.dir @ 0x04");
_Static_assert(offsetof(dji_ion_part_sync_t, vaddr) == 0x08u, "ion_part_sync.vaddr @ 0x08");
_Static_assert(offsetof(dji_ion_part_sync_t, len) == 0x10u, "ion_part_sync.len @ 0x10");
#endif

/* ============================================================================
 * Injectable OS/syscall backend (direct aarch64 svc #0 or host unit-test mock)
 * ============================================================================ */

typedef struct {
    int      (*open_dev)(const char *path, int flags, void *user);
    int      (*close_fd)(int fd, void *user);
    int      (*ioctl_fd)(int fd, uint32_t req, void *arg, void *user);
    void    *(*mmap_fd)(size_t len, int prot, int flags, int fd, int64_t offset, void *user);
    int      (*munmap_mem)(void *addr, size_t len, void *user);
    void     (*sleep_ms)(uint32_t ms, void *user);
    uint64_t (*now_us)(void *user);
    void    *user;
} dji_vop_ops_t;

/* ============================================================================
 * Feature query descriptors (read-only DISP_GET_FEATURE)
 * ============================================================================ */

typedef struct {
    uint8_t  present;
    int8_t   plane_id;
    uint64_t fmt_bitmap; /* bit k = KAPI format k supported */
    uint32_t caps;       /* bit 6 (0x40) = HW scaler */
    uint32_t src;
} dji_vop_plane_info_t;

typedef struct {
    uint32_t             vop_nums;
    uint32_t             vop_bitmap;
    int32_t              vop_id;
    uint32_t             plane_nums;
    uint32_t             planes_bitmap;
    uint32_t             ports_bitmap;
    uint32_t             workmodes_bitmap;
    uint32_t             src_bitmap;
    uint32_t             caps_bitmap;
    dji_vop_plane_info_t planes[DJI_VOP_MAX_PLANES];
} dji_vop_features_t;

/* ============================================================================
 * Runtime configuration, ION ring slots & display context
 * ============================================================================ */

typedef struct {
    int32_t              vop_id;          /* default: DJI_VOP_LCDC0 (0) */
    int32_t              preferred_plane; /* DJI_VOP_PLANE_AUTO (-1) -> tries VIDEO0, OSD0..3 */
    dji_vop_kapi_fmt_t   pix_fmt;         /* NV12 (2), Y_ONLY (6), ARGB8888 (32), or AUTO (0) */
    uint32_t             src_w;           /* e.g. 640 */
    uint32_t             src_h;           /* e.g. 240 (NTSC), 288 (PAL), 360 (canvas) */
    dji_vop_aspect_t     aspect;          /* 4:3 (1440x1080 @ x=240), 16:9 (1920x1080 @ x=0), CUSTOM */
    uint32_t             dst_x;           /* used when aspect == CUSTOM */
    uint32_t             dst_y;           /* used when aspect == CUSTOM */
    uint32_t             dst_w;           /* used when aspect == CUSTOM */
    uint32_t             dst_h;           /* used when aspect == CUSTOM */
    int8_t               z_order;         /* default: 0 (under stock GRAPH0 at order 2) */
    uint8_t              glb_alpha_val;   /* default: 255 (opaque) */
    uint8_t              per_pixel_alpha; /* 1 = glb_alpha_en=0 for ARGB8888; 0 = global alpha */
    uint8_t              use_cached_ion;  /* 0 = uncached (default), 1 = cached + PART_SYNC */
    uint8_t              swap_uv;         /* 0 = UV (NV12), 1 = VU (NV21) in ARGB->NV12 / bars */
    const dji_vop_ops_t *ops;             /* NULL = direct aarch64 syscalls */
} dji_vop_cfg_t;

typedef enum {
    DJI_VOP_SLOT_FREE      = 0,
    DJI_VOP_SLOT_IN_FLIGHT = 1
} dji_vop_slot_state_t;

typedef struct {
    int32_t              ion_handle;
    int32_t              share_fd;
    uint64_t             share_handle;
    uint64_t             phys_addr;
    uint64_t             mem_size;       /* kernel-reported size (from GET_PA) */
    size_t               alloc_len;      /* mmap length (page-aligned) */
    void                *vaddr;
    uint64_t             cookie;         /* opaque cookie echoed by POP_FRAME / RELEASE */
    dji_vop_slot_state_t state;
} dji_vop_ion_slot_t;

typedef struct {
    dji_vop_ops_t          ops;
    int                    disp_fd;
    int                    ion_fd;
    int                    disp_inited;
    int                    vop_opened;
    int                    plane_acquired;

    int32_t                vop_id;
    int32_t                plane_id;
    dji_vop_kapi_fmt_t     kapi_fmt;
    uint32_t               plane_caps;
    uint64_t               plane_fmt_bitmap;
    int                    has_hw_scaler;
    int                    scale_active;

    uint32_t               src_w;
    uint32_t               src_h;
    uint32_t               dst_x;
    uint32_t               dst_y;
    uint32_t               dst_w;
    uint32_t               dst_h;
    int8_t                 z_order;
    uint8_t                glb_alpha_en;
    uint8_t                glb_alpha_val;
    uint8_t                use_cached_ion;
    uint8_t                swap_uv;

    /* Precomputed plane geometry for current src_w x src_h x kapi_fmt */
    uint32_t               plane_count;
    dji_disp_ioctl_plane_t planes[4];
    uint32_t               frame_bytes;

    /* 4-buffer ION ring */
    dji_vop_ion_slot_t     ring[DJI_VOP_RING_SIZE];
    uint32_t               ring_count;
    uint32_t               next_slot;

    /* Counters / telemetry */
    uint32_t               frame_seq;
    uint32_t               frames_pushed;
    uint32_t               frames_recycled;
    uint32_t               frames_drained_on_close;
    uint32_t               pop_calls;
} dji_vop_ctx_t;

/* ============================================================================
 * Public API
 * ============================================================================ */

/* Fill dji_vop_cfg_t with safe defaults (VOP 0, auto plane, NV12, 640x240, 4:3, order=0). */
void dji_vop_cfg_default(dji_vop_cfg_t *cfg);

/* Human-readable static name for a plane_id (0..8) or KAPI format (freestanding safe). */
const char *dji_vop_plane_name(int32_t plane_id);
const char *dji_vop_fmt_name(dji_vop_kapi_fmt_t fmt);

/* Compute plane layout (64-byte aligned stride, offsets, sizes, total frame bytes).
 * Returns 0 on success, DJI_VOP_ERR_EINVAL on invalid dimensions/format. */
int dji_vop_calc_layout(dji_vop_kapi_fmt_t fmt, uint32_t w, uint32_t h,
                        uint32_t *out_plane_count,
                        dji_disp_ioctl_plane_t out_planes[4],
                        uint32_t *out_total_bytes);

/* Read-only query of VOP and per-plane features via DISP_GET_FEATURE (0xc4204403).
 * Does NOT open the VOP or acquire any plane. Safe to run while dji_glasses is active. */
int dji_vop_query_features(const dji_vop_ops_t *ops, int32_t vop_id, dji_vop_features_t *out);

/* Open /dev/ion and /dev/dji_display, open VOP, select/acquire plane, allocate 4-buffer ION
 * ring, and configure hardware scaling + Z-order blending. Never touches timing or port_enable. */
int dji_vop_open(dji_vop_ctx_t *ctx, const dji_vop_cfg_t *cfg);

/* Clean shutdown: disables blending, drains in-flight frames via RELEASE_PLANE, closes VOP,
 * unmaps & frees all ION buffers, calls DISP_CLOSE and closes fds. Safe on partial init. */
void dji_vop_close(dji_vop_ctx_t *ctx);

/* Reconfigure aspect ratio / destination rectangle (updates SET_SCALE + SET_BLENDING). */
int dji_vop_set_aspect(dji_vop_ctx_t *ctx, dji_vop_aspect_t aspect,
                       uint32_t custom_x, uint32_t custom_y,
                       uint32_t custom_w, uint32_t custom_h);

/* Update Z-order and alpha blending without reallocating ION buffers. */
int dji_vop_set_blending(dji_vop_ctx_t *ctx, uint32_t enable, int8_t z_order,
                         uint8_t glb_alpha_en, uint8_t glb_alpha_val,
                         uint32_t hoffset, uint32_t voffset);

/* Block until next hardware VSYNC on the opened VOP (returns 0 or negative errno, e.g. -EBUSY). */
int dji_vop_wait_vsync(dji_vop_ctx_t *ctx);

/* Poll DISP_VOP_OVL_POP_FRAME (0xc4204463) and mark returned ring slots FREE.
 * Returns number of newly recycled slots (>= 0), or negative errno. */
int dji_vop_poll_recycle(dji_vop_ctx_t *ctx);

/* Acquire a FREE slot index (0..3) from the ION ring for zero-copy writing.
 * Polls POP_FRAME (and optionally waits for VSYNC if wait_vsync != 0 and ring is full).
 * Returns 0 on success, DJI_VOP_ERR_EAGAIN if all 4 slots are still in flight. */
int dji_vop_acquire_slot(dji_vop_ctx_t *ctx, uint32_t *out_slot_idx, int wait_vsync);

/* Submit a previously acquired ring slot to the VOP via PUSH_FRAME (0xc4204462).
 * Performs ION_CUSTOM_PART_SYNC (clean) automatically when use_cached_ion != 0. */
int dji_vop_submit_slot(dji_vop_ctx_t *ctx, uint32_t slot_idx,
                        uint32_t frame_w, uint32_t frame_h, uint64_t timestamp_us);

/* High-level push from an ARGB8888 framebuffer (e.g. fm_cvbs_demod_t::fb or 640x360 canvas).
 * Converts on-the-fly to ctx->kapi_fmt (NV12, Y_ONLY, or ARGB8888) directly into the next
 * free ION ring buffer and submits it to the hardware VOP. */
int dji_vop_push_argb(dji_vop_ctx_t *ctx,
                      const uint32_t *src_argb, uint32_t src_stride_px,
                      uint32_t src_w, uint32_t src_h,
                      uint64_t timestamp_us);

/* High-level push from pre-formatted NV12 planes into the next free ION ring buffer. */
int dji_vop_push_nv12(dji_vop_ctx_t *ctx,
                      const uint8_t *src_y, uint32_t src_y_stride,
                      const uint8_t *src_uv, uint32_t src_uv_stride,
                      uint32_t w, uint32_t h,
                      uint64_t timestamp_us);

/* ============================================================================
 * Fast freestanding integer-only pixel converters & SMPTE test pattern
 * ============================================================================ */

/* Fast BT.601 studio-range ARGB8888 (0xAARRGGBB) -> NV12 (2x2 chroma box filter).
 * Zero floating-point / libm dependencies. */
void dji_vop_argb_to_nv12(const uint32_t *src_argb, uint32_t src_stride_px,
                          uint32_t width, uint32_t height,
                          uint8_t *dst_y, uint32_t y_stride,
                          uint8_t *dst_uv, uint32_t uv_stride,
                          int swap_uv);

/* Fast BT.601 studio-range ARGB8888 (0xAARRGGBB) -> Y-only 8-bit luma plane. */
void dji_vop_argb_to_yonly(const uint32_t *src_argb, uint32_t src_stride_px,
                           uint32_t width, uint32_t height,
                           uint8_t *dst_y, uint32_t y_stride);

/* Strided ARGB8888 row copy into a 64-byte aligned plane buffer. */
void dji_vop_argb_copy(const uint32_t *src_argb, uint32_t src_stride_px,
                       uint32_t width, uint32_t height,
                       uint8_t *dst_argb, uint32_t dst_stride_bytes);

/* Render 75% SMPTE color bars + optional moving marker (frame_idx) into a ring slot buffer. */
int dji_vop_fill_smpte_bars(dji_vop_kapi_fmt_t fmt, uint8_t *buf,
                            const dji_disp_ioctl_plane_t planes[4],
                            uint32_t width, uint32_t height,
                            uint32_t frame_idx, int swap_uv);

#ifdef __cplusplus
}
#endif

#endif /* ODJI_DJI_VOP_DISPLAY_H */
