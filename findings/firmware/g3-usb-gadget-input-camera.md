# Goggles 3 USB Gadget Compositions, Input Devices & Passthrough Cameras

Static map of the stock DJI Goggles 3 (`ZV902`) USB device-side compositions (configfs gadget `g1`),
who switches between them, how the stock UI binds its input devices, and which passthrough-camera
sensors the stock pipelines expect. It extends, and in one place corrects,
[`g3-root-and-comparison.md`](../root-and-security/g3-root-and-comparison.md) and
[`duml-and-duss.md`](../protocol/duml-and-duss.md) §4.

**Devices / firmware covered:** `ZV902` (G3) `01.00.1600` (build `38460`); every file cited here is
byte-identical in `01.00.1400`.
**Status:** ⚠️ static RE only.

---

## 1. Key Findings

1. **Seven compositions are defined, all in `/system/etc/init/init.e3t.usb.rc`** (⚠️). VID `0x2ca3`,
   PID `0x0020` except the two UVC ones (`0x0021`). Each `on property:sys.usb.config=<value>`
   handler re-links functions under `configs/c.1/fN`; `none` unbinds the UDC and removes `f1..f8`.

   | `sys.usb.config` | Functions linked (order) | PID | `adbd` |
   |---|---|---|---|
   | `rndis,mass_storage,bulk,acm,adb` | `rndis.0`, `mass_storage.0`, `ffs.bulk`, `ffs.bulk4`, `ffs.bulk5`, `ffs.bulk6`, `ffs.bulk1`, `ffs.adb` | `0x0020` | started |
   | `rndis,mass_storage,bulk,acm` | same without `ffs.adb` | `0x0020` | — |
   | `acm,adb` | `acm.0`, `ffs.adb` | `0x0020` | started |
   | `acm` | `acm.0` | `0x0020` | — |
   | `uvc,adb` | `uvc.usb0`, `ffs.adb` | `0x0021` | started |
   | `uvc` | `uvc.usb0` | `0x0021` | — |
   | `none` | (unbind) | — | stopped |

   Despite their names, the two `rndis,…,acm` compositions do **not** link `acm.0`; a CDC-ACM
   function only appears in `acm` and `acm,adb`. The five FunctionFS bulk functions are served by
   `usb_bulk_raw` instances (`usb_bulk_raw`, `… 1`, `… 4`, `… 5`, `… 6`, all `u:r:dji_services:s0`).
2. **Boot-time choice (`setup_usb.sh`)** (⚠️): production units (`mp_state=production` and
   `secure_debug=0`, or no `secure_debug`) get `rndis,mass_storage,bulk,acm` (no ADB) and the script
   deletes `/blackbox/system/adb/*`; every other unit gets `rndis,mass_storage,bulk,acm,adb`.
   The script also contains an `acm,adb` branch for `/data/wifi_factory`, but the test is written
   `if [-f /data/wifi_factory ];` (missing space), which the shell runs as a non-existent command
   `[-f`, so that branch can never be taken. **Correction:** upstream says `setup_usb.sh` "chooses
   `acm,adb` via `mp_state=production` + `/data/wifi_factory`"; statically it never does.
3. **`acm,adb` comes from `dji_network`'s RF-certification mode** (⚠️). `dji_network`
   (`v1_proc_cert_factory_test_server_run`, "Start engpc mode") runs `setenforce 0`, sets
   `sys.usb.config none` then `acm,adb` (protocol v3) or `rndis,mass_storage,bulk,acm` (v1), reloads
   `sprdbt_tty.ko`, starts `dji_engpc` (Wi-Fi/BT engineering tool) and uses the markers
   `/data/wifi_factory` and `/data/misc/wifi/start_engpc`. This is a plausible origin of the
   `acm,adb` state observed live upstream, but that link is not proven. **Never trigger this mode**:
   it is an RF test path and disables SELinux enforcement.
4. **UVC webcam composition exists but is disabled** (⚠️). `uvc.usb0` is pre-built at boot with one
   MJPEG format, 1920×1080, `dwFrameInterval 166667` (60 fps), `58,982,400` bit/s, `streaming_maxpacket
   3072`, `maxburst 14`, `interval 2`. The switch to `uvc` lives in `libMediaServerCommon.so`
   (`dji::UvcManager`, `UvcStateHandler`) and the OMX sink `OMX.dji.video_writer.uvc`
   (`libOmxUvcSink.so`, `duss_hal_attach_linux_uvc` / `duss_hal_uvc_xfer` from `libduml_hal.so`), but
   `/system/etc/dji_media_service.json` sets `modes.uvc_only.supportable = false` on G3.
