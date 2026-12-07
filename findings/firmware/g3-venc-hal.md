# Goggles 3 Hardware Video Encoder: `duss_hal_venc_*` HAL & DVR Pipeline

Static reverse engineering of the stock DJI Goggles 3 (`ZV902`) hardware H.264/H.265 encoder stack:
the in-process DUSS HAL object model, the `duss_hal_venc_*` entry points, the start-config /
rate-control / info / encode-frame structures, and the stock DVR (`recorder_cfg.json`) pipeline that
drives it. This is what a mod or NDK daemon would have to call to record or re-encode video
without going through the stock recorder.

**Devices / firmware covered:** `ZV902` (G3) `01.00.1600` (build `38460`), parity checked against
`01.00.1400` (OTA `system` image).
**Status:** ⚠️ static RE only. Nothing in this document has been run on hardware.

---

## 1. Key Findings

1. **Layering** (⚠️): OMX `OMX.dji.video_encoder.avc.vc8000e` / `OMX.dji.video_encoder.hevc.vc8000e`
   (`libOmxVC8000Enc.so`) → DUSS HAL `duss_hal_venc_*` (`libduml_vcodec.so`, internal source path
   `hardware/dji/common/codec/hal/venc/e3t/e3_venc.c`) → `J1_drv_*` (`lib264_drv.so`, H.264) or
   `hevc_enc_*` (`libhevc_enc.so`, H.265) → kernel nodes `/dev/codec-h264e`, `/dev/codec-h265e`,
   `/dev/codec-cdma`, `/dev/codec-r2t`.
   - Evidence: `NEEDED` + import tables of the four libraries; device strings in `lib264_drv.so` /
     `libhevc_enc.so` (fw `1600`). Despite its name, the "VC8000E" OMX component does **not** use
     `lib_vc_encoder.so` (`/dev/hx280`, Verisilicon, used for JPEG).
2. **`/dev/venc0..3` are not kernel nodes** (⚠️): they are names in the per-process DUSS HAL object
   registry. `libduml_vcodec.so` `.data` `0x60248` holds four 32-byte entries
   `{name, attach, detach, priv}` (`"/dev/venc0".."/dev/venc3"`, `duss_hal_attach_dji_venc`,
   `duss_hal_detach_dji_venc`, `NULL`), NULL-terminated; `e3_venc_create_handle@0x363f4` passes it to
   `duss_hal_initialize()` and then tries `duss_hal_device_open("/dev/vencN")` for N = 0..3.
3. **HAL object model** (⚠️): `duss_hal_attach_dji_venc@0x152c4` calls
   `duss_hal_core_register_device(name, desc, 0x28, 0x12610, &obj)`: a `0x68`-byte descriptor
   (generic ops), `0x28` bytes of extended ops (5 function pointers) and a `0x12610`-byte private
   context. Identical constants in fw `1400` (`@0x13c74`).
4. **Stock call sequence** (⚠️) from `dji::VC8000EVideoEnc::start@0x7d68`:
   `memset(cfg, 0, 0x120)` → fill (`updateStartCfg@0x7418`) → `duss_hal_device_set_cfg(obj, cfg)` →
   `duss_hal_device_start(obj, cfg)` → `duss_hal_venc_get_info` ×2 (SPS/PPS size, then copy) →
   per frame `duss_hal_venc_encfrm(obj, &frm)` (`processBuffer@0xa5b4`) → asynchronous callbacks →
   `duss_hal_device_stop(obj, &arg)` (`stop@0x86f0`).
5. **Start config is `0x120` bytes** (⚠️, partial field map in §3.3). Codec field `+0x28`:
   `0` = H.264, `1` = H.265. H.264 accepts NV12 only; H.265 accepts NV12 and 10-bit NV12.
6. **Stock DVR is H.264** (⚠️): `/system/etc/recorder_cfg.json` (identical in `1400`/`1600`) uses
   `video_encoder.avc`, 50 fps, 30 Mbit/s, profiles 1440×1080 / 1920×1080 at 30/50/60 fps
   (`30000000, 30000000, 40000000`), sink `container_muxer.mp4`, background ring
   `container_muxer.ldremux` (30 s).
7. **Parity `1400` ↔ `1600`** (⚠️): `libOmxVC8000Enc.so`, `libhevc_enc.so`, `lib264_drv.so`,
   `e3t_venc_test` and `recorder_cfg.json` are byte-identical. `libduml_vcodec.so` and
   `libduml_hal.so` differ, but the `duss_hal_venc_*` wrappers (`0x7360..0x748c`) disassemble
   identically, the HAL core API sits at the same addresses, and the attach constants are unchanged.
   Because the identical OMX binary drives both HAL builds, the start-config ABI it uses is stable.

