# Firmware-Native Boot-Persistent Library Loading via `ro.boot.json` & `self_lib`

Documents a **stock DJI firmware configuration mechanism** in `/system/lib64/libduml_frwk.so` that allows `dji_glasses` (running in its stock `u:r:dji_services:s0` SELinux domain) to `dlopen` a user-supplied shared library from `/vendor/lib64/` automatically at every boot — without modifying `dm-verity`-protected `/system`, without `init.rc` overrides, and without `LD_PRELOAD` from `/data`.

**Resolves OpenDJI's open item:** In [`selinux-and-injection.md`](selinux-and-injection.md) §3, boot-persistent `LD_PRELOAD` via `boot-adb.sh` was marked **❌ disproven** (2026-12-02) because `dji_services` cannot map executables from `/data`, while restarting `dji_glasses` under `su:s0` breaks DCS/UI messaging. Using the firmware's native `ro.boot.json` + `self_lib` mechanism keeps `dji_glasses` launched directly by `init` (`service dji_glasses /system/bin/dji_glasses -g -f`) inside `u:r:dji_services:s0` with full stock DCS/UI connectivity and full reboot persistence.

**Status:** ✅ hardware-verified across cold reboots on two retail Goggles 3 (`e3t_zv902`, fw `01.00.1600` / build `38460`) · ✅ static confirmation in `libduml_frwk.so` on `01.00.1400` and `01.00.1600` · ⚠️ not yet live-verified on Goggles 3 `01.00.1400` or Goggles N3 (`ZV300`).

---

## 1. Stock Firmware Mechanism (`✅` Static + Hardware-Verified)

No custom `init` script or `/vendor/etc/init/` directory is involved (in fact, `/vendor/etc/init/` does not exist on stock Goggles 3). The loader hook is built directly into stock **`/system/lib64/libduml_frwk.so`** (`2,512,592 B`, linked by `dji_glasses` and other DJI daemons):

1. **JSON config path override (`ro.boot.json`):**
   - During DUML framework initialization, `libduml_frwk.so` reads the Android system property **`ro.boot.json`** (string references `@0x203ae3` / `@0x203af4`: `"ro.boot.json"`, `"Got ro.boot.json as %s."`).
   - When `ro.boot.json` is unset (stock default), the framework loads `/system/etc/dji.json`.
   - When `ro.boot.json` is set in **`/vendor/default.prop`** (evaluated early by `init` before services start; no kernel cmdline edit required), `libduml_frwk.so` reads the pointed JSON file instead.
2. **Per-service `self_lib` array (`json_parse_lib`):**
   - Inside each service's configuration object in the boot JSON, `libduml_frwk.so` checks for a `"self_lib"` JSON array (string references `@0x2042d6`..`@0x20444e`: `"self_lib"`, `"json_parse_lib"`, `"Add self_lib %s result %d"`, `"Open self lib: %s failed, reason: %s, goto next"`).
   - Stock `/system/etc/dji.json` already uses this feature natively on two media daemons:
     - `dji_media_serve` (lines 877–879): `"self_lib": [{"name": "libduml_vcodec.so"}]`
     - `dji_media_playe` (lines 901–903): `"self_lib": [{"name": "libduml_vcodec.so"}]`
   - The `dji_glasses` block in stock `/system/etc/dji.json` (lines 619–657 on `01.00.1600`) omits `"self_lib"` by default. Adding a `"self_lib"` entry pointing to an absolute path under `/vendor/lib64/` causes `dji_glasses` to `dlopen()` that shared library automatically during startup — executing its ELF `.init_array` constructors natively inside `u:r:dji_services:s0`.

```text
init reads /vendor/default.prop  ──►  ro.boot.json=/vendor/lib64/<custom>.json
    │
    ▼
init starts stock /system/bin/dji_glasses -g -f  (unchanged /system/etc/init/dji_glasses.rc)
    │  domain: u:r:dji_services:s0
    ▼
libduml_frwk.so reads ro.boot.json  ──►  parses dji_glasses.self_lib[]
    │
    ▼
dlopen("/vendor/lib64/<your_loader>.so")  ──►  runs your .init_array constructor at boot
```

---

## 2. Why This Works Under Stock Enforcing SELinux (`✅` Hardware-Verified)

Unlike `/data/local/tmp/` (`system_data_file`, which `dji_services` is forbidden from `mmap`/`execute`), `/vendor` is:
- **Writable with root (no `dm-verity`):** On `e3t_zv902`, `/system` is backed by `/dev/block/dm-0` (`dm-verity` enforcing), whereas `/vendor` mounts directly from `mmcblk0p16` (`ext4`, no verity).
- **Executable by `dji_services`:** Per [`selinux-and-injection.md`](selinux-and-injection.md) §1, `u:r:dji_services:s0` is explicitly allowed `execute` / `dlopen` on `u:object_r:vendor_file:s0` and `read` on `u:object_r:system_file:s0`.

### Required File Permissions & SELinux Labels (`✅` Critical in Enforcing Mode)

Because `dji_glasses` reads the JSON and calls `dlopen()` during early boot while SELinux is `Enforcing`, file modes and labels must match stock policy **exactly**:

| File on `/vendor` | Mode | SELinux Context (`chcon`) | Notes |
|---|---|---|---|
| `/vendor/lib64/<your_loader>.so` | `0644` | `u:object_r:vendor_file:s0` | ARM64 (`aarch64`) shared library; `dlopen`'d by `dji_glasses` in `dji_services`. |
| `/vendor/lib64/<custom_boot>.json` | `0644` | `u:object_r:system_file:s0` | Exact copy of stock `/system/etc/dji.json` with one `"self_lib"` array added inside the `"dji_glasses"` object. |
| `/vendor/default.prop` | Stock (`0644`) | **Preserve original inode & label** | Append the single line `ro.boot.json=/vendor/lib64/<custom_boot>.json` in place (`>>`), rather than replacing the inode. |

