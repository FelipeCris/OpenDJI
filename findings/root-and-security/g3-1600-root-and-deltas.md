# Goggles 3 (`ZV902`) Firmware `01.00.1600` (Build `38460`) — Root Status, Partitions & Deltas vs. `1400`

Extends [`g3-root-and-comparison.md`](g3-root-and-comparison.md) (which documented Goggles 3 `01.00.1400` / build `32055`) to **firmware `01.00.1600`** (`10.00.67.17`, incremental build **`38460`**, build date `2026-10-19`).

**Status:** ✅ hardware-verified on two retail Goggles 3 (`e3t_zv902`, `01.00.1600` / `38460`) including full 26-partition raw eMMC baseline · ⚠️ `0x60..0x63`/`0x65` sweep scoped to `1400` (`0x64` directly hardware-verified on `1600`).

---

## 1. Platform & Build Fingerprint (`01.00.1600` / `38460`, `✅` Hardware)

| Property / Field | Verified Value on `01.00.1600` |
|---|---|
| Hardware / Product | `e3t_zv902` (`Android NATIVE on E3T zv902`, ARM64 `arm64-v8a`, `cortex-a55`, Exynos 9810 / E3T) |
| Build Display ID | `e3t_zv902-userdebug 9 PD1A.180720.031 38460 test-keys` |
| Android / Kernel | Android 9 (API 28, security patch `2018-09-05`), Linux `5.4.123-rt59` aarch64 |
| Firmware Version | Public `01.00.1600` · Internal `10.00.67.17` (`ro.dji.build.version=10.00.67.17`) · Incremental `38460` |
| Build Date | `Mon Oct 19 14:45:31 CST 2026` (`ro.build.date.utc=1792392331`) |
| USB Identifiers | `VID 0x2CA3`, `PID 0x0020`, `bcdDevice 0x0504`; stock config `rndis,mass_storage,bulk,acm` (8 interfaces; `MI_04` = `EP 0x04 OUT` / `EP 0x85 IN` main DUML pipe) |
| SELinux / Verified Boot | `selinux=enforcing`, `verity=1` (`enforcing` on `/system` via `/dev/block/dm-0`), `secure_debug=0` |
| Filesystem Encryption | `ro.crypto.state=unsupported` (all `ext4` and `exFAT` partitions are unencrypted on eMMC) |

---

## 2. Session ADB Root Status on `01.00.1600` / `38460`

- **DUML session-root family (`target 0x1b`, `cmd_set 0x07`, `cmd_id 0x60..0x65`):**
  - **`cmd_id 0x64` (`✅` hardware-verified on `01.00.1600` / `38460`):** Sending DUML `cmd_set 0x07 / cmd_id 0x64` over `MI_04` (`EP 0x04 OUT`, e.g., via `toolya adb --yes`) re-enumerates the USB gadget to composition **`acm,adb`** (`sys.usb.config=acm,adb`), starts `/system/bin/adbd --root_seclabel=u:r:su:s0`, and provides an ADB root shell with `uid=0(root) gid=0(root) context=u:r:su:s0` (generic USB serial string `987654321ABCDEF`, defined statically in `/system/etc/init/init.e3t.usb.rc` line 82).
  - **Protocol observation on `0x64` (`✅` USBPcap-verified):** `cmd_id 0x64` does **not** return a DUML reply frame on `EP 0x85` — the read cancels as the gadget tears down and re-enumerates (~`0.7 s` later) with `CDC-ACM` + `ADB` (`0xff`) interfaces, completing standard ADB `CNXN` handshake.
  - **`cmd_id 0x60..0x63` & `0x65` (`⚠️` scoped):** Full `0x60..0x65` scan behavior was verified in OpenDJI on `1400/32055`; on `1600/38460`, direct invocation of `0x64` alone was sufficient and tested live.
