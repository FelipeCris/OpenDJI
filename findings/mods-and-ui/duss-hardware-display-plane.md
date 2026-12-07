# Stock DUSS / VOP Hardware Display Plane (`/dev/dji_display` + `/dev/ion`)

Clean-room static reverse engineering of stock DJI Goggles 3 (`e3t_zv902`, `fw 01.00.1600` / build `38460`) system display libraries (`/system/lib64/libduml_hal.so`, `libOmxDispSink.so`, `libOmxDuss.so`, `libduml_fb.so`, `libion.so`, `/system/bin/test_disp`) and stock SELinux policies (`plat_sepolicy.cil`, `vendor_sepolicy.cil`).

**Why this matters for OpenDJI:** Today `s2_sdr_daemon` writes `640×360` ARGB frames to `/data/local/tmp/odji/sdr-canvas.bin`, and `mod_sdr_view.so` re-reads and CPU-upscales them into `dji_glasses`'s `1920×1080` UI dmabufs. Driving `/dev/dji_display` + `/dev/ion` directly lets a standalone `su:s0` daemon push **hardware-scaled NV12 / NV16 / Y-only / ARGB video** straight to a dedicated VOP plane (Z-ordered underneath the stock GUI/OSD) with **0 % CPU scaling**, **zero `LD_PRELOAD` injection**, and **zero proprietary `.so` dependencies**.

**Status:** ✅ static RE verified across 5 stock binaries + stock SELinux CIL + `/system/etc/gui/zv90x_{gui,ar}_disp.json` · ⚠️ live multi-process `VIDEO0` availability, `VOP_CLOSE` kernel refcounting, and NV12 UV-order/range pending hardware test.

---

## 1. Key Findings Summary

1. **`su:s0` has full, unrestricted SELinux access to `/dev/dji_display` and `/dev/ion` (`✅` static):**
   - `/dev/dji_display` inherits `u:object_r:device:s0` (`plat_file_contexts:34`); `/dev/ion` is `u:object_r:ion_device:s0` (`plat_file_contexts:228`).
   - `su` (`plat_sepolicy.cil:747, 10788, 10793`), `adbd`, and `shell` have full `(ioctl read write getattr lock append map open)` with **no `allowx` ioctl restrictions**.
   - By contrast, `dji_services` has an `allowx` whitelist (`vendor_sepolicy.cil:1471`) that allows the core plane ioctls (`0x4400-01, 0x4403, 0x4410-11, 0x4415, 0x4460-63, 0x4465, 0x4472-76`) while **blocking `0x4470` (`set_disp_win`) and `0x4464` (`plane_src_set`)**.
2. **Goggles 3 VOP 0 plane topology (`/system/etc/gui/zv90x_{gui,ar}_disp.json`, `✅` static):**
   - Main dual micro-OLED output = **VOP 0 (`DUSS_DISP_VOP_LCDC`)**, `1920 × 1080`, `DUSS_DISP_PORT_DSI2DSI`.
   - `DUSS_DISP_PLANE_GRAPH0` (plane `5`): main GUI/OSD (`zv902_glasses`), **`blending_order = 2`**, `ARGB8_I32` (`20015`), per-pixel alpha.
   - `DUSS_DISP_PLANE_GRAPH1` (plane `6`): secondary AR layer (`zv902_ar_home`), **`blending_order = 1`**, `ARGB8_I32` (`20015`).
   - **`DUSS_DISP_PLANE_VIDEO0` (plane `4`):** hardware video plane acquired by `libOmxDispSink.so::DisplaySink::startVideo()` (`aquire_plane(inst, 1, &plane_id)`), **`blending_order = 0` (under GUI/OSD)**, with **hardware scaler** (`capsBitmap & 0x40`).
   - `DUSS_DISP_PLANE_OSD0..3` (planes `0..3`): four additional OSD planes available as fallback.