## 2. Method

- Static: Ghidra 12.1.4 headless (decompiler post-script by exact function name) and NDK r25c
  `llvm-objdump`/`llvm-readelf`/`llvm-nm`. `libduml_vcodec.so` has no `.symtab` but ships a
  `.gnu_debugdata` (MiniDebugInfo) section, so internal functions keep their names
  (`hal_venc_open`, `priv_check_venc_start_config`, …).
- Stock files (fw `1600`, SHA-256 prefix):

| File | Size | SHA-256 (16) |
|---|---:|---|
| `/system/lib64/libduml_vcodec.so` | 332,784 | `43e3a531a9eaf8b2` |
| `/system/lib64/libduml_hal.so` | — | `a0eae435c39b1740` |
| `/system/lib64/libOmxVC8000Enc.so` | 68,528 | `e2ba2ad3d47a6ef9` |
| `/system/lib64/libhevc_enc.so` | 265,224 | `6ee00e5e3c8d2911` |
| `/system/lib64/lib264_drv.so` | 199,504 | `3bedcf8474a07a07` |
| `/system/bin/e3t_venc_test` | 135,672 | `92de93379473ed45` |
| `/system/etc/recorder_cfg.json` | 5,176 | `ed2c0b8373f01c4d` |

  fw `1400`: `libduml_vcodec.so` `7d684b3c84676e2a`, `libduml_hal.so` `a69bfc082e7a282f`.
- The `1600` files were cross-checked against a clean, unmodified `1600` system backup (same hashes).

## 3. Details

### 3.1 Generic DUSS HAL device API (`libduml_hal.so`, same addresses in `1400`/`1600`)

| Function | Address | Behaviour |
|---|---|---|
| `int duss_hal_initialize(const hal_dev_entry_t *tbl)` | `0x2463c` | Runs each entry's `attach(name, &priv)`; table of `{name, attach, detach, priv}` (32 B each), terminated by `name == NULL` |
| `int duss_hal_device_open(const char *name, void *arg, duss_hal_obj_t **obj)` | `0x23a60` | `bsearch` by name; calls `obj->open(obj, arg)`; state 0→1. `-1007` not found, `-1004` already open |
| `int duss_hal_device_set_cfg(duss_hal_obj_t *obj, void *cfg)` | `0x2418c` | Requires state bit0 (opened) |
| `int duss_hal_device_start(duss_hal_obj_t *obj, void *cfg)` | `0x24330` | Requires opened; state → 2 |
| `int duss_hal_device_stop(duss_hal_obj_t *obj, void *arg)` | `0x243b4` | Requires started (bit1); state → 1 |
| `int duss_hal_device_close(duss_hal_obj_t *obj)` | `0x23e34` | |
| `int duss_hal_deinitialize(void)` | `0x24a48` | |
| `int duss_hal_core_register_device(name, desc, ext_ops_size, priv_size, &obj)` | `0x232f0` | Max `0xc0` objects per process |

`duss_hal_obj_t` (allocated by `duss_hal_core_register_device`):

| Offset | Field |
|---|---|
| `+0x00` | `char *name` |
| `+0x08` | `u8 state` (0 closed, 1 opened, 2 started) |
| `+0x09` | `u8 log module` (`0x11` = venc) |
| `+0x0a` | `u16 instance index` (count of same-module objects) |
| `+0x0c` | `u32 open refcount` |
| `+0x18`, `+0x20` | `HAL_OBJ_MUTEX`, `HAL_APP_MUTEX` |
| `+0x28 .. +0x50` | `open, close, set_cfg, get_cfg, start, stop` |
| `+0x68` | pointer to extended ops |
| `+0x70` | pointer to private context (`0x12610` B for venc) |

Return codes seen: `-1001` lock/arg failure, `-1003` mutex or bad parameter, `-1004` wrong state,
`-1007` object not found, `-1009` op not implemented.

### 3.2 `duss_hal_venc_*` entry points (`libduml_vcodec.so`)

Thin wrappers that dispatch through `obj->ext_ops` (`+0x68`); addresses identical in `1400`/`1600`.

| Wrapper | Address | `ext_ops` slot | Implementation (`1600`) | State required |
|---|---|---|---|---|
| `duss_hal_venc_set_ratectrl(obj, rc)` | `0x7360` | `[0]` | `hal_venc_set_ratectrl@0x1c38c` | started |
| `duss_hal_venc_get_ratectrl(obj, rc)` | `0x7388` | `[1]` | `hal_venc_get_ratectrl` | started |
| `duss_hal_venc_get_info(obj, info)` | `0x7434` | `[2]` | `hal_venc_get_info@0x1eb10` | opened or started |
| `duss_hal_venc_set_info(obj, info)` | `0x7460` | `[3]` | `hal_venc_set_info` (debug-hub dump control) | opened or started |
| `duss_hal_venc_encfrm(obj, frm)` | `0x73b0` | `[4]` | `hal_venc_encfrm` (takes `obj+0x18` mutex) | started |