- **Windows host driver note (`✅` hardware-verified):** Tools using a **WinUSB** backend (`toolya`) cannot claim `MI_04` when `libusb-win32` (`libusb0.sys`, used by `DJIService.exe`) is bound to `MI_04` — they silently transmit 0 DUML bytes. Switching `MI_04` to `WinUSB` restores DUML transmission; switching back to `libusb-win32` restores DJI Assistant 2 access.
- **`su` binary note (`✅` hardware-verified):** Interactive `su -c` is not invocable from shell on `38460`; `adbd` already spawns shells directly as `uid=0` in `u:r:su:s0`.

---

## 3. SELinux & Block Access Boundaries (`01.00.1600` / `38460`, `✅` Hardware)

Consistent with OpenDJI's N3/G3 `1400` SELinux model ([`selinux-and-injection.md`](selinux-and-injection.md)):
- **Enforcing mode at boot:** `getenforce` returns `Enforcing`; `/system` is mounted `ro` through `/dev/block/dm-0` (`dm-verity`, `restart_on_corruption`) — **never write `/system`**.
- **`/vendor` is NOT `dm-verity` protected:** `/vendor` mounts directly from `mmcblk0p16` (active slot `vendor` / `vendor_2`).
- **`u:r:su:s0` VFS vs. raw block boundary (`✅` verified during baseline backup):**
  - Over VFS (`tar`), `u:r:su:s0` hits `Permission denied` on 69 paths (`29` in `/system` including `etc/selinux/*`, `bin/adbd`, `xbin/su`; `12` in `/data`; `6+` in `/blackbox`; `5` in `/cache`; `2` in `/blackbox/upgrade`), plus `/` and `/mnt/media_rw/emulated`.
  - Over raw block devices (`/dev/block/by-name/*` and `/dev/block/mmcblk0boot{0,1}`), `u:r:su:s0` has **full read access** across all 26 eMMC partitions (`7,826,550,784 B` = `7.29 GiB`, 0 read errors).

---

## 4. Partition Layout (`e3t_zv902` eMMC — 26 Partitions, `✅` Hardware-Verified)

Matches the N3/G3 A/B GPT structure in [`bootchain-ab-and-recovery.md`](bootchain-ab-and-recovery.md) with verified exact sizes and encryption boundaries on `01.00.1600` (`38460`):

| Partition(s) | Exact Size (B) | Human Size | Format / Magic | Encryption / Notes |
|---|---:|---:|---|---|
| `mmcblk0boot0`, `mmcblk0boot1` | 4,194,304 each | 4 MiB × 2 | Bootloader (`60 00 00 00...`) | Hardware eMMC boot partitions outside GPT (LK + TOS; **high brick risk**) |
| `gpt` | 16,777,216 | 16 MiB | `GPT` | Partition table backup |
| `env` | 16,777,216 | 16 MiB | `UNR0` | Dual-copy A/B slot KV state |
| `panic`, `meta_raw` | 16,777,216 each | 16 MiB × 2 | Zeroed / raw | Crash/metadata partitions |
| `factory`, `cali` | 16,777,216 each | 16 MiB × 2 | `ext4` (plaintext) | `/factory_data`, `/cali` (incl. `/cali/sdr/nvram/`) |
| `factory_raw` | 16,777,216 | 16 MiB | `UNR0` | Raw factory KV |
| `cali_raw1`, `cali_raw2` | 8,388,608 each | 8 MiB × 2 | `UNR0` | Raw calibration KV |
| `scp`, `scp_2` | 16,777,216 each | 16 MiB × 2 | `IM*H` v2 | **Encrypted** (`PRAK` + `TBIE`, `enc=4`) |
| `tos`, `tos_2` | 16,777,216 each | 16 MiB × 2 | `IM*H` v2 | **Encrypted** (`PRAK` + `TBIE`, `enc=4`) |
| `normal`, `normal_2` | 33,554,432 each | 32 MiB × 2 | `IM*H` v2 | **Encrypted** (`PRAK` + `TBIE`, `enc=4`; holds `KERN`/`LDTB`/`LRFS` rootfs `/`) |
| `system`, `system_2` | 654,311,424 each | 624 MiB × 2 | `ext4` (plaintext) | Active slot mounted `ro` via `dm-0` (`dm-verity`) |
| `vendor`, `vendor_2` | 150,994,944 each | 144 MiB × 2 | `ext4` (plaintext) | Mounted directly (no `dm-verity`) |
| `media` | 146,780,160 | ~140 MiB | `EXFAT` (plaintext) | Internal storage (`/mnt/media_rw/emulated`) |
| `cache` | 352,321,536 | 336 MiB | `ext4` (plaintext) | `/cache` |
| `userdata` | 536,870,912 | 512 MiB | `ext4` (plaintext) | `/data` |
| `upgrade` | 641,728,512 | 612 MiB | `ext4` (plaintext) | `/blackbox/upgrade` |
| `blackbox` | 4,261,412,864 | ~3.97 GiB | `ext4` (plaintext) | `/blackbox` (persistent writable storage) |