3. **Two clean integration routes for MIT daemons (`✅` static):**
   - **Direct kernel `ioctl` (zero DJI `.so` dependencies, freestanding `-nostdlib` compatible):** open `/dev/ion` + `/dev/dji_display` and issue the unified `0x420`-byte ioctls (`_IOWR('D', nr, 0x420)` = `0xc42044XX`) documented below.
   - **`dlopen("libduml_hal.so")`:** `libduml_hal.so` does **not** depend on `libduml_frwk.so`, `duss_sketch_initialize()`, or `/system/etc/dji.json`.

---

## 2. Direct Kernel `/dev/dji_display` Ioctl ABI (`✅` Static)

Every ioctl on `/dev/dji_display` passes a zero-initialized **`0x420`-byte (1,056 B)** struct with command code `_IOWR('D', nr, 0x420)` = **`0xc4204400 | nr`**.

Common header in all ioctls (`+0x00..+0x17`):
- `+0x00` (`int32_t`): `vop_id` (`0..3`; `4` for global query in `0xc4204403`)
- `+0x10` (`int32_t`): `plane_id` (`0..8`, or `port_id` in `0x4430/0x4431`; `9` for VOP-level query in `0xc4204403`)

### 2.1 Core Ioctl Table (from `libduml_hal.so` `disp_ioctl.c`)

| Ioctl Hex | `nr` | Kernel Name | Purpose |
|---|---:|---|---|
| `0xc4204400` | `0x00` | `DISP_INIT` | Initialize driver instance after `open("/dev/dji_display", O_RDWR)` |
| `0xc4204401` | `0x01` | `DISP_CLOSE` | Close driver session before `close(fd)` |
| `0xc4204403` | `0x03` | `DISP_GET_FEATURE` | Query VOPs (`vop=4, plane=9`), VOP caps (`vop=v, plane=9`), or plane caps/formats (`vop=v, plane=p`; `+0x20` = 64-bit `kapi_fmt` bitmask, `+0x30` bit 6 `0x40` = HW scaler) |
| `0xc4204410` | `0x10` | `DISP_VOP_INIT` | Open VOP (`+0x00: vop_id`, `+0x18: mode&1`, `+0x20: iq_buf[1024]`) |
| `0xc4204411` | `0x11` | `DISP_VOP_CLOSE` | Close VOP (`+0x00: vop_id`) |
| `0xc4204415` | `0x15` | `DISP_VOP_GET_VSYNC` | Block until next VOP VSYNC (`+0x00: vop_id`; returns `EBUSY` if LCDC stopped) |
| `0xc4204424` | `0x24` | `DISP_VOP_G_TIMING_DETAIL` | Read active timing (`+0x18: 0x38 B`; `hactive` at `+0x04`, `vactive` at `+0x18`, `rotated` at `+0x34`) |
| **`0xc4204460`** | **`0x60`** | **`DISP_VOP_OVL_ACQUIRE`** | **Acquire plane (`+0x00: vop_id`, `+0x10: plane_id`)** |
| **`0xc4204461`** | **`0x61`** | **`DISP_VOP_OVL_RELEASE`** | **Release plane & return up to 6 in-flight cookies (`+0x18: count`, `+0x20: u64[6]`)** |
| **`0xc4204462`** | **`0x62`** | **`DISP_VOP_OVL_PUSH_FRAME`** | **Queue ION/DMA frame onto plane** |
| **`0xc4204463`** | **`0x63`** | **`DISP_VOP_OVL_POP_FRAME`** | **Reclaim up to 6 displayed frame cookies (`+0x18: count`, `+0x20: u64[6]`)** |
| `0xc4204465` | `0x65` | `DISP_VOP_PEEK_DISPLAYING_FRAME` | Inspect frame currently on scanout |
| **`0xc4204472`** | **`0x72`** | **`DISP_VOP_OVL_SET_CROP`** | **Source crop (`+0x18: enable, hoffset, voffset, hsize, vsize` as `u32[5]`)** |
| **`0xc4204473`** | **`0x73`** | **`DISP_VOP_OVL_SET_BLENDING`** | **Blending, global alpha, Z-order (`0..8`) & X/Y offset** |
| **`0xc4204476`** | **`0x76`** | **`DISP_VOP_OVL_SET_SCALE`** | **Hardware scaler (`+0x18: enable, vsfirst, type, hsize, vsize` as `u32[5]`)** |

