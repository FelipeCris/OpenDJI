# Native Sidebar Row (`menu-inject`) on Goggles 3

Static RE of the stock Embedded Wizard UI library (`libew_gls.so`) on DJI Goggles 3, done to port
the `menu-inject` mod (one native **ODJI** row in the stock left sidebar) from N3 fw `0900` to G3 fw
`01.00.1400` and `01.00.1600`. The slot numbers used on N3 hold on both G3 builds. G3 differs from
N3 in two ways: the class tables are exported symbols, and the N3 list-rebuild call would corrupt
the G3 menu object.

**Devices / firmware covered:** `ZV902` (G3) `01.00.1400` (build `32055`) / `01.00.1600` (build
`38460`). `ZV300` (N3) `0900` is out of scope: no N3 device or binary was available, so its code
path is kept behavior-identical to upstream `c140dbf` (see §6).
**Status:** ⚠️ static RE + host-tested. Nothing in this document has run on G3 hardware yet.

---

## 1. Key Findings

1. **The slot map is unchanged on G3** (⚠️): Reload is slot `55` (`+440`), Dismiss `57` (`+456`)
   and Postreload `60` (`+480`). On the data source, Size is slot `11` (`+88`) and At is `12` (`+96`).
   - Evidence: the virtual dispatchers `MxBindableAbstractMenu__Reload/__Dismiss/__Postreload` and
     `MxBindableAbstractMenuDataSource__Size/__At` are all `ldr x8,[x0]; ldr xN,[x8,#off]; br xN`.
     Addresses on 1400: `0x7998f8/0x780338/0x8ea994/0x7164f8/0x716164`. On 1600:
     `0x73d2c8/0x76d7b4/0x76d2a4/0x72df3c/0x72dba8`.
2. **The data source is at `menu + 584`** (`73*8`) (⚠️).
   - Evidence: `MxBindableAbstractMenu_Reload` (1600 `@0x76cf30`) does `ldr x8,[x19,#584]`, and
     `MxBindableAbstractMenu_OnSetDataSource` (`@0x76cd90`) does `str x20,[x19,#584]`.
3. **The G3 class tables are exported, so no GOT offsets are needed** (⚠️). `__vmt_*` symbols are
   `OBJECT GLOBAL` in `.data.rel.ro`, and the mod resolves them by name:
   `__vmt_DuThemedControlsMainMenu`, `__vmt_DuThemedControlsMoreMenu`,
   `__vmt_MxBindableMenuItemData` and `__vmt_MxBindableMenuItemActionValue`.
4. **The dynamic linker fills the class-table slots** (⚠️): the slots are `R_AARCH64_ABS64`
   relocations inside `GNU_RELRO`, so they hold their final values right after `dlopen` and
   writing them needs `mprotect`. On both builds, MainMenu and MoreMenu slot `[55]` is
   `MxBindableAbstractMenu_Reload`, `[57]` is `MxBindableAbstractMenu_Dismiss` and `[60]` is
   `MxBindableMenu_Postreload`.
5. **`CoreVerticalList_OnSetNoOfItems(menu, 0)` must not be called on G3** (❌ for G3, see §4).
   The menu class chain is `DuThemedControlsMainMenu → DuThemedControlsMenu → MxBindableMenu →
   MxBindableAbstractMenu → MxViewGroup → CoreGroup → CoreRectView → CoreView → XObject`, with no
   `CoreVerticalList` in it. The stock Reload already tail-calls Postreload (1600 `@0x76cfe4`).
6. **Row data layout** (⚠️): `MxBindableMenuItemData` is a 152-byte instance, and
   `MxBindableMenuItemActionValue` is 48 bytes. See §3.
7. **1400 and 1600 match for every function the mod depends on** (⚠️). 15 functions were compared
   after normalising disassembly, ignoring the address-dependent `adrp`/`:lo12:` immediates. All
   15 produce the same hash.

## 2. Method

- Static, NDK r25c `llvm-readelf --dyn-syms -r -l -n` and `llvm-objdump -d`. The class tables
  were dumped slot by slot, resolving each slot's relocation to its symbol. Small stdlib Python
  helpers were used locally and are not committed.
- Ghidra was not needed. Every fact comes from exported symbols, relocations and short
  disassembly listings.
