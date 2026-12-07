# Hardware VOP Display Backend (`sdr/dji_vop_display.{h,c}`)

MIT, freestanding C11 backend that drives the stock **`/dev/dji_display` + `/dev/ion`** kernel
interfaces directly, so a standalone `su:s0` daemon (for example `s2_sdr_daemon`) can show video on a
hardware VOP plane **under** the stock GUI. Hardware scaling replaces CPU upscaling: no `LD_PRELOAD`
and no dependency on proprietary `.so` libraries. Ships with a mock-kernel host test suite and a
freestanding test CLI (`dji_vop_probe`).

**Devices / firmware covered:** `ZV902` (Goggles 3) `01.00.1600` (static RE of `libduml_hal.so`).
`01.00.1400` is expected to match (same HAL family) but was not re-checked for this document.
**Status:** ⚠️ static RE + host-verified. **Untested on hardware.** See §5.

> The full plane/ION ABI (all 51 `'D'` ioctls, pixel-format tables, SELinux analysis) is documented
> in `findings/mods-and-ui/duss-hardware-display-plane.md` (proposed in PR #6). This document is
> self-contained for the subset the backend uses, and adds the verified `DISP_GET_FEATURE` layout.

---

## 1. Key Findings

1. **`DISP_GET_FEATURE` (`0xc4204403`) response layout** (`⚠️` static, verified by disassembly).
   - Evidence: `libduml_hal.so` G3 `01.00.1600`, `ioctl_disp_get_feature` `0x77d74`. The ioctl buffer
     is on the stack at `sp+184`. Each copied field was matched to the HAL's own log format strings,
     at `.rodata` `0xaad79` (per-VOP) and `0xaae04` (per-plane).

   | Query (`+0x00` vop, `+0x10` plane) | Field offsets in the `0x420` B buffer |
   |---|---|
   | Global (`vop=4`, `plane=9`) | `+0x18` vop count (u32), `+0x1c` VOP bitmap (u32). The HAL loads both as one u64 and walks the bitmap bit by bit |
   | Per VOP (`vop=v`, `plane=9`) | `+0x18` id (u8), `+0x20` **planes** bitmap, `+0x30` **ports**, `+0x34` **workmodes**, `+0x38` **src**, `+0x3c` **caps** (`"vop[%d]: planes: 0x%x, workmodes: 0x%x, ports: 0x%x, caps: 0x%x, src: 0x%x"`). `+0x1c` is copied but never logged, so its name is unknown |
   | Per plane (`vop=v`, `plane=p`) | `+0x18` id (u8), `+0x20` **64-bit format bitmap** indexed by kernel format id (the HAL counts the set bits as "format nums"), `+0x30` **caps** (bit 6 `0x40` = HW scaler), `+0x34` **src** (`"vop[%d]-plane[%d]: format nums: %d, caps: 0x%x, src: 0x%x"`) |

2. **Read-only discovery is possible** (`⚠️` static + host). `DISP_INIT` → `GET_FEATURE` × N →
   `DISP_CLOSE` enumerates VOPs, planes, formats and scaler capability without opening a VOP or acquiring
   a plane (`dji_vop_query_features()`, `dji_vop_probe --query`).
3. **Safe co-existence rules are encoded and tested** (`⚠️` host).
   - The backend never issues `DISP_VOP_S_TIMING` (`0xc4204421`), port enable/disable
     (`0xc4204430/31`), `set_disp_win` (`0xc4204470`) or `plane_src_set` (`0xc4204464`).
   - It defaults to Z-order `0`, under `GRAPH0` (GUI, order 2) and `GRAPH1` (AR, order 1).
   - The host tests assert all of the above against a mock kernel.
4. **Teardown order** (`⚠️` host): hide the plane (blending off) → wait ~40 ms (≥ 1 frame at 25–60 Hz)
   → `OVL_RELEASE` (reclaims in-flight cookies) → `VOP_CLOSE` → unmap and free the ION buffers →
   `DISP_CLOSE`. ION memory is never freed while the plane may still be scanning it out.

## 2. Method

- Static: `llvm-objdump -d` of `ioctl_disp_get_feature` (`0x77d74..0x78170`) in stock
  `/system/lib64/libduml_hal.so` (G3 `01.00.1600`). Register-to-format-argument matching against
  `duss_log_print` calls (`0x77f8c..0x77fd0`, `0x780c0..0x780ec`). A Ghidra headless decompile by
  function name did not resolve the symbol (`Functions not found`), so the disassembly was used directly.
- Host: `sdr/test_dji_vop_display.c`, a mock `/dev/dji_display` + `/dev/ion` kernel injected through
  `dji_vop_ops_t`. It checks the **raw byte offsets** of every ioctl buffer, independently of the
  header's structs. Result: **140 checks, 0 failures** (gcc, `-Wall -Wextra`). Four deliberate code
  mutations (destination X, teardown wait, cookie, luma coefficient) each make the suite fail.
- Target build: `clang --target=aarch64-linux-gnu -ffreestanding -nostdlib -static`.
  `dji_vop_display.c` and `dji_vop_probe` link with **no undefined symbols** at `-O2`, `-O3` and `-Os`,
  with zero warnings. `dji_vop_probe` is a 38,720 B static `EXEC`.

## 3. Details

### 3.1 Ioctls used (`_IOWR('D', nr, 0x420)` = `0xc42044nn`)

| Ioctl | `nr` | Use |
|---|---:|---|
| `DISP_INIT` / `DISP_CLOSE` | `00` / `01` | Session on `/dev/dji_display` |
| `DISP_GET_FEATURE` | `03` | Read-only discovery (§1.1) |
| `DISP_VOP_INIT` / `DISP_VOP_CLOSE` | `10` / `11` | Open VOP (`+0x18` mode = 0). Never touches timing or ports |
| `DISP_VOP_GET_VSYNC` | `15` | Frame pacing |
| `OVL_ACQUIRE` / `OVL_RELEASE` | `60` / `61` | Plane ownership; RELEASE returns up to 6 cookies (`+0x18` count, `+0x20` u64[6]) |
| `OVL_PUSH_FRAME` / `OVL_POP_FRAME` | `62` / `63` | Queue an ION frame / reclaim displayed ones |
| `OVL_SET_BLENDING` | `73` | Enable, global alpha, Z-order (`+0x28`), position (`+0x30/+0x34`) |
| `OVL_SET_SCALE` | `76` | HW scaler, `type=1` FIX_OUTPUT, target `+0x24/+0x28` |

ION: legacy `ION_IOC_ALLOC/SHARE/FREE/CUSTOM`. The heap mask is `0xff04`, alignment `0x400`, and buffers
are uncached by default. `ION_CUSTOM_GET_PA` provides the physical address and size, and
`ION_CUSTOM_EXPORT_SHARE_HANDLE` provides the share handle.

### 3.2 Backend behavior

- Plane auto-selection: `VIDEO0` (4, has the HW scaler), then `OSD0..3`. The format falls back
  through NV12 → ARGB8888 → Y-only, following each plane's format bitmap. If `GET_FEATURE` is
  unavailable, the backend uses conservative defaults (`VIDEO0`, the requested format, scaler assumed).
- 4-buffer ION ring with tagged cookies (`"ODJI" << 32 | slot`). `POP_FRAME` recycles buffers; a full
  ring returns `-EAGAIN` instead of overwriting a buffer that is still in flight.
- Presets: 4:3 → `1440×1080` at x=240; 16:9 → `1920×1080`. Planes without a scaler are centered at
  native size.
- Integer-only BT.601 studio-range ARGB → NV12 (2×2 chroma average) and ARGB → Y-only conversion,
  plus a SMPTE 75 % bar generator.

### 3.3 Test CLI (`dji_vop_probe`, static, no libc)

```sh
adb push sdr/dji_vop_probe /data/local/tmp/odji/
adb shell /data/local/tmp/odji/dji_vop_probe --query            # read-only, run this first
adb shell /data/local/tmp/odji/dji_vop_probe --bars 5           # 5 s of bars, then full teardown
adb shell /data/local/tmp/odji/dji_vop_probe --bars 5 --fmt argb --aspect 169 --order 0
```

Integration into `s2_sdr_daemon` (an opt-in `--vop` output instead of `sdr-canvas.bin`) is
intentionally **not** part of this change. It should follow once `--query` and `--bars` have been
verified on hardware.

## 4. Disproven / Dead Ends (`❌`)

| Attempt | Scope | Why it failed |
|---|---|---|
| Ghidra headless `DecompileFunctions.java` by name (`FUN_00177d74`, `duss_hal_display_get_feature`) | `libduml_hal.so` G3 `1600`, 2026-12-07 | Name lookup did not match the project's symbol names; `llvm-objdump` on the exported `ioctl_disp_get_feature` was used instead |
| Running `dji_vop_probe` under emulation | Windows host, 2026-12-07 | No `qemu-aarch64` user-mode emulator available, so the CLI is build-verified only (the library logic is covered by the host suite) |

## 5. Pending Hardware Checks

Run in this order; every step is reversible by exiting the program.

1. `dji_vop_probe --query`: confirm the global, per-VOP and per-plane fields match §1.1 on live G3
   (`1400` and `1600`), including what `+0x1c` contains and whether `VIDEO0` reports `caps & 0x40`.
2. `dji_vop_probe --bars 5` with the stock GUI on screen. Confirm that:
   - `VIDEO0` can be acquired (or the fallback plane is used);
   - the bars render under the OSD at order 0;
   - the GUI is unaffected during the run and after exit.
3. Confirm `DISP_VOP_CLOSE` from an external process is reference-counted: after exit, `dji_glasses`
   must keep driving the DSI output.
4. Check chroma order (`--fmt nv12`: yellow and blue bars must not be swapped; if they are, NV21 →
   `swap_uv`) and luma range (studio vs. full).
5. Compare uncached ION (default) against cached + `PART_SYNC` for tearing and throughput at 640×240 @ 60 Hz.
