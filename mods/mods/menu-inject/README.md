# menu-inject — native ODJI row in the stock sidebar (N3 0900, G3 1400/1600)

An odji-mod (and E420Z/n3mods-compatible mod) that adds an **ODJI** row to the
stock left sidebar on the DJI Goggles N3 and Goggles 3, without an overlay,
input hooks or frame compositing.

| Target | Gate (`/system/build.prop`) | Class-table lookup | Status |
|---|---|---|---|
| N3 `01.00.0900` | `incremental=29024` | GOT `+0x6316bf0` / `+0x6319460` | patch live-logged, row not yet seen |
| G3 `01.00.1400` | `incremental=32055` + `device=e3t_zv902` | exported `__vmt_*`, verified | ⚠️ static + host only |
| G3 `01.00.1600` | `incremental=38460` + `device=e3t_zv902` | exported `__vmt_*`, verified | ⚠️ static + host only |

Any other build: the mod logs `unsupported build` and does nothing. The N3
path is behavior-identical to the original 0.1.0 code. The G3 changes live in
separate `*_g3` functions.

## How

The N3 stock sidebar is `DuThemedControlsMainMenu`; its list is an
`MxBindableAbstractMenu`. The mod patches the menu object's `Reload` (slot 55)
and `Dismiss` (slot 57), wraps the object's data source (menu object + `73*8`)
with a private vtable (`Size` slot 11, `At` slot 12), and inserts one row at
index 0 built from the first stock row template. `EwNewStringAnsi` creates the
title in the same Reload frame; the stock `Postreload` (slot 60) +
`CoreVerticalList_OnSetNoOfItems` force the list rebuild.

The object vtable pointers are read from the `libew_gls.so` GOT slots
`+0x6316bf0` (main) and `+0x6319460` (more) after the EW library is mapped;
the method slots are filled at EW init, so the patch runs from a late thread.
These are **documented facts** from the E420Z N3 app's UI-SDK/UI-INTERNALS
docs (MIT project; natartos-derived files are AGPL — no code is copied here).

### Goggles 3 (1400 / 1600)

Same slot map, verified by static RE of the stock `libew_gls.so`
([`findings/mods-and-ui/g3-menu-inject.md`](../../../findings/mods-and-ui/g3-menu-inject.md)).
On G3 the class tables are exported, so the mod resolves
`__vmt_DuThemedControlsMainMenu`, `__vmt_MxBindableMenuItemData` and
`__vmt_MxBindableMenuItemActionValue` by name, then **fails closed** unless all
resolved addresses share one load bias with the per-build table, the
library's GNU build ID matches, and the MainMenu slots 55/57/60 still hold
the stock functions. G3 runs a stricter variant:

- only the main menu class table is patched (MoreMenu is left alone);
- the template is the first row whose value is an `MxBindableMenuItemActionValue`
  (no such row → no injected row);
- exact clone sizes (152 B row, 48 B action); the row clone is the action
  slot's object;
- **no** `CoreVerticalList_OnSetNoOfItems` after Reload: the G3 menu is not a
  `CoreVerticalList`, and the stock Reload already runs Postreload.

## Safety

- **Opt-in:** `touch /data/local/tmp/odji/menu-inject-on`, then restart the UI.
- **Build-gated:** N3 fw 0900 (`ro.build.version.incremental=29024`) and G3
  fw 1400/1600 (`32055`/`38460` + `ro.product.device=e3t_zv902`), exact match.
  G3 additionally checks the `libew_gls.so` build ID, symbol addresses and
  stock slot values before writing anything.
- Only the menu's own class table (N3: object vtable; G3:
  `__vmt_DuThemedControlsMainMenu`) and the target data source are patched;
  the shared `MxBindableAbstractMenu` base table is never touched.
- No `/system`, no frame suppression, no input hooks, no partitions.
- The row action only writes `/data/local/tmp/odji/menu.cmd`; the host daemon
  `mods/host/menu_actions.py` performs the action.

## Command cycle

Each press of the ODJI row advances a cycle and appends one line to
`/data/local/tmp/odji/menu.cmd`:

```
analog -> open -> capture -> status -> close -> analog -> ...
```

| Command | Action (host daemon) |
|---|---|
| `analog` | show the ODJI Analog settings menu (`analog-on`) |
| `open` / `close` | toggle the overlay panel (`overlay-on`) |
| `capture` | take a screenshot (`capture-on`) |
| `status` | print overlay health + frame count |

`menu_actions.py` also accepts `analog-off` and `analog-toggle` if you want a
dedicated command instead of the cycle.
- Recovery: remove the flag and restart the UI, or `setprop
  dji.glasses_service 0/1` for the stock init service.

## Build

```sh
./build.sh          # NDK if present, else opendji-mods-builder image
./test_host.sh      # x86-64 host test: build gate, G3 identity checks,
                    # data-source wrapper, N3/G3 item, Reload hook
```

Outputs:

| File | Loader |
|---|---|
| `../../build/mod_menu_inject.so` | odji-mods (`odji_mod_entry`) |
| `../../build/menu_inject_n3mods.so` | E420Z `n3mods.so` (`natartos_mod_init`) |

The E420Z variant is useful as a **test path**: `n3mods.so` starts the UI in
`dji_services` (the proven domain), so the menu patch can be exercised without
solving the odji `su:s0` injection problem.

## Device paths used for the E420Z-loader test

```
/vendor/n3mods.so                 E420Z loader (35 KB, from the N3 ROOT app)
/vendor/menu_inject2.so           this mod, E420Z variant (natartos_mod_init)
/data/local/tmp/n3mods.list       /vendor/menu_inject2.so
/data/local/tmp/odji/menu-inject-on   opt-in flag
```

Recovery: remove the flag and the list entry, then `setprop
dji.glasses_service 0/1` (stock init UI). The `/vendor` files are inert while
the stock UI runs; remove them with the E420Z app's vendor write or the RCE
`rm` if desired.

## Timing fix (2026-12-03)

The `n3mods.so` loader preloads mods **before** `dji_glasses` has `dlopen`ed
`libew_gls.so`, so `EwNewStringAnsi` / `MxBindableAbstractMenu_Reload` are not
visible at `natartos_mod_init` time. The mod now defers all EW resolution to
the late thread (250 ms retry loop) and only needs `pthread_create`/`dladdr`
(libc) at init. This matches the E420Z menuinject pattern and fixes the
`set_noi=0x0` / `reload_sym=0x0` "missing EW symbols" seen in the early runs.

## On-device evidence (2026-12-03)

With `/vendor/n3mods.so` + `/vendor/menu_inject2.so` and the opt-in flag:

```
/data/local/tmp/n3mods.log:
  loaded /vendor/menu_inject2.so
  ew handle ok
  main vmt resolved
  more vmt resolved

/data/local/tmp/odji/menu-inject.log:
  set_noi=0x7351ea2680
  reload_sym=0x73520c1600
  late vtable patch done        (3 runs)
```

The UI process was alive (`dji_glasses`, PPid 1, 102 threads) after the patch.
The row's visual confirmation and the Reload-hook item creation are still
open: the sidebar must be opened while the loader UI is running, and the UI
exited after the patch in the last run (no crash log found). See
[`findings/mods-and-ui/mod-framework-and-bionic.md`](../../../findings/mods-and-ui/mod-framework-and-bionic.md).