- Stock files analysed:

  | File | Firmware | SHA-256 (prefix) | GNU build ID |
  |---|---|---|---|
  | `/system/lib64/libew_gls.so` | G3 `01.00.1400` (OTA `system` image) | `47f03ef4cc7ad310` | `3d91065cf9e5307d5c4bce6e5fd313ac` |
  | `/system/lib64/libew_gls.so` | G3 `01.00.1600` (unit `/system`) | `3021cebd64993711` | `54323da7526004b9e5c3d75d172539e5` |
  | `/system/lib64/libewrte_gfx_soft.11.00.so` | G3 `01.00.1600` | — | — |

  The `build.prop` next to each library reports `ro.build.version.incremental=32055` /
  `38460` and `ro.product.device=e3t_zv902`.
- Host test: `sh mods/mods/menu-inject/test_host.sh` (gcc on Linux). The same test also passes when
  built with NDK `clang --target=x86_64-linux-android28 -static` and run under WSL2.

## 3. Details

### Per-build table (link-time addresses in `libew_gls.so`)

| Symbol / field | G3 `1400` | G3 `1600` |
|---|---|---|
| `MxBindableAbstractMenu_Reload` (slot 55) | `0x8ea638` | `0x76cf30` |
| `MxBindableAbstractMenu_Dismiss` (slot 57) | `0x8eac98` | `0x76d5b4` |
| `MxBindableMenu_Postreload` (slot 60) | `0x8ec584` | `0x76eeac` |
| `__vmt_DuThemedControlsMainMenu` (568 B) | `0x69cd660` | `0x6c2d7f0` |
| `__vmt_DuThemedControlsMoreMenu` (568 B, not patched) | `0x69d72b8` | `0x6c37620` |
| `__vmt_MxBindableMenuItemData` | `0x69e1c18` | `0x6b3fd00` |
| `__vmt_MxBindableMenuItemActionValue` | `0x69e1df8` | `0x6b3fee0` |
| `NT_GNU_BUILD_ID` descriptor | `0x213228` | `0x218228` |
| first `PT_LOAD` vaddr / `GNU_RELRO` | `0x213000` / `0x6886b90+0x1b9470` | `0x218000` / `0x6b22ad0+0x1bd530` |
| `CoreVerticalList_OnSetNoOfItems` (not used on G3) | `0x7124b8` | `0x729efc` |

At runtime the mod accepts a G3 build only if all of these checks pass, and it disables itself
(and logs why) on any mismatch:

1. `ro.build.version.incremental` and `ro.product.device` match exactly. A prefix such as `320551`
   does not match.
2. All six resolved symbols share one load bias with the table.
3. The 16-byte build ID read from memory equals the table value. The mod reads it only after
   check 2 passes, so the address is known to be inside this library's first `PT_LOAD`.
4. MainMenu slots 55/57/60 still hold the stock functions. If another hook has already changed
   them, the check fails.

### EW object layout (G3, both builds)

| Object | Offset | Meaning | Evidence (1600) |
|---|---|---|---|
| class table | `+0` | magic `"CLAS"` | raw `.data.rel.ro` |
| class table | `+8` / `+16` | name / ancestor table | `EwCastObject` (`libewrte_gfx_soft.11.00.so` `@0xff28`) walks `obj->vmt`, then `vmt[+16]` |
| class table | `+32` | instance size (u32): `152` item data, `48` action value, `5584` main menu | raw |
| `MxBindableMenuItemData` | `+32` | value object (`MxBindableMenuItemActionValue` for action rows) | `CreateCopy @0x76fd6c` |
| | `+40` | copied verbatim (icon) | idem |
| | `+48` | item parameter. `AddItemFromData` passes it through `PreNewItem` (slot 61, identity in `MxBindableMenu` `@0x76d9c0`) to the provider's `NewItem`, then writes the result back | `AddItemFromData @0x76d01c` |
| | `+128` / `+136` | title / subtitle `XString` | `CreateCopy` (`EwShareString`) |
| | `+144` | row type (u32). Types `7/10/22` are cast to `MxBindableMenuItemRadioGroupValue` | `__Init @0x76fd38`, `AddItemFromData` |
| `MxBindableMenuItemActionValue` | `+32/+40` | `XSlot {object, method}` | `OnSetAction @0x770034` |
| EW slot call | — | `EwSignal(obj, method, sender)` calls `method(obj, sender)` when `obj != 0` | `libewrte_gfx_soft.11.00.so @0x13254` |