---

## 3. Clean-Room Deployment Pattern (Bring Your Own Loader `.so`)

For an OpenDJI developer deploying their own ARM64 mod loader (for example, a `libodji_loader.so` built with the bionic API 28 rules in [`../mods-and-ui/mod-framework-and-bionic.md`](../mods-and-ui/mod-framework-and-bionic.md)):

1. **Back up stock `/vendor/default.prop` first:**
   Stock `/vendor/default.prop` on `01.00.1600` (`38460`) is 10 lines (`210 B`), ending with `log.tag.stats_log=I`. Save a local copy on your host (and optionally a read-only backup on `/vendor/lib64/default.prop.stock`) before editing.
2. **Prepare `<custom_boot>.json` from the unit's own `/system/etc/dji.json`:**
   - Copy `/system/etc/dji.json` from the target firmware build (do not mix `dji.json` across firmware builds; e.g., `1400` is `213,535 B`, `1600` is `218,114 B`).
   - Inside the `"dji_glasses": { ... }` object (just before its closing `}` — line 657 on `01.00.1600`), add:
     ```json
     "self_lib": [
         {"name": "/vendor/lib64/libyour_loader.so"}
     ]
     ```
   - Validate JSON syntax strictly before pushing (malformed JSON prevents `libduml_frwk.so` from initializing stock services).
3. **Stage files onto `/vendor` safely:**
   - Remount `/vendor` read-write only for the duration of the copy (`mount -o remount,rw /vendor`). Note: if SELinux is enforcing and `u:r:su:s0` encounters `neverallow` on direct `vendor_file` writes (as documented in [`selinux-and-injection.md`](selinux-and-injection.md) §2), use OpenDJI's two-domain `/vendor` push flow or an equivalent authorized staging context.
   - Place `/vendor/lib64/libyour_loader.so` (`chmod 0644`, `chcon u:object_r:vendor_file:s0`) and `/vendor/lib64/<custom_boot>.json` (`chmod 0644`, `chcon u:object_r:system_file:s0`).
   - Append `ro.boot.json=/vendor/lib64/<custom_boot>.json` to `/vendor/default.prop` (preserving inode/context, verifying `grep ro.boot.json /vendor/default.prop`).
   - Verify checksums, `sync`, and **immediately remount read-only**: `mount -o remount,ro /vendor`.
4. **Power-cycle and verify:**
   - Reboot the goggles (physical power-cycle on `01.00.1600` / `38460`).
   - Verify `getprop ro.boot.json` returns `/vendor/lib64/<custom_boot>.json` and check `/proc/$(pidof dji_glasses)/maps` to confirm `libyour_loader.so` is mapped inside `dji_glasses` (`u:r:dji_services:s0`).

### Bionic & Stability Caveats (`✅` Important)
- **Crash guard / kill switch:** Because your `.so` loads automatically on every boot inside `dji_glasses`, include a kill-switch check (e.g., `/data/local/tmp/odji/DISABLED`) and crash counter (`flock` guard) at the top of your `.init_array` constructor so a buggy mod cannot boot-loop the UI.
- **Bionic API 28 `dlopen` constructor discipline:** Keep `.init_array` work minimal (spawn a detached worker thread or defer heavy initialization) and avoid unsafe bionic re-entrancy inside loader constructors.
- **No `dji_glasses` binary modification:** `/system/bin/dji_glasses` and `/system/etc/init/dji_glasses.rc` remain 100% untouched stock.

---

## 4. Safe-Revert Procedure & Safety Invariants (`✅` Hardware-Verified)

1. **NEVER touch `/system`:** `/system` is `dm-verity` protected (`restart_on_corruption` on `/dev/block/dm-0`). Modifying `/system` risks a non-recoverable boot failure since the goggles have no Android recovery partition.
2. **NEVER leave `/vendor` mounted `rw` across a reboot:** Always `sync` and `mount -o remount,ro /vendor` immediately after staging or reverting.
3. **Clean revert to 100% stock boot:**
   - `mount -o remount,rw /vendor`
   - Restore the backed-up stock `/vendor/default.prop` (removing the `ro.boot.json=...` line; preserving original `0644` mode and SELinux context)
   - Remove `/vendor/lib64/<custom_boot>.json` and `/vendor/lib64/libyour_loader.so`
   - `sync && mount -o remount,ro /vendor`
   - Power-cycle the goggles. `getprop ro.boot.json` will be empty again and `dji_glasses` will revert to stock `/system/etc/dji.json`.

---

## 5. Open / Scope Notes (`⚠️`)

- **N3 (`ZV300`) & G3 (`01.00.1400`) parity (`⚠️` static only):** `libduml_frwk.so` has identical size (`2,512,592 B`) on G3 `01.00.1400` and `01.00.1600`, strongly indicating identical `ro.boot.json` + `self_lib` support, and N3 shares the E3T DUML framework stack — however, live cold-boot verification has so far been performed only on **Goggles 3 `01.00.1600` (build `38460`)**.
- **Scope of `ro.boot.json`:** Because `ro.boot.json` is a global property read by `libduml_frwk.so`, any other DJI daemon that links `libduml_frwk.so` also reads the alternate JSON file. Keeping `<custom_boot>.json` byte-identical to stock `/system/etc/dji.json` except for the single `"self_lib"` addition ensures all other services behave identically to stock.