Generic ops installed by the attach: `hal_venc_open@0x1542c` (allocates queues, events
`vencSync`/`vencAbort`/`vencStop`; ignores the open argument), `hal_venc_set_config@0x17070`,
`hal_venc_get_config`, `hal_venc_start`, `hal_venc_stop`, `hal_venc_close`.

### 3.3 Start config (`0x120` B, passed to both `set_cfg` and `start`)

Cross-read from the OMX writer (`updateStartCfg`) and the HAL readers
(`priv_check_venc_start_config`, `hal_venc_set_config`, `hal_venc_start`). Unlisted offsets are
unknown and were left zero by the stock OMX component.

| Offset | Type | Meaning | Evidence |
|---|---|---|---|
| `+0x00` | u32 | pixel format: `2` = NV12, `0x3eb` = 10-bit NV12 (H.265 only) | check fn error strings |
| `+0x04` / `+0x08` | u32 | input width / height | "input(%dx%d)" |
| `+0x14` / `+0x18` | u32 | frame rate num / den | `den*1e6/num` frame interval |
| `+0x28` | u32 | codec: `0` = H.264, `1` = H.265 | "selected codec unsupported" |
| `+0x2c` | u32 | target bitrate (bit/s) | OMX `nBitrate`; "enc_bitrate" |
| `+0x30` | u32 | enc mode: `0` storage, `1` v_storage, `2` playback, `3` liveview, `4` msliceliveview, `5` ondi_liveview, `6` interactive, `7` auxliveview, `8` low_bandwidth, `9` iqv | `EncModeName@0x60090` |
| `+0x40` | u32 | work mode: `0` offline, `1` hardlink, `2` linesync | `WorkModeName@0x60078` |
| `+0x44 .. +0x50` | u32 ×4 | crop left / right / top / bottom | crop checks |
| `+0x54` / `+0x58` | u32 | encode width / height | "enc(%dx%d)" |
| `+0x70` / `+0x78` | ptr | stream-buffer-full callback / user ctx | OMX sets `streamBufferFullCallback`, `this` |
| `+0x88` / `+0x90` | ptr | frame-buffer-empty callback / user ctx | OMX sets `frameBufferEmptyCallback`, `this` |
| `+0x98` / `+0xa0` | ptr | third callback / ctx (not set by OMX) | copied by `hal_venc_start` |
| `+0xa8` | ptr | optional buffer-pool descriptor (`0x30` B, enables buffer validation) | `memcpy(priv+0x121c8, …, 0x30)` |
| `+0xb0` | u32 | OMX writes `1` (meaning unknown) | |
| `+0xc0` | u32 | GOP / IDR interval (`0` = mode default) | OMX log "gop %d" |
| `+0xde` | u8 bit0 | re-encode enable | |
| `+0xe0` / `+0xe8` | ptr | re-encode callback / ctx | |
| `+0x110` | u64 | stream-header version, must be `0x10134d88f` in liveview modes 3/4 | check fn |
| `+0x118` | u32 | encoding parallelism, `< 3` (OMX: `1`) | check fn |

Constraints enforced by the HAL: H.265 minimum encode width 640 and crop aligned to 2 pixels;
`w × h × fps > 3840 × 2160 × 60` forces parallelism 2; frame/stream plane offsets must be 256-aligned.

### 3.4 Other structures

- **Rate control** (`set_ratectrl` / `get_ratectrl`, 12 B): `{u32 bit_rate; u32 fps_num; u32 fps_den;}`.
  Zero fields are rejected (`-1003`); the new values are stored and applied on the next frame (a
  change larger than 50 % only logs a warning).
- **Info** (`get_info`, `0x18` B): `{u32 type; u32 pad; u64 reserved; void *data;}`.
  `type 2` writes the stream-header size (SPS/PPS, plus VPS for H.265) to `*(u32 *)data`;
  `type 1` copies the header into `data` (fails with `-1004` until the header exists).
  Types `3`, `9`, `11` are H.265-only (`HEVC_ENC_INFO_MAX_CBSIZE`, `…_MIN_CB_PER_ENCODE`, …);
  `0`, `4`–`8` are rejected.