### G3 "strict" behaviour of the mod

- The mod patches the `DuThemedControlsMainMenu` class table only. MoreMenu has the same slots but
  is left alone, because both menus would share the single row clone.
- The row template is the first stock row that is a `MxBindableMenuItemData` whose value is a
  `MxBindableMenuItemActionValue`, checked with an ancestor walk. If no such row exists, no row
  is inserted.
- The mod clones exactly 152 bytes of the row and 48 bytes of the action. The N3 path clones 256
  and 64 bytes, which on G3 would read past the end of each object.
- The action slot's object is the row clone, not a bare `int`. When the EW GC marks an object it
  writes `obj+8` (`EwMarkSignals @0x12e9c`).
- Each data-source class gets its own private vtable copy, and the copy's `[+16]` ancestor points
  at the real class. This keeps `EwCastObject(ds, <real class>)` working.
- The extra row is counted only after it has been built.
- All of the above lives in separate `*_g3` functions. The N3 `0900` functions are textually
  identical to upstream `c140dbf`.

## 4. Disproven / Dead Ends (`❌`)

| Attempt | Scope (device, firmware, method, date) | Why it failed |
|---|---|---|
| Reuse the N3 post-Reload rebuild `CoreVerticalList_OnSetNoOfItems(menu, 0)` + slot 60 | G3 `1400`/`1600`, static `llvm-objdump`, 2026-12-07 | Type confusion. The menu is not a `CoreVerticalList`, so the call writes `+340`/`+64` of the menu and posts a `CoreVerticalList` signal on it. The stock Reload already runs Postreload. |
| Map the N3 GOT offsets `+0x6316bf0` / `+0x6319460` to G3 | G3, 2026-12-07 | Not needed, because G3 exports the class tables. The N3 offsets could not be re-checked because no N3 `libew_gls.so` was available. |

## 5. Pending Hardware Checks

1. Read-only first: with the opt-in flag set, start the UI and confirm that
   `/data/local/tmp/odji/menu-inject.log` shows `target G3 01.00.1x00`, `ew_bias=…` and
   `late vtable patch done`. A `disabled: EW verification failed` line means the identity check
   refused the build.
2. Open the left sidebar. Confirm that an **ODJI / Mods** row appears and that `item ready` is
   logged. If `no action-row template` is logged instead, the G3 main menu has no
   action-valued row and a different template rule is needed.
3. Press the row and confirm that one command per press lands in `/data/local/tmp/odji/menu.cmd`
   (`analog → open → capture → status → close`).
4. Open and close the menu repeatedly, and leave the UI running for several minutes to cover GC
   cycles. Check that stock rows still work and nothing crashes. This exercises the static row
   clone and the GC-mark hypothesis.
5. Confirm the kill switch: removing the flag (or the loader `DISABLED` marker) and restarting the UI
   restores the stock sidebar.

## 6. Notes for N3 maintainers (unverified, no code change)

This PR does **not** change N3 `0900` runtime behavior. We have no N3 device or N3 `libew_gls.so`,
so the following are only suspicions, carried over from the G3 analysis. They are **not**
verified on N3 and nothing was changed for them:

1. **Shared data-source vtable copy.** Upstream keeps one static `g_ds_vmt` plus one
   `g_orig_size`/`g_orig_at`. If the main and "more" menus reload with data sources of different
   classes, wrapping the second one refills the shared copy. The first data source then calls
   the second class's methods. A related edge case: `patch_ds` on a data source that is already
   wrapped would copy `wrap_size` into `g_orig_size`, so the call would recurse into itself. On
   G3 this was avoided with one vtable copy per class (`wrap_ds_g3`).
2. **Row counted before it exists.** `wrap_size` returns `+1` as soon as the data source is
   wrapped, while `wrap_at(0)` falls back to the first stock row until `prepare_item` succeeds.
   If item preparation fails, row 0 therefore appears twice. On G3 the row is counted only after
   `g_item_ready`.

Two more points are documented G3 facts that may or may not apply to N3's EW 9.30 runtime:

- On G3, `CoreVerticalList_OnSetNoOfItems(menu, 0)` is type confusion. Whether N3's sidebar
  object is a `CoreVerticalList` is unknown.
- On G3 the GC writes `obj+8` of a slot's object while marking (`&g_action_id` on N3).