5. **`dji_sys` USB state machine strings are generic** (⚠️). `dji_sys` knows `persist.sys.usb_sm` /
   `persist.sys.usb_sm_prop` and values such as `rndis,empty_storage,bulk[,adb]` and
   `rndis,mass_storage,bulk`, but G3's init has no handler for them, so setting them would leave the
   gadget unbound.
6. **Input devices are bound by name, not by `eventN` number** (⚠️). `zv902_gui_input.json` lists
   `gpio_keys`, `omc_keys`, `wheel_keys` (`KEY`), `ext_touch` (`CURSOR`) and `ext_key` (`KEY`).
   `libewplatform_unity.so` scans `/dev/input/event%d`, matches each device name and watches
   `/dev/input` with `inotify` for hot-plugged devices (`IN_CREATE`/`IN_DELETE`). The `eventN` index of
   the touch device is therefore not fixed by firmware; mods should match `EVIOCGNAME` instead of
   hard-coding `event1`/`event3`. Key map (Linux → Embedded Wizard): `158 KEY_BACK → 201`,
   `28 KEY_ENTER → 209`, `108 KEY_DOWN → 206`, `103 KEY_UP → 205`, `106 KEY_RIGHT → 207`,
   `105 KEY_LEFT → 208`; `touch_log_divider = 5`. (Upstream already lists the Linux codes; the EW
   codes, the name-based binding and the hot-plug watch are new.)
7. **Passthrough cameras** (⚠️): `recorder_cfg.json` and `plugins.conf` select sensors by name,
   `HI556_LEFT|OV5675_LEFT` (and `_RIGHT` for the 3D path), i.e. two possible sensor models per eye.
   The 3D path stitches two 1280×720 streams to 2560×720 (`video_stitch.c2d`) and publishes on MDC
   channel `zv902_3d_vst_chn`. The camera stack has its own encoder plugin
   (`/system/lib64/camera/plugins/venc/libdcam_venc_h26x.so`), which uses the same
   `duss_hal_venc_*` HAL (see [`g3-venc-hal.md`](g3-venc-hal.md)).

## 2. Method

Static reading of stock init scripts and JSON, string and import analysis with NDK r25c
`llvm-nm`/`llvm-readelf`. Files (fw `1600`, SHA-256 prefix): `init.e3t.usb.rc` `cf2459e6441f91e2`,
`setup_usb.sh` `904d3fd8c4b40640`, `dji_network` `ec9d250360055a9a`, `dji_media_service.json`
`3fa1bf9798435190`, `libMediaServerCommon.so` `b6b5e8d64675017a`, `libOmxUvcSink.so`
`3cb62a48a74991db`, `zv902_gui_input.json` `292837361790e7bc`, `libewplatform_unity.so`
`073851dd8c3be084`, `plugins.conf` `acf0c5497388a6ff`, `recorder_cfg.json` `ed2c0b8373f01c4d`.
The `1400` copies of `init.e3t.usb.rc`, `setup_usb.sh`, `dji_network`, `dji_media_service.json`,
`zv902_gui_input.json`, `plugins.conf` and `recorder_cfg.json` have the same hashes.

## 3. Details

- Gadget strings at boot: manufacturer `DJI`, product `Goggles3`, placeholder serial replaced by
  `setup_usb.sh` from `/factory_data/usb_serial` or the `chip_sn=` kernel argument.
- FunctionFS mounts: `/dev/usb-ffs/{adb,bulk,bulk1,bulk4,bulk5,bulk6}` (`mode=0777,uid=2000,gid=2000`).
- `init_usb2` sets `service.adb.tcp.port 5555` before starting the bulk daemons and `setup_usb`.

## 4. Disproven / Dead Ends (`❌`)

| Attempt | Scope (device, firmware, method, date) | Why it failed |
|---|---|---|
| `setup_usb.sh` selects `acm,adb` when `/data/wifi_factory` exists | G3 `1400`/`1600`, static read of the script, 2026-12-07 | The test `[-f …` is malformed and always false. Host check with a POSIX `sh` (same construct, existing file): `[-f: command not found`, branch not taken. Not yet run under the device's `mksh` |
| Fixed `/dev/input/eventN` for G3 touch | G3 `1600`, static, 2026-12-07 | Stock binds by device name with hot-plug; no fixed index in firmware |

## 5. Pending Hardware Checks

1. Read-only: `getprop sys.usb.config`, `getprop sys.usb.state`, `ls -l /sys/kernel/config/usb_gadget/g1/configs/c.1/`
   on a stock unit before and after the ADB-enable path, to confirm which process sets `acm,adb`.
2. Read-only: `cat /proc/bus/input/devices` to record the `eventN` ↔ name mapping (touch, 5D keys).
3. Do **not** set `sys.usb.config=uvc` on a unit without a recovery path; the media service declares
   `uvc_only` unsupported, so the UVC function would have no producer.
