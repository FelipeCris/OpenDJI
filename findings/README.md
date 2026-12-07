# OpenDJI Findings Index

Master index of verified research on **DJI Goggles N3 (`ZV300`)** and **DJI Goggles 3 (`ZV902`)**.
Status badges: ✅ live-verified on hardware · ⚠️ static RE / host-verified / partial · ❌ disproven (scoped by date & method).

- **Quick lookups:** [`LEXICON.md`](LEXICON.md) (addresses, registers, frames, paths) · [`FINDINGS_LOG.md`](FINDINGS_LOG.md) (chronological ledger)

---

## 1. Sparrow2 SDR & Analog Reception

| Document | Summary | Status |
|---|---|---|
| [`sdr/sparrow2-architecture.md`](sdr/sparrow2-architecture.md) | Internal `2ca3:1020` C5 die, `gpio0` → BootROM `2ca3:0040` → `usbfs` `brload` → LK `18d1:d00d` (`eagle-fpga`), `/dev/ttyS1` 20-cmd console, plaintext decryption of all 6 die images (`1.77 MB`) | ✅ |
| [`sdr/rxdfe-and-iq-streaming.md`](sdr/rxdfe-and-iq-streaming.md) | Volatile AP hook (`0x00051000`, `usb0bulk10` `27.37 MB/s`), `RXDFE2/3` → `0x50020000` Ch1 DMA → `0x731d8000`, `15.36/30.72/61.44 MSPS` 2×2 MIMO I/Q, Band 4 expansion (`5470.5–5969.5 MHz`), L1C `bw_code` & `g_link_ctx`, zero-copy `CMD_IQ_STREAM_RAW` | ✅ / ⚠️ |
| [`sdr/analog-fm-cvbs-and-ui.md`](sdr/analog-fm-cvbs-and-ui.md) | `s2_sdr_daemon`, 47-ch scanner, `<100 ms` `DIGITAL ↔ ANALOG`, ODJI UI IPC bridge, freestanding NTSC/PAL FM-CVBS demodulator (`24.96 dB` PSNR @ `169 fps` host-verified), LHCP polarization note | ✅ / ⚠️ |
| [`sdr/radio-control-and-telemetry.md`](sdr/radio-control-and-telemetry.md) | `dji_sdrs_agent` (`0x8e`), `hdvt_gnd` (`0x0e`), `set 0x09` gating (`09/0d`, `09/45`, `09/2c`, `09/55`), WLM (`0xee`), `/dev/ttyS1` telemetry, `S2Whole`, GFSK `1403` RE | ✅ / ❌ |
| [`sdr/stock-sdrs-agent-profiles-and-ownership.md`](sdr/stock-sdrs-agent-profiles-and-ownership.md) | Stock `dji_sdrs_agent` `MULTI_BIN` 9-profile table (`dji.json`), `/cali/sdr/nvram/pigeon_current_type` root-overwrite behavior, deterministic S2 takeover/restore contract, and G3 `fw 01.00.1600` (`38460`) `za530_pro` digest parity | ✅ / ⚠️ / ❌ |
| [`sdr/rejected-external-routes.md`](sdr/rejected-external-routes.md) | Why external dongles/receivers (`kepyur`, RTL8812BU, OpenVRX, AVIN, paid Visor) were rejected in favor of 100% internal Sparrow2 SDR | ❌ (policy) |

## 2. Root, SELinux, Recovery & Crypto

