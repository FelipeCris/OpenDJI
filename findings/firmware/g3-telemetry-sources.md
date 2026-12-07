# Goggles 3 Telemetry Sources: Battery, Temperature & Aircraft `armed` State

Where the stock DJI Goggles 3 (`ZV902`) firmware gets goggles battery, SoC/die temperatures and the
aircraft motor-on (`armed`) flag, and the least invasive way a mod or daemon can read each one.
It also corrects two placeholders in OpenDJI's own `s2_sdr_daemon` status writer.

**Devices / firmware covered:** `ZV902` (G3) `01.00.1600` (build `38460`), parity checked against
`01.00.1400`.
**Status:** ⚠️ static RE only. No value in this document has been read on hardware yet.

---

## 1. Key Findings

1. **Goggles battery lives behind an MCU agent at DUSS host `0x1902`** (⚠️). `dji_charger`
   (`/system/bin/dji_charger`, source path `hardware/dji/service/charger_hub/...`, agent name
   `e3tm7`) polls it with DUML `cmd_set 0x0d` / `cmd_id 0x1a`, payload `00`, as configured in
   `/system/etc/battery_info.json` (`target_type 25`, `target_idx 2`, `role_in_service "diag"`).
   - Evidence: `dji_charger` fw `1600` `get_battery_info_from_agent@0x3120`, `combine_bat_info@0x23f0`.
2. **Simplest read path: the stock factory script protocol** (⚠️). `/system/bin/test_bat_info.sh`
   sends `0x0d/0x44` to `0x1902` with one sub-selector byte (`01` = battery voltage, `02` = SoC,
   `03` = battery temperature) and parses the reply as `[u8 sign][u16 LE value]`
   (`sign 00` positive, `01` negative). `test_charger_good.sh` sends `0x0d/0x27` `00` and expects
   `01` (charger OK). Both use `duss_shell msg_send`, i.e. the same `duss_event_shell` `msg_send`
   path OpenDJI already documents in [`duml-and-duss.md`](../protocol/duml-and-duss.md) §3.
3. **`/dev/fg_pm` does not expose battery data** (⚠️). `dji_charger` only issues `ioctl(fd, 0x4601)`
   (runtime-PM on) and `ioctl(fd, 0x4605)` (runtime-PM off) in `fg_rpm_on_sync@0x4ae8` /
   `fg_rpm_off_sync@0x4b04`. Do not call these from a mod.
4. **SoC temperature comes from the DJI OMC driver, not `thermal_zone`** (⚠️). `dji_sys` builds
   `"%s/temp%d"` from `dji.json` `process/dji_sys/temperature_class1/e3t_temperature_group`
   (`omc_node = /sys/bus/platform/drivers/omc-v1/f8046000.omc`, `local_chan.thm_chan = 5`) →
   `/sys/bus/platform/drivers/omc-v1/f8046000.omc/temp5`. The stock debug script
   `temperature_get_soc.sh` reads `temp0..temp4` of the same node and prints `value / 1000` (m°C).
   No `/system/lib64` library and no `/system/bin/dji_*` service references
   `/sys/class/thermal/thermal_zone*`. The generic thermal framework is built into the kernel tree
   (the `kdump` image `/system/bin/Image_k2`, Linux `5.4.123-rt59`, contains `thermal_zone%d`), so a
   `thermal_zone0` may exist, but which sensor it reports is unknown.
5. **Aircraft `armed` = DUML push `0x03/0x43` (FC OSD), payload byte `0x20` bit 3** (⚠️).
   In `libapp_util.so` (loaded by `dji_glasses`), `FlyCtrlCmd` is constructed with cmd_set `3`
   (`0x105c00`) and its `handleCmdReq@0x1f3920` jump table routes `cmd_id 0x43` to
   `FlyCtrlManager::handlePushOsdData@0x1c2a00`, which copies up to `0x52` payload bytes to
   `this+0x51`. `FlyCtrlManager::getMoterStatus()@0x1cb704` (sic) returns bit 3 of the `u32` at
   `this+0x71`, i.e. payload offset `0x20` bit 3; the same bit drives `fcMotorStateChanged`,
   `UavSysmodeManager::updateMotorState` and the "motor motorup/motoroff" log lines.
   `getGroundOrSkyState()@0x1c5c04` returns bits 1–2 of the same word.
6. **In-process getters exist for mods loaded into `dji_glasses`** (⚠️):
   `FlyCtrlManager::getInstance()` + `getMoterStatus()` (armed),
   `BatteryManager::getInstance()` + `getGLSBatteryPercent()@0xe0560` (goggles SoC). Note that
   `getGLSBatteryPercent()` returns **100** when its "valid" byte (`this+41`) is 0, so a mod must not
   treat 100 as a real reading without another check.
7. **Corrections to OpenDJI's `sdr/s2_sdr_daemon.c`** (⚠️): `write_analog_status()` always writes
   `armed=0`, and `read_soc_temp_c()` reads `/sys/class/thermal/thermal_zone0/temp` and falls back to
   a constant `42` °C. The `analog-menu` armed interlock is therefore never engaged by real flight
   state today, and the temperature is either an unverified zone or the placeholder. Items 4–6 give
   the stock sources to replace both once they are verified live. (No code is changed in this PR.)
8. **Parity** (⚠️): `dji_charger`, `battery_info.json`, `test_bat_info.sh` and
   `temperature_get_soc.sh` are byte-identical in `1400` and `1600`; the `1400` `dji.json` has the
   same `omc_node`/`thm_chan`; `libapp_util.so` differs but `getMoterStatus` (`@0x1c3030` in `1400`)
   still reads bit 3 of `this+113`.