> **Z-order note:** `duss_hal_display_set_plane_order()` is a **no-op (`return 0`)** on Eagle. Z-order (`0..8`) is set exclusively through `DISP_VOP_OVL_SET_BLENDING` (`0xc4204473`, `+0x28`).

### 2.2 Exact Field Offsets Inside the `0x420` Ioctl Buffer (`✅` Static)

#### `DISP_VOP_OVL_PUSH_FRAME` (`0xc4204462`)
| Offset | Type | Field | Notes |
|---:|---|---|---|
| `+0x00` | `int32_t` | `vop_id` | `0` (`LCDC`) |
| `+0x10` | `int32_t` | `plane_id` | `0..8` (e.g. `4` = `VIDEO0`) |
| `+0x18` | `uint32_t` | `frame_id` | Sequence ID echoed in `PEEK` |
| `+0x20` | `uint64_t` | `mem_size` | From `ION_CUSTOM_GET_PA` |
| `+0x28` | `uint64_t` | `phys_addr` | From `ION_CUSTOM_GET_PA` |
| `+0x30` | `uint64_t` | `virt_addr` | `0` |
| `+0x38` | `uint32_t` | `width` | Active pixel width |
| `+0x3c` | `uint32_t` | `height` | Active pixel height |
| `+0x40` | `uint64_t` | `timestamp` | Optional (`0` or monotonic ns/us) |
| `+0x48` | `uint32_t` | `plane_count` | `1` (RGB/Y-only), `2` (NV12/NV16), `3` (I420) |
| `+0x4c` | `uint32_t[4]` | `p0: {stride, offset, height, size}` | Plane 0 geometry |
| `+0x5c` | `uint32_t[4]` | `p1: {stride, offset, height, size}` | Plane 1 geometry |
| `+0x6c` | `uint32_t[4]` | `p2: {stride, offset, height, size}` | Plane 2 geometry |
| `+0x7c` | `uint32_t[4]` | `p3: {stride, offset, height, size}` | Plane 3 geometry |
| `+0x8c` | `int32_t` | `kapi_fmt` | Kernel pixel format ID (§2.3) |
| `+0x90` | `uint64_t` | `user_cookie` | Opaque tag returned intact by `POP_FRAME` / `RELEASE` |
| `+0x98` | `uint64_t` | `ion_share_handle` | From `ION_CUSTOM_EXPORT_SHARE_HANDLE` |
| `+0xa0` | `uint32_t` | `is_tiled` | `1` for tiled formats (`uapi 30000..30024`), else `0` |

#### `DISP_VOP_OVL_SET_BLENDING` (`0xc4204473`)
- `+0x18` `u32`: `blending_enable` (`1`)
- `+0x1c` `u32`: `glb_alpha_en` (`1` for opaque video plane; `0` for per-pixel ARGB)
- `+0x20` `u32`: `glb_alpha_val` (`0..255`, `255` = opaque)
- `+0x24` `u32`: `alg` (`0` in `DisplaySink`)
- `+0x28` `int32_t`: `order` (**Z-order `0..8`**: `0` = below `GRAPH0` GUI at `order=2`)
- `+0x2c` `u32`: `pos_mode` (`0` = free position using `hoffset`/`voffset`; `1` = center)
- `+0x30` `u32`: `hoffset` (destination X, e.g. `240` for `1440×1080` 4:3 pillarbox on `1920×1080`)
- `+0x34` `u32`: `voffset` (destination Y, e.g. `0`)

#### `DISP_VOP_OVL_SET_SCALE` (`0xc4204476`)
- `+0x18` `u32`: `scale_enable` (`1`)
- `+0x1c` `u32`: `scale_vsfirst` (`0` = H-first)
- `+0x20` `u32`: `type` (`0` = `FIX_SIZE`, `1` = `FIX_OUTPUT` used by `DisplaySink`, `2` = `FULL_RATIO`)
- `+0x24` `u32`: `hsize` (target width, e.g. `1440` or `1920`)
- `+0x28` `u32`: `vsize` (target height, e.g. `1080`)