> **Total:** 26 partitions (`7,826,550,784 B` = `7.29 GiB`), excluding `mmcblk0rpmb` (never touch) and external microSD (`mmcblk1*`). Only `normal*`, `scp*`, and `tos*` are encrypted on eMMC.

---

## 5. Concrete Deltas: `01.00.1600` (`38460`) vs. `01.00.1400` (`32055`)

| Area | `01.00.1400` (Build `32055`) | `01.00.1600` (Build `38460`) | Status |
|---|---|---|---|
| **OTA `2805` container** | Plaintext Android `BLOCK` OTA ZIP (`281,614,784 B`) | **`UFIE`-encrypted** `IM*H` v2 (`288,007,328 B`; offline unpack blocked; on-device `system_2`/`vendor_2` remain plaintext ext4) | ✅ |
| **Downgrade / antirollback** | `antirollback="0"`, `enforce="0"` | Unchanged (`antirollback="0"`, `enforce="0"`; downgrade via DJI Assistant 2 still allowed) | ✅ |
| **Session ADB root (`07/64`)** | Confirmed (`07/60..65` → `u:r:su:s0`) | **`07/64` still works** (`acm,adb` → `uid=0`, `u:r:su:s0`) | ✅ |
| **`dji_blackbox`** | `619,488 B`; has `bb_misc_path_char_whitelist_check` (`19/31` closed) | `619,496 B` (+8 B); retains `bb_misc_path_char_whitelist_check` | ✅ static |
| **`dji_glasses`** | `337,984 B` | `338,096 B` (+112 B) | ✅ static |
| **`dji_sys`** | `1,718,432 B` | `1,718,464 B` (+32 B) | ✅ static |
| **`dji_sdrs_agent`** | `419,240 B` | `421,920 B` (+2,680 B) | ✅ static |
| **`sys_perf_monitor`** | `69,088 B` | `69,088 B` (unchanged size) | ✅ static |
| **`libduml_frwk.so` / `libeagle_md_up.so`** | `2,512,592 B` / `68,184 B` | `2,512,592 B` / `68,184 B` (identical sizes; `ro.boot.json` + `self_lib` present) | ✅ static |
| **`/system/etc/dji.json`** | `213,535 B` | `218,114 B` (+4,579 B, 2,761 lines) | ✅ static |
| **Software reboot commands** | — | **Vetoed in shell:** `adb reboot` returns `reboot,adb failed`, shell `reboot` prints `Success` without rebooting, and `setprop sys.powerctl reboot` returns `failed to set property`. Physical power-cycle (or DUML `0x00/0x0B` reboot) is required. | ✅ hardware |
| **Sparrow2 root firmware images** | `ap.img` `317,344 B`, `l1c.img` `644,736 B`, `cp.img` `509,312 B`, `dsp.img` `255,648 B`, `scp.img` `46,816 B`, `bootarea.img` `131,072 B` | **Identical sizes** at `/vendor/modem_firmware/sparrow2/` root (note: Sparrow2 AP/L1C RAM hook symbols not yet re-verified live on `38460` ⚠️) | ✅ static / ⚠️ live |
| **USB gadget `init.e3t.usb.rc`** | Supports `rndis,mass_storage,bulk,acm` and `acm,adb` | Also defines `rndis,mass_storage,bulk,acm,adb` (stock + ADB simultaneously) and `uvc`/`uvc,adb` (`PID 0x0021`) | ✅ static |
