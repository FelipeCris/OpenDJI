# Stock `dji_sdrs_agent` Multi-Profile Switching (`pigeon_current_type`) & S2 Ownership Contract

> **Scope:** Independent static and on-device verification of stock DJI firmware (`e3t_zv902`, Goggles 3 `fw 01.00.1600`, build `38460`) covering how `dji_sdrs_agent` manages Sparrow2 firmware profiles, `/cali/sdr/nvram/pigeon_current_type`, and modem ownership. Strictly for personally owned hardware; receive-only policy; zero proprietary binaries or device identifiers.
>
> **Status badges:** ✅ hardware-verified · ⚠️ static / partial · ❌ disproven.

Complements [`radio-control-and-telemetry.md`](radio-control-and-telemetry.md) and [`../root-and-security/g3-root-and-comparison.md`](../root-and-security/g3-root-and-comparison.md).

---

## Summary of Findings

- **❌ Disproven — No stock analog CVBS mode in `dji_sdrs_agent` or `za530_pro`:** Stock `/system/bin/dji_sdrs_agent` and `/vendor/modem_firmware/sparrow2/za530_pro/` do **not** implement an analog FPV receiver. `za530_pro` is a stock DJI O4 digital air-unit modem profile (`drone_type: 114`, `sdr_id: 48129`). Any analog video reception on Sparrow2 requires taking over the die from `dji_sdrs_agent` and running volatile RAM-patched Sparrow2 code (such as OpenDJI's `sdr/s2_ap_hook.c` + `s2_sdr_daemon`).
- **✅ Hardware-verified + static — `MULTI_BIN` profile selection (`pigeon_current_type`):** Stock Goggles 3 firmware bundles **9 named Sparrow2 digital profiles** (plus `universal` and `wa030`) under `/vendor/modem_firmware/sparrow2/<profile>/` declared in `/system/etc/dji.json` (`multi_type_compatibility`). `dji_sdrs_agent` tracks the active profile in `/cali/sdr/nvram/pigeon_current_type` and **copies that profile's images into root `/vendor/modem_firmware/sparrow2/`** and its NVRAM into `/cali/sdr/nvram/`.
- **⚠️ Practical impact on `sdr/s2_ap_bringup.py`:** Staging root `/vendor/modem_firmware/sparrow2/*.img` without checking `/cali/sdr/nvram/pigeon_current_type` makes volatile AP/L1C hook offsets fragile across aircraft profile switches. Notably, the G3 `fw 01.00.1400` root image sizes recorded in [`../root-and-security/g3-root-and-comparison.md`](../root-and-security/g3-root-and-comparison.md) (`ap.img = 317,344 B`, `l1c.img = 644,736 B`, `cp.img = 509,312 B`, `dsp.img = 255,648 B`, `scp.img = 46,816 B`) match the **`za530_pro` / `za530_lite`** profiles rather than `wa521` (`ap.img = 306,272 B`, `l1c.img = 589,888 B`).
- **✅ Hardware-verified + static — Stock S2 ownership & readiness contract:** Cleanly taking over Sparrow2 from `dji_sdrs_agent` (and cleanly returning it to stock digital operation) depends on coordinating four stock signals: `dji.sdrs_agent_service`, `init.svc.dji_sdrs_agent`, `/dev/.pigeon_bringup_done`, and internal USB `2ca3:1020`, while preserving `/cali/sdr/nvram/` intact.

---

## 1. Stock `dji_sdrs_agent` Service & Hardware Ownership

Confirmed statically from `/init.rc`, `/system/bin/product_config.sh`, `/system/etc/dji.json`, and `/system/bin/dji_sdrs_agent`, and hardware-verified on two retail Goggles 3 (`fw 01.00.1600`, build `38460`):

### Init Service Definition (`/init.rc`)

```rc
service dji_sdrs_agent /system/bin/dji_sdrs_agent
    disabled
    user root
    seclabel u:r:dji_services:s0

on property:dji.sdrs_agent_service=1
    start dji_sdrs_agent

on property:dji.sdrs_agent_service=0
    stop  dji_sdrs_agent
```

### Control Properties & Runtime Markers (`✅` Hardware + Static)

| Property / Marker | Normal Boot Value | Role & Evidence |
|---|---|---|
| `dji.sdrs_agent_service` | `1` (normal boot) · `0` (charger bootmode `1` or manual stop) | Primary init trigger property set in `/system/bin/product_config.sh` (line 180 normal / line 154 charger mode) and toggled in stock diagnostic scripts (`pro_sparrow2_0.sh`, `get_upload_sparrow2_0.sh`, `test_sdrlog_e3t_uart5_link.sh`). |
| `init.svc.dji_sdrs_agent` | `running` / `stopped` | Standard Android init service state. Verified `running` on live `01.00.1600` units. |
| `dji.sdrs_agent_service_startup` | `1` (after initial bringup) | Checked by `dji_sdrs_agent` (`0x47f84` string in `/system/bin/dji_sdrs_agent`) to avoid re-flashing an already-booted `2ca3:1020` Sparrow2 die. |
| `/dev/.pigeon_bringup_done` | File exists once ready | Runtime readiness marker created by `dji_sdrs_agent` (`0x47f55` string) after the 12-stage `fastboot` sequence completes. Verified present on live `38460` hardware. |

### Hardware Resources Owned by `dji_sdrs_agent` (`/system/etc/dji.json`)

| Resource | Stock Configuration | Role |
|---|---|---|
| Reset pin (`reset_pin`) | `group: 0, port: 0, index: 0` (`/sys/class/gpio/gpio0/value`) | Active-low reset pulse (`~11 ms`) drops Sparrow2 into BootROM `2ca3:0040` |
| System power pin (`sys_power_pin`) | `group: 3, port: 0, index: 0`, `power_level: "high"` | Sparrow2 subsystem power rail |
| FEM power pin (`fem_power_pin`) | `group: 3, port: 0, index: 3`, `power_level: "high"` | RF front-end module power rail |
| BootROM / LK USB IDs (`bootctrl.usb`) | Bus `1`, `btrom_pid: "0040"`, `btloader_pid: "d00d"` | `2ca3:0040` (`brload`) → `18d1:d00d` (`fastboot`) |
| Runtime USB (`2ca3:1020`) | Interfaces `4`, `7` (`s2_da`, EP `0x88`/`0x08`), `8`, `9` | Stock DUML relay (`vt_gnd:4`), telemetry, remote file, control |
| Runtime UART (`uart_log_in`) | `/dev/ttyS1`, `921600 8N1` | LK console during boot; die log stream at runtime |
| Fastboot staging manifest | `/etc/s2_fastboot.json` (12 GPT stages) | Matches `sdr/s2_ap_bringup.py` `STAGES` order 1:1 |

**Why stopping the agent before reset matters:** Because `dji_sdrs_agent` actively polls USB, `/dev/ttyS1`, and `gpio0`, pulsing `gpio0` while `init.svc.dji_sdrs_agent` is still `running` creates a race where `dji_sdrs_agent` re-runs `brload`/`fastboot` concurrently with an external loader.

> **USB gadget safety note:** Stopping `dji_sdrs_agent` (`setprop dji.sdrs_agent_service 0`) does **not** tear down the external PC-facing USB gadget (`2ca3:0020`), unlike stopping `dji_sys` (`setprop dji.system_service 0`), which drops the host USB bus (see [`../root-and-security/selinux-and-injection.md`](../root-and-security/selinux-and-injection.md) §3).

---

## 2. `multi_type_compatibility` (`MULTI_BIN`) & `/cali/sdr/nvram/pigeon_current_type`

### Mechanism (`✅` static in `/system/bin/dji_sdrs_agent` + `/system/etc/dji.json`; `✅` verified on G3 build `38460`)

Stock `dji_sdrs_agent` implements a multi-aircraft firmware switcher (`MULTI_BIN` log tag: `sa_get_pigeon_current_type`, `sa_get_pigeon_firmware_fold`, `sa_get_pigeon_nvram_fold`, `sa_copy_fw_to_pigeon_default`, `sa_check_nvram_integrity`, `sa_copy_nvram_to_cali_default`):

1. Active profile name is persisted in **`/cali/sdr/nvram/pigeon_current_type`** (plain ASCII, e.g. `za530_pro`, `9` bytes, verified on two retail G3 `38460` units and in the pre-mod eMMC baseline).
2. When switching aircraft/air-unit generation, `dji_sdrs_agent` executes three steps:
   - **Step 1 (`sa_copy_fw_to_pigeon_default`):** Copies `/vendor/modem_firmware/sparrow2/<firmware_fold>/*` into `/vendor/modem_firmware/sparrow2/` (the root paths referenced by `/etc/s2_fastboot.json`).
   - **Step 2 (`sa_check_nvram_integrity`):** Validates `amt.bin` (`428,128 B`), `rf_nvram.bin` (`10,336 B`), `cp_nvram.bin` (`1,120 B`), and `share_info.bin` (`80 B`) — `pwr.bin` (`123,248 B`) has `"need_check": false` — against `/cali/sdr/nvram/*_bak.bin` backups and `/vendor/modem_firmware/sparrow2/*` factory defaults (`dji.json` lines 2582–2593).
   - **Step 3 (`sa_copy_nvram_to_cali_default`):** Copies `/cali/sdr/nvram/<nvram_fold>/cp_nvram.bin` into `/cali/sdr/nvram/cp_nvram.bin`.

On a retail Goggles 3 (`fw 01.00.1600`, build `38460`) with `pigeon_current_type = za530_pro`, SHA-256 verification confirms `/vendor/modem_firmware/sparrow2/ap.img` is **byte-identical** to `/vendor/modem_firmware/sparrow2/za530_pro/ap.img` (`58b074006d34cfe9...`).

### Stock Profile Table (`/system/etc/dji.json` lines 2594–2616, G3 `fw 01.00.1600` / build `38460`)

`multi_type_default = "wa520"`. Observed image sizes (in bytes) under `/vendor/modem_firmware/sparrow2/<firmware_fold>/`:

| `drone_name` | `drone_type` | `sdr_id` | `nvram_fold` | `ap.img` | `l1c.img` | `cp.img` | `dsp.img` | `scp.img` |
|---|---:|---:|---|---:|---:|---:|---:|---:|
| `wa520` *(default)* | `94` | `34817` | `nvram_wa520` | `265,792` | `542,304` | `442,336` | `358,432` | `58,176` |
| `wa233` | `90` | `32769` | `nvram_wa233` | `268,896` | `561,568` | `401,856` | `358,784` | `46,816` |
| `wa140` | `93` | `34305` | `nvram_wa140` | `268,896` | `561,568` | `401,312` | `358,784` | `46,816` |
| `wm1695` | `80` | `10280` | `nvram_wm1695` | `309,600` | `597,856` | `430,368` | `359,648` | `46,816` |
| `wa521` | `104` | `42497` | `nvram_wa521` | `306,272` | `589,888` | `422,784` | `359,616` | `58,176` |
| `za530_lite` | `113` | `48641` | `nvram_za530_lite` | `317,344` | `644,736` | `509,312` | `255,648` | `46,816` |
| **`za530_pro`** | **`114`** | **`48129`** | **`nvram_za530_pro`** | **`317,344`** | **`644,736`** | **`509,312`** | **`255,648`** | **`46,816`** |
| `wa020` | `124` | `158` | `nvram_wa020` | `315,232` | `625,632` | `472,704` | `254,976` | `58,176` |
| `wa530` (`universal:false`) | `127` | `159` | `nvram_wa530` | `388,992` | `676,960` | `544,704` | `252,000` | `58,176` |
| `universal` *(extra dir)* | — | — | — | `390,336` | `677,216` | `551,904` | `252,288` | `58,176` |

*(On `01.00.1600`, `/vendor/modem_firmware/sparrow2/` also contains an extra `wa030/` directory with `ap.img` `345,024 B` beyond the 9 `support_type` entries.)*

> **Critical pitfall for OpenDJI `sdr/s2_ap_bringup.py`:**
> 1. **Root `/vendor/modem_firmware/sparrow2/` is mutable across aircraft switches.** Every profile has distinct `ap.img` and `l1c.img` builds with different symbol offsets. A G3 last paired with `wa520` (`265,792 B`) or `wa521` (`306,272 B`) will fail `s2_ap_bringup.py`'s `expected_omc` check (`0x0000a625` @ `0x898`) if it blindly stages the root directory.
> 2. **File size alone does NOT distinguish `za530_pro` from `za530_lite`.** Both profiles have identical byte sizes (`317,344 / 644,736 / 509,312 / 255,648 / 46,816 B`), yet every `.img` has a different SHA-256 digest (`za530_pro/ap.img` starts with `58b07400...` vs `za530_lite/ap.img` `499e998e...`). Bringup scripts must verify either `pigeon_current_type` + SHA-256 or stage explicitly from a known-good profile subdirectory (e.g. `/vendor/modem_firmware/sparrow2/za530_pro/`), while keeping `expected_omc` and `l1c_band4_check` fail-closed.
> 3. **Clarification on `g3-root-and-comparison.md`:** The G3 `fw 01.00.1400` (`build 32055`) root sizes documented in `g3-root-and-comparison.md` (`317,344 / 644,736 / 509,312 / 255,648 / 46,816 B`) match `za530_pro` / `za530_lite`, not `wa521` (`306,272 B`). Checking `/cali/sdr/nvram/pigeon_current_type` on the G3 `1400` test unit will confirm which profile was active when those offsets were extracted.

---

## 3. Deterministic S2 Takeover & Clean-Restore Sequence

Recommended preflight and teardown contract for any volatile Sparrow2 bringup (`sdr/s2_ap_bringup.py`, `sdr/odji_analog_start.sh`, or future on-device helpers), matching the handoff sequence used by stock DJI factory/diagnostic scripts (`pro_sparrow2_0.sh`, `get_upload_sparrow2_0.sh`, `test_sdrlog_e3t_uart5_link.sh`):

### Phase A — Preflight (Read-Only, Before Touching `gpio0`)

1. **Check build & profile:** Read `ro.product.device`, `ro.build.version.incremental`, and `/cali/sdr/nvram/pigeon_current_type` (strip `\r\n`).
2. **Verify stock agent readiness:** Confirm `getprop dji.sdrs_agent_service == 1`, `getprop init.svc.dji_sdrs_agent == running`, `/dev/.pigeon_bringup_done` exists, and internal USB enumerates `2ca3:1020`.
3. **Verify image provenance:** Confirm the target profile directory exists under `/vendor/modem_firmware/sparrow2/<profile>/` and check `sha256sum` of `ap.img` / `l1c.img` against the hook profile's expected build before resetting the die.
4. **Never mutate `/cali/sdr/nvram/`:** Calibration and pairing NVRAM (`amt.bin`, `cp_nvram.bin`, `rf_nvram.bin`, `share_info.bin`) are read-only inputs to `fastboot flash` during volatile bringup.

*(See [`../../sdr/s2_profile_preflight.py`](../../sdr/s2_profile_preflight.py) for an automated, strictly read-only preflight check implementing Phase A.)*

### Phase B — Quiesce Stock Agent & Take Ownership

1. `setprop dji.sdrs_agent_service 0`
2. **Wait for `getprop init.svc.dji_sdrs_agent` to report `stopped`** (poll up to ~5 s; do not rely solely on a fixed `sleep` before pulsing `gpio0`, to prevent an agent-active reset race).
3. Pulse `/sys/class/gpio/gpio0/value` (`0` → `11–300 ms` → `1`) and verify BootROM `2ca3:0040` → `die_probe brload` → LK `18d1:d00d` → volatile RAM hook injection → `2ca3:1020` SuperSpeed enumeration.
4. Re-enable `setprop dji.sdrs_agent_service 1` **after** `2ca3:1020` enumerates so stock CP/L1C/RFIC initialization proceeds while `usb0bulk10` remains open (`sa_bootctrl_task_entry` skips re-flashing an already-booted `2ca3:1020` die).

### Phase C — Clean Restore to 100% Stock Digital Operation

1. Stop `s2_sdr_daemon` and release `usb0bulk10`.
2. `setprop dji.sdrs_agent_service 0` and wait for `init.svc.dji_sdrs_agent == stopped`.
3. Pulse `gpio0` (`0` → `300 ms` → `1`) to clear volatile ITCM/LK patches completely.
4. `setprop dji.sdrs_agent_service 1` and verify all four readiness checks return green:
   - `getprop init.svc.dji_sdrs_agent == running`
   - `/sys/bus/usb/devices/*/idProduct` contains `1020` (`2ca3:1020`, `speed=5000`)
   - `/dev/.pigeon_bringup_done` present
   - `/cali/sdr/nvram/pigeon_current_type` unchanged.

---

## 4. Goggles 3 `fw 01.00.1600` (`build 38460`) `za530_pro` Reference Digests (`⚠️` static)

Stock read-only `/vendor/modem_firmware/sparrow2/` images from retail Goggles 3 `fw 01.00.1600` (`build 38460`), for offline cross-check against OpenDJI's G3 `fw 01.00.1400` (`build 32055`) unit:

| Stock Vendor Image (`za530_pro`) | Size (B) | SHA-256 (`fw 01.00.1600` / `38460`) |
|---|---:|---|
| `bootarea.img` (shared root) | `131,072` | `8c5e2f92422048608d252144e904bd78b983310b84f25603c0ad90fcc5c5a52f` |
| `za530_pro/ap.img` | `317,344` | `58b074006d34cfe9f5a0d86f7972df9c4f6783adee333b2c9172d6f61011cea6` |
| `za530_pro/l1c.img` | `644,736` | `05563b6cd1182ba8de79f97278272a103858119b9c2238e80c63940b12bc8cc6` |
| `za530_pro/cp.img` | `509,312` | `2b223dfd407beda9a4139cb07e8621373d51950c5ecea242f018911cb97e9e0b` |
| `za530_pro/dsp.img` | `255,648` | `aa2d3781522eb835da6811bd644336a9396488f45b0b89761bb9f586c0301a56` |
| `za530_pro/scp.img` | `46,816` | `0d657898803c000be759d0dd84d4c01bb9e3d3cfa3500a09168e4df65e20ee29` |

**Open check (⚠️ requires G3 `1400` hash comparison):** If `za530_pro/{ap,l1c}.img` on G3 `1400` (`32055`) share these exact SHA-256 digests, then OpenDJI's `-DTARGET_G3_1400` hook (`s2_ap_hook_g3.bin`) and Band 4 L1C patch table are byte-compatible with G3 `1600` (`38460`) out of the box (still subject to live `expected_omc` + `l1c_band4_check` verification).

---

## 5. Clean-Room Note: Dedicated DUSS Display Plane vs UI dmabuf Blitting (`⚠️` static)

OpenDJI's `mod_sdr_view.so` currently renders `sdr-canvas.bin` (`640×360` → 2× `1280×720`) by writing into `dji_glasses`'s `1920×1080` ARGB UI dmabufs and calling `odji_display_hook_repush()`. As noted in [`analog-fm-cvbs-and-ui.md`](analog-fm-cvbs-and-ui.md), live presentation of `mod_sdr_view.so` + `mod_analog_menu.so` inside `dji_glasses` under `u:r:dji_services:s0` remains open.

Static inspection of stock `/system/lib64/libduml_hal.so` shows an alternative hardware-composited path already present in DJI's display HAL:

- `duss_hal_display_aquire_plane` *(note DJI's spelling: `aquire`)*
- `duss_hal_display_push_frame`
- `duss_hal_display_plane_blending_set`
- `duss_hal_display_register_frame_cycle_callback`
- Runtime VOP plane state exposed via `/proc/display/status` (`VOP 0`, `plane N`).

**Why this matters for OpenDJI:** Acquiring a dedicated video plane from a standalone daemon (`s2_sdr_daemon` or a display helper) lets analog video frames bypass the UI software-rendered dmabufs entirely—avoiding `dji_glasses` `LD_PRELOAD` fragility while letting stock/ODJI menus composite above the video plane via Z-order (`plane_blending_set`). Exact `duss_hal_display_aquire_plane` struct layouts and SELinux domain requirements for an open-source caller remain **⚠️ untested** and are a clean-room follow-up target.

---

## 6. Read-Only Verification Commands (Own Hardware)

Run `python3 sdr/s2_profile_preflight.py --check`, or run directly over ADB root on Goggles 3 or N3 (zero writes):

```sh
# 1. Build, stock SDR agent state, and bringup witness
adb shell 'getprop ro.product.device; getprop ro.build.version.incremental; \
  getprop dji.sdrs_agent_service; getprop init.svc.dji_sdrs_agent; \
  ls -l /dev/.pigeon_bringup_done 2>&1'

# 2. Active Sparrow2 profile and root vs profile SHA-256 comparison
adb shell 'P=$(tr -d "\r\n" < /cali/sdr/nvram/pigeon_current_type 2>/dev/null); \
  echo "pigeon_current_type=$P"; \
  sha256sum /vendor/modem_firmware/sparrow2/ap.img \
            /vendor/modem_firmware/sparrow2/$P/ap.img \
            /vendor/modem_firmware/sparrow2/l1c.img \
            /vendor/modem_firmware/sparrow2/$P/l1c.img 2>&1'

# 3. Internal Sparrow2 USB identity & link speed
adb shell 'for d in /sys/bus/usb/devices/*/idVendor; do
  dir="$(dirname "$d")"; v="$(cat "$d" 2>/dev/null)"; p="$(cat "$dir/idProduct" 2>/dev/null)"
  case "$v:$p" in 2ca3:*|18d1:d00d) echo "$(basename "$dir"): $v:$p speed=$(cat "$dir/speed" 2>/dev/null)M";; esac
done'
```