- **Encode-frame request** (`encfrm`, partial): `+0x00 duss_frame_buffer *` (input),
  `+0x10 duss_stream_buffer *` primary output, `+0x18` secondary output (OMX supplies it only when the
  codec value is `1`), `+0x30` / `+0x38` zeroed by OMX.
- **`duss_frame_buffer`** (partial): `+0x20` HAL memory handle (`duss_hal_mem_get_phys_addr`),
  `+0x30` PTS, `+0x38` / `+0x3c` width / height, `+0x44` / `+0x60` plane 0 / plane 1 offsets.
  **`duss_stream_buffer`** (partial): `+0x20` memory handle, `+0x3c` plane 0 offset.
- **Callback parameters**: frame-empty `{duss_frame_buffer *fb; …}`; stream-full
  `{duss_stream_buffer *sb1 @+0x00; duss_stream_buffer *sb2 @+0x08 (must be NULL); int @+0x20; int hw_error @+0x24}`.
  A non-zero `hw_error` makes the stock OMX component restart the instance.

### 3.5 Minimal sequence for an NDK daemon (untested)

```c
/* dlopen("libduml_hal.so"), dlopen("libduml_vcodec.so"); resolve the symbols below. */
static const hal_dev_entry_t tbl[] = {
    { "/dev/venc0", duss_hal_attach_dji_venc, duss_hal_detach_dji_venc, NULL },
    { NULL, NULL, NULL, NULL } };
duss_hal_initialize(tbl);
uint32_t open_arg = 0;                      /* hal_venc_open ignores it */
duss_hal_device_open("/dev/venc0", &open_arg, &obj);
uint8_t cfg[0x120] = {0};                   /* fill per §3.3, codec=0, NV12, callbacks */
duss_hal_device_set_cfg(obj, cfg);
duss_hal_device_start(obj, cfg);
/* get_info type 2 → size, type 1 → SPS/PPS; then duss_hal_venc_encfrm() per NV12 frame;
   encoded data arrives through the stream-full callback. */
duss_hal_device_stop(obj, &stop_arg);
duss_hal_device_close(obj);
duss_hal_deinitialize();
```

Input/output buffers must be physically contiguous HAL/ION memory (`duss_hal_mem_alloc`,
`duss_hal_mem_get_phys_addr`, `duss_hal_mem_sync_ext`), as in the stock `e3t_venc_test`.

### 3.6 Safety notes

- The HAL registry is **per process**, so a separate daemon gets its own `/dev/venc0` object, but the
  kernel encoder cores are shared with the stock recorder (OMX takes `/dev/venc0` through
  `dji::ResourceManager::acquire`). Do not encode while stock DVR is recording until contention has
  been tested.
- Do not use `set_info` (debug-hub dumps write to `/blackbox/codec_debug_hub`) or the
  `/dev/codec-*` nodes directly (register programming happens in user space in `lib264_drv.so` /
  `libhevc_enc.so`, including `/dev/mem` mappings).
- `e3t_venc_test` is a stock factory tool (`Usage: e3t_venc_test json_config_file`); it reads
  `/system/etc/venc_test/*` and is a reference for buffer setup, not something to run blindly.

## 4. Disproven / Dead Ends (`❌`)

| Attempt | Scope (device, firmware, method, date) | Why it failed |
|---|---|---|
| Look for `duss_hal_venc_*` definitions in `libduml_hal.so` | G3 `1600`, `llvm-nm -D`, 2026-12-07 | Not there: defined in `libduml_vcodec.so`; `libduml_hal.so` only has the generic core |
| Treat `/dev/venc0` as a kernel node (permissions/SELinux) | G3 `1600`, static, 2026-12-07 | It is an in-process HAL object name; the kernel nodes are `/dev/codec-h26?e`, `-cdma`, `-r2t` |
| Decompile by name when two symbols alias one address | G3 `1600`, Ghidra 12 headless, 2026-12-07 | Only one alias is kept as the function name; request the surviving name |

## 5. Pending Hardware Checks

1. `ls -lZ /dev/codec-h264e /dev/codec-h265e /dev/codec-cdma /dev/codec-r2t` (read-only) to record
   owner, mode and SELinux label.
2. With the stock DVR idle, run a small NDK probe that only does `initialize` → `open` → `get_info`
   (type 2, expected `-1004` before start) → `close`, to confirm the object model without encoding.
3. Encode a short NV12 test pattern at 1280×720 H.264 and verify the stream (and the SPS/PPS from
   `get_info`) with `ffprobe`; then repeat while stock DVR records to observe contention.
4. Confirm the meaning of start-config `+0xb0`, the third callback pair, and the `encfrm` `+0x08` field.