## 2. Method

- Static: Ghidra 12.1.4 headless (decompile by exact name; `dji_charger` names come from its
  `.gnu_debugdata` MiniDebugInfo), NDK r25c `llvm-objdump` for jump tables and short getters, and
  `python -I` for JSON/relocation parsing.
- Stock files (fw `1600`, SHA-256 prefix): `dji_charger` `98afd7eee3fdaa0c`, `dji_sys`
  `81724ff8071aecc1`, `libapp_util.so` `afe182d6ce84a9dc`, `test_bat_info.sh` `a196b9bfe7e29fc7`,
  `test_charger_good.sh` `4b955486af3be25f`, `temperature_get_soc.sh` `0e91ba947a3a707d`,
  `battery_info.json` `6076569f6917ee4b`. fw `1400`: `dji_sys` `4afedc830cd4d557`,
  `libapp_util.so` `1b867a23d27d6a61`.

## 3. Details

### 3.1 Battery reply (`0x0d/0x1a` from host `0x1902`, 43 bytes)

Field names come from `dji_charger` log format strings (`real_soc`, `full_capacity`,
`batery_circle_time`, `current`, `temperature`, `bat_in_pos`, `authen_state`, `cur_vol`, …).

| Offset | Type | Meaning |
|---|---|---|
| `0x00` | u8 | state of charge, % (`real_soc`) |
| `0x01` | u16 | battery voltage, mV (`cur_vol`; `< 3200` raises the low-voltage warning bits) |
| `0x05` | u16 | full capacity |
| `0x08` | u16 | cycle count |
| `0x0e` | s16 | current |
| `0x20` | s16 | temperature (unit not confirmed) |
| `0x27` | u8 | battery present |
| `0x28` | u8 | authentication state |
| `0x2a` | u8 | flags: bits 0–1 charge state, bit 2/3 power-off reasons, bit 5 shutdown request, bit 6 power-good |

Offsets `0x03`, `0x07`, `0x0a`, `0x1c`, `0x1e`, `0x22`–`0x26`, `0x29` are copied but unnamed.

### 3.2 Temperature configuration (`/system/etc/dji.json`)

Thresholds are in 0.1 °C. `e3t_temperature_group` (local, OMC `temp5`): fan 35 % from 30.0 °C,
60 % from 50.0 °C, 80 % from 75.0 °C, 100 % from 95.0 °C, warning from 100.0 °C, exception from
110.0 °C. Other groups feed the same `power_control` master: `panel_temperature_group` (host 28),
`s2_temperature_group` (host 14, the Sparrow2 die), `rf_temperature_group`. `dji_sys` also reads
`/sys/bus/platform/drivers/omc-v1/f6409000.omc` and `f8153000.omc/voltage6|voltage8`.

### 3.3 Recommended read paths

| Value | Out of process (daemon) | In `dji_glasses` (mod) |
|---|---|---|
| Goggles SoC / voltage / battery temp | `duss_event_shell` `msg_send host_id=0x1902 cmd_set=0x0d cmd_id=0x44 data=02` (`01`, `03`) | `BatteryManager::getGLSBatteryPercent()` (ignore `100` unless valid) |
| SoC temperature | `read()` `/sys/bus/platform/drivers/omc-v1/f8046000.omc/temp5` (m°C, read-only) | same |
| Aircraft armed | subscribe to `0x03/0x43` pushes; bit 3 of payload byte `0x20` | `FlyCtrlManager::getMoterStatus()` |

### 3.4 Safety notes

- Never write the OMC `start` attribute (the debug script toggles it); `dji_sys` already runs the
  sensor, and stopping it could blind fan control.
- Panel temperatures (`test_panel_temp.sh`: i2c-0/i2c-9 `@0x4c`, register `0xbf02`) need two page
  **writes** to the panel controller first. That is not a passive read; avoid it.
- `test_temp_change.sh` injects fake temperatures into `power_control` (`00/44`, subcmd `06`). Never
  use it on a unit in service.

## 4. Disproven / Dead Ends (`❌`)

| Attempt | Scope (device, firmware, method, date) | Why it failed |
|---|---|---|
| Battery via `/sys/class/power_supply` | G3 `1600`, string scan of `/system/bin`, `/system/lib64`, 2026-12-07 | Only the generic `libengpc_adapt.so` mentions `power_supply/battery/stop_charge`; the G3 battery is MCU-side (`0x1902`) |
| Battery via `/dev/fg_pm` | G3 `1600`, Ghidra of `dji_charger`, 2026-12-07 | Only runtime-PM ioctls `0x4601`/`0x4605`, no data read |
| Locate the `0x03/0x43` registration through relocations | G3 `1600`, `llvm-readelf -r`, 2026-12-07 | Handler is called from a `switch` jump table in `FlyCtrlCmd::handleCmdReq`, not a descriptor table; decoded the table instead |

## 5. Pending Hardware Checks

1. `cat /sys/bus/platform/drivers/omc-v1/f8046000.omc/temp5` and `ls /sys/class/thermal/` (read-only),
   and compare with the temperature shown by the stock UI.
2. `duss_event_shell msg_send host_id=0x1902 cmd_set=0x0d cmd_id=0x44 data=02` and `data=01` from a
   rooted session; compare SoC/voltage with the stock battery indicator.
3. With an aircraft bound and props **removed**, log `0x03/0x43` payload byte `0x20` while arming and
   disarming, to confirm bit 3 before wiring it into the `analog-menu` interlock.