### 2.3 Key Pixel Formats (`libduml_hal.so` `0xb6110` × `libduml_fb.so` `0x1ea18`, 46/46 Mapped)

| UAPI (`duss_frame_buffer.pix_fmt`) | KAPI (`ioctl +0x8c`) | DJI Name | Planes / Use for Analog FPV |
|---:|---:|---|---|
| `1` | `1` | `DUSS_PIXFMT_YUV8_P420_YUV` | 3 planes (I420) |
| **`2`** | **`2`** | **`DUSS_PIXFMT_YUV8_SP420_YUV`** | **2 planes (NV12) — zero CPU YUV→RGB** |
| `103` | `4` | `DUSS_PIXFMT_YUV8_SP422_YUV` | 2 planes (NV16 — matches CVBS 4:2:2 without vertical chroma loss) |
| **`301`** | **`6`** | **`DUSS_PIXFMT_YUV8_Y_ONLY`** | **1 plane (8-bit luma only, lowest bandwidth)** |
| `20012` | `21` | `DUSS_PIXFMT_RGB565` | 1 plane, 2 B/px |
| `20015` | `32` | `DUSS_PIXFMT_ARGB8_I32` | 1 plane, 4 B/px (native `GRAPH0`/`GRAPH1` format) |
| `20016` | `33` | `DUSS_PIXFMT_RGBA8_I32` | 1 plane, 4 B/px |

---

## 3. Direct `/dev/ion` Ioctl ABI (`✅` Static)

Verified against `libion.so` and `libduml_hal.so` (`ion_mem.c`, `0x2ffac..0x33a78`):

```c
/* Standard Android legacy ION ioctls */
#define ION_IOC_ALLOC   0xc0204900u /* { u64 len, align; u32 heap_id_mask, flags; s32 handle, pad; } */
#define ION_IOC_FREE    0xc0044901u /* { s32 handle; } */
#define ION_IOC_MAP     0xc0084902u /* { s32 handle, fd; } */
#define ION_IOC_SHARE   0xc0084904u /* { s32 handle, fd; } */
#define ION_IOC_CUSTOM  0xc0104906u /* { u32 cmd, pad; void *arg; } */

/* DJI ION_IOC_CUSTOM subcommands */
#define ION_CUSTOM_GET_PA              0xc018490au /* { u64 share_fd, phys_addr, size; } */
#define ION_CUSTOM_EXPORT_SHARE_HANDLE 0xc010490cu /* { s32 share_fd, pad; u64 out_share_handle; } */
#define ION_CUSTOM_IMPORT_SHARE_HANDLE 0xc010490du /* { s32 out_share_fd, pad; u64 in_share_handle; } */
#define ION_CUSTOM_PART_SYNC           0xc018490eu /* { s32 share_fd; u32 dir (1=clean,2=inv); u64 vaddr, len; } */

#define DJI_ION_HEAP_MASK_DEFAULT 0x0000ff04u /* used by ion_mem_alloc when heap_id is 0 or 2 */
#define DJI_ION_FLAG_UNCACHED     0x00000000u /* write-combining / DMA-coherent (no sync needed) */
#define DJI_ION_FLAG_CACHED_SYNC  0x00000003u /* ION_FLAG_CACHED | ION_FLAG_CACHED_NEEDS_SYNC */
```