| Document | Summary | Status |
|---|---|---|
| [`root-and-security/n3-root-and-persistence.md`](root-and-security/n3-root-and-persistence.md) | N3 `fw 0900` `dji_blackbox` `19/31` RCE → `boot-adb.sh` (`u:r:su:s0`), `sys_perf` rotation behavior, host auto-root, `fw 1000` whitelist fix | ✅ |
| [`root-and-security/g3-root-and-comparison.md`](root-and-security/g3-root-and-comparison.md) | G3 (`ZV902`, `fw 1400`) session ADB root (`07/60..65`), USB composition switch, shared C5 die, G3-only Iris6/CPLD/input hardware | ✅ |
| [`root-and-security/g3-1600-root-and-deltas.md`](root-and-security/g3-1600-root-and-deltas.md) | G3 (`ZV902`, `fw 01.00.1600` / `38460`) session ADB root (`07/64`), 26-partition eMMC layout, software-reboot veto & deltas vs `1400` | ✅ / ⚠️ |
| [`root-and-security/selinux-and-injection.md`](root-and-security/selinux-and-injection.md) | `su:s0` vs `dji_services` vs `init` boundaries, two-domain `/vendor` push, `unrd_flush` / `allowx` gating, `dcs_server` live behavior, reflective ELF64 loader | ✅ / ⚠️ |
| [`root-and-security/ro-boot-json-native-injection.md`](root-and-security/ro-boot-json-native-injection.md) | Firmware-native boot-persistent library loading via `/vendor/default.prop` (`ro.boot.json`) + `self_lib` in `libduml_frwk.so` (`dji_services` domain, `/system` untouched) | ✅ / ⚠️ |
| [`root-and-security/bootchain-ab-and-recovery.md`](root-and-security/bootchain-ab-and-recovery.md) | GPT & `mmcblk0boot0/1`, `UNR0` dual-copy KV spec, `dji_update_engine` `unrd` + `MMC_IOC_CMD` slot flip, 9-gate `safe_restore` & BootROM rescue | ✅ / ⚠️ |
| [`root-and-security/crypto-and-containers.md`](root-and-security/crypto-and-containers.md) | `IM*H` v2, `UFIE` encryption in `1100+`, `TBIE/TKIE` Sparrow2 containers, `flight_record` v14 XOR decode, `dji_ftpd` & keychain | ⚠️ |

## 3. Mods, Display & Ecosystem

| Document | Summary | Status |
|---|---|---|
| [`mods-and-ui/mod-framework-and-bionic.md`](mods-and-ui/mod-framework-and-bionic.md) | `odji-mods` loader (`flock` crash guard, `0.02` load delta), bionic API 28 `LD_PRELOAD` deadlock rule, render health signal, `aw99703-bl` powersave | ✅ |
| [`mods-and-ui/display-compositor-and-ui.md`](mods-and-ui/display-compositor-and-ui.md) | `libew_gls.so`, `dji_display` (51 `'D'` ioctls), `CompositorPriv`, `analog-menu` v0.3.0 + `sdr-view` + `input-guard`, `buzzer-mute`, 1080p60 OMX PC tunnel | ✅ / ⚠️ |
| [`mods-and-ui/ecosystem-comparison.md`](mods-and-ui/ecosystem-comparison.md) | Open tools (E420Z, toolya, natartos, tinkerglass, OpenDJI) vs Visor Companion server-delivered bundle analysis | ✅ |

## 4. Protocol & Firmware

| Document | Summary | Status |
|---|---|---|
| [`protocol/duml-and-duss.md`](protocol/duml-and-duss.md) | DUML v1 + iAP2/CAN demux, DUSS `logiid2packid`, service & `mb_route_table` map, `duss_event_shell` (`00/89`→`00/8a`), `setup_usb.sh`, AOA `0x53` | ✅ |
| [`protocol/duml-commands-reference.md`](protocol/duml-commands-reference.md) | 404 DUML commands extracted from DJI Fly 1.21.8 | ✅ |
| [`firmware/zv300-firmware-matrix.md`](firmware/zv300-firmware-matrix.md) | ZV300 `0112`–`1300` SHA-256 catalog (`antirollback=0`), 12-dimension security audit (`otacerts` testkey, `/xbin/su`), `0900→1000` diff, downgrade routes | ✅ |
| [`firmware/zv902-g3-firmware-matrix.md`](firmware/zv902-g3-firmware-matrix.md) | ZV902 (`Goggles 3`) `0900`–`1600` SHA-256 & `md5_unsign` matrix (`antirollback=0`), `UFIE` transition at `1500+`, plaintext OTA rootfs inventory (`0900`–`1400`) | ✅ |
| [`firmware/dji-assistant2-install-channel.md`](firmware/dji-assistant2-install-channel.md) | DJI Assistant 2 official update pipeline: loopback WS `:19870` AES-256-CBC key-recovery method (no keys published), `IM*H` v2 layout & USB `0x00/0x2A → 0xBC` byte-verified vs CDN | ✅ / ⚠️ |
| [`firmware/decompilation-map.md`](firmware/decompilation-map.md) | ZV300 `0900` 601-ELF inventory (`335,189` functions), subsystem map, `wlm_cfg.json` & `disp_agent` glue | ✅ |