Per-buffer allocation sequence (3–4 buffers in a ring; hardware keeps the last pushed frame on scanout until replaced or `RELEASE_PLANE` is called):
1. `ion_fd = open("/dev/ion", O_RDWR | O_CLOEXEC)`
2. `ION_IOC_ALLOC` (`heap_id_mask = 0xff04`, `align = 0x400`, `flags = 0` uncached or `3` cached) → `handle`
3. `ION_IOC_SHARE` (`handle`) → `share_fd`; `mmap(NULL, len, PROT_READ|PROT_WRITE, MAP_SHARED, share_fd, 0)` → `vaddr`
4. `ION_IOC_CUSTOM(ION_CUSTOM_EXPORT_SHARE_HANDLE, {share_fd})` → `ion_share_handle` (goes into `PUSH_FRAME +0x98`)
5. `ION_IOC_CUSTOM(ION_CUSTOM_GET_PA, {share_fd})` → `phys_addr`, `size` (go into `PUSH_FRAME +0x28`, `+0x20`)
6. If cached (`flags = 3`), run `ION_IOC_CUSTOM(ION_CUSTOM_PART_SYNC, {share_fd, dir=1, vaddr, len})` before each `PUSH_FRAME`.

---

## 4. Minimal Standalone VOP Render Lifecycle (`✅` Static Pattern)

1. Open `/dev/dji_display` (`O_RDWR`) → `DISP_INIT` (`0xc4204400`) → `DISP_VOP_INIT` (`0xc4204410`, `vop_id = 0`). **Do not** call `timing_set` or `port_enable` when `dji_glasses` is already driving VOP 0.
2. Query `DISP_GET_FEATURE` (`0xc4204403`, `vop=0, plane=4`) to confirm `VIDEO0` format bitmask and scaler bit (`caps & 0x40`), then `DISP_VOP_OVL_ACQUIRE` (`0xc4204460`, `vop=0, plane=4`; fall back to `OSD0..3` `0..3` if busy).
3. Configure hardware scaling (`0xc4204476`, e.g. `type=1 FIX_OUTPUT`, `1440×1080` for 4:3 or `1920×1080` for 16:9) and blending (`0xc4204473`, `blending_enable=1, glb_alpha_en=1, glb_alpha_val=255, order=0, pos_mode=0, hoffset=240, voffset=0`).
4. In the video loop: fill the next free ION ring buffer (`NV12` / `NV16` / `Y_ONLY` / `ARGB8888`) → `DISP_VOP_OVL_PUSH_FRAME` (`0xc4204462`) → wait `DISP_VOP_GET_VSYNC` (`0xc4204415`) → reclaim finished buffer cookies via `DISP_VOP_OVL_POP_FRAME` (`0xc4204463`).
5. On exit: wait ~40 ms → `DISP_VOP_OVL_RELEASE` (`0xc4204461`, reclaims in-flight cookies) → `DISP_VOP_CLOSE` (`0xc4204411`) → `DISP_CLOSE` (`0xc4204401`) → `munmap` / `close(share_fd)` / `ION_IOC_FREE`.

> **Note for `libduml_hal.so` callers (`duss_hal_display_*`):** `duss_hal_display_open/close/get_feature` take `dev_handle` (`duss_hal_obj_handle_t`), while all other `duss_hal_display_*` functions take `disp_inst` (`duss_disp_instance_handle_t`). `duss_frame_buffer_t` is `0x330` bytes (`+0x20: mem_buf`, `+0x28: pix_fmt`, `+0x38: w`, `+0x3c: h`, `+0x40/+0x5c/+0x78/+0x94: planes[0..3] {stride,offset,rsv,height,size}`, `+0xb0: plane_count`, `+0xb4: frame_id`).

---

## 5. Pending Hardware Checks (`⚠️` Untested Live)

1. Confirm whether `VIDEO0` (plane `4`) is free during idle/analog mode on live G3/N3 (or whether fallback to `OSD0..3` is needed).
2. Confirm kernel refcounting of `DISP_VOP_INIT` (`0xc4204410`) / `DISP_VOP_CLOSE` (`0xc4204411`) from an external `su:s0` process so teardown never disrupts `dji_glasses`'s DSI output.
3. Confirm per-plane `capsBitmap & 0x40` (hardware scaler) via `DISP_GET_FEATURE` (`0xc4204403`) on live VOP 0.
4. Confirm chroma byte order (`UV` vs `VU`) and luma range (BT.601 limited vs full) for `DUSS_PIXFMT_YUV8_SP420_YUV` (`kapi = 2`).
