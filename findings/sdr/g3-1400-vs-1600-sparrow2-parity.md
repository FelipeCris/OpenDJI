# Goggles 3 (`ZV902`) Sparrow2 Plaintext Parity: `01.00.1400` (`32055`) vs `01.00.1600` (`38460`)

Reconstructs the stock `/vendor` ext4 partition from official `01.00.1300` (`29020`) and `01.00.1400` (`32055`) OTA packages and compares every `/vendor/modem_firmware/sparrow2/` image byte-for-byte against retail Goggles 3 `01.00.1600` (`38460`).

**Status:** ✅ static OTA + retail baseline verified (`IM*H` v2 `payload_sha256 @0xA0` and `stored_checksum @0x6C` 100% validated) · ⚠️ live LK `tbb` offset (`0x6110bcc9`) in `1600`'s recompiled `bootarea.img` pending hardware test.

---

## 1. Executive Verdict

1. **`✅` Exact plaintext binary parity (`01.00.1400` ≡ `01.00.1600`) across 8 Sparrow2 profiles (`40/40` `IM*H` v2 images + `40/40` `SDRH` `.bin` files):**
   - Across `za530_pro`, `za530_lite`, `wa521`, `wa520`, `wa020`, `wa140`, `wa233`, and `wm1695`, a header diff of `[0x00..header_size]` proves **0 bytes changed** outside the three `TBIE` re-encryption fields (`wrapped_key @0x30..0x3F`, `stored_checksum @0x6C..0x6F`, `payload_sha256 @0xA0..0xBF`, plus RSA signature and ciphertext).
   - `module_ver` (`@0x64`), `date_bcd` (`@0x68`), **`plain_checksum` (`@0x98`)**, `chunk_count`, and every chunk entry (`logical_len @0xC8+`, load address) are **100% identical** between `1400` and `1600`.
   - All 40 companion `.bin` files (`cp_nvram.bin`, `ipc.bin`, `pwr.bin`, `rf_nvram.bin`, `share_info.bin`) have **identical SHA-256** between `1400` and `1600`.
   - **Impact for OpenDJI:** The `-DTARGET_G3_1400` AP hook (`sdr/s2_ap_hook.c`) and Band 4 L1C patch table (`sdr/s2_ap_bringup.py`) target the **exact same underlying `za530_pro` AP (`0xbc2e9631`) and L1C (`0x4e891ef0`) binaries** on both G3 `01.00.1400` and `01.00.1600`.
2. **`✅` `IM*H` v2 `plain_checksum` (`@0x98`) beats full-file SHA-256 for cross-build verification:**
   - Because each DJI vendor build re-encrypts `TBIE` images with a fresh random 16-byte `wrapped_key`, full-file SHA-256 changes between `1400` and `1600` even when plaintext code is byte-identical.
   - Checking `plain_checksum` (`@0x98`, little-endian `uint32`) uniquely identifies the underlying plaintext across builds **and** distinguishes `za530_pro` (`ap=0xbc2e9631`, `l1c=0x4e891ef0`) from identical-size `za530_lite` (`ap=0xc529992d`, `l1c=0x47831be8`) before touching `gpio0`.
3. **`✅` `bootarea.img` IS recompiled on every build (`1300` → `1400` → `1600`):**
   - `bootarea.img` (`131,072 B`) consists of an identical 1,024-byte raw prefix (`[0x000..0x3FF]`, `sha256 = eb6e573e15f1d0e6...`), an `IM*H` v2 container at `@0x400` (`87,872 B`, `module_id = "bootloader"`, `TBLD`, chunks `BLLK: 87,088 B + BLFA: 128 B`), and zero padding.
   - `date_bcd` tracks `ro.vendor.build.date` and `plain_checksum` changes every build: `1300` (`2026-03-25`, `0xa9a57942`) → `1400` (`2026-06-09`, `0x60f8d0d8`) → `1600` (`2026-10-19`, `0xddaf6766`).
   - **⚠️ Caution:** Both chunk sizes stay invariant (`87,088 B` and `128 B`), consistent with a build timestamp/version string change, so LK's `tbb[ap]` bypass offset (`0x6110bcc9`) is likely unchanged — but bringup scripts should still verify the byte at `0x6110bcc9` fail-closed before patching on `1600`.
4. **`✅` Empirical proof of root-directory mutation:**
   - In the stock `01.00.1300` and `01.00.1400` OTA `vendor` images, root `/vendor/modem_firmware/sparrow2/` ships a legacy `2024-03-14` build (`ap.img = 264,032 B`, `plain_ck = 0xffaf22f1`, `l1c.img = 542,176 B`).
   - On a live G3 `01.00.1600` unit paired with O4 Pro (`pigeon_current_type = za530_pro`), root `/vendor/modem_firmware/sparrow2/` was overwritten with an exact copy (identical SHA-256, `wrapped_key`, and signature) of `za530_pro/*`. Staging explicitly from `/vendor/modem_firmware/sparrow2/<profile>/` avoids root drift.
5. **`❌` Disproven:** Different full-file SHA-256 digests on `za530_pro`/`za530_lite`/`wa521`/`wa520` between `1400` and `1600` do **not** indicate firmware code changes; they are purely per-build `TBIE` re-encryption.

---

## 2. Build-Invariant `IM*H` v2 `plain_checksum` (`@0x98`) Reference Table (`✅` Static)

All values below are verified identical in both `01.00.1400` (`32055`) and `01.00.1600` (`38460`):

| Profile | Image | Size (B) | `date_bcd` (`@0x68`) | **`plain_checksum` (`@0x98`)** | Chunks (`logical_len`) | `1300` → `1400` → `1600` |
|---|---|---:|---|---|---|---|
| **`za530_pro`** | `ap.img` | 317,344 | `2026-04-01` | **`0xbc2e9631`** | `BLLK:316716` | Changed `1300→1400`, **frozen `1400≡1600`** |
| **`za530_pro`** | `l1c.img` | 644,736 | `2026-04-01` | **`0x4e891ef0`** | `BLLK:313984 + L1C2:330104` | Changed `1300→1400`, **frozen `1400≡1600`** |
| **`za530_pro`** | `cp.img` | 509,312 | `2026-04-01` | **`0xfec70f3c`** | `BLLK:451728 + CP2:56900` | Changed `1300→1400`, **frozen `1400≡1600`** |
| **`za530_pro`** | `dsp.img` | 255,648 | `2026-04-01` | **`0x5d266451`** | `BLLK:255040` | Changed `1300→1400`, **frozen `1400≡1600`** |
| **`za530_pro`** | `scp.img` | 46,816 | `2023-03-28` | **`0x590559b3`** | `BLM0:46188` | **Frozen `1300≡1400≡1600`** |
| `za530_lite` | `ap.img` | 317,344 | `2026-04-01` | `0xc529992d` | `BLLK:316716` | Changed `1300→1400`, **frozen `1400≡1600`** |
| `za530_lite` | `l1c.img` | 644,736 | `2026-04-01` | `0x47831be8` | `BLLK:313984 + L1C2:330104` | Changed `1300→1400`, **frozen `1400≡1600`** |
| `wa521` | `ap.img` | 306,272 | `2024-10-14` | `0xada4fc24` | `BLLK:305648` | **Frozen `1300≡1400≡1600`** |
| `wa521` | `l1c.img` | 589,888 | `2024-10-14` | `0x2bdb249c` | `BLLK:321900 + L1C2:267308` | **Frozen `1300≡1400≡1600`** |
| `wa520` | `ap.img` | 265,792 | `2024-10-16` | `0x97e878ca` | `BLLK:265164` | **Frozen `1300≡1400≡1600`** |
| `wa520` | `l1c.img` | 542,304 | `2024-10-16` | `0x88dc0350` | `BLLK:319208 + L1C2:222416` | **Frozen `1300≡1400≡1600`** |
| *(root)* | `bootarea.img` (`@0x400`) | 131,072 | `03-25` / `06-09` / `10-19` | `0xa9a57942` / `0x60f8d0d8` / `0xddaf6766` | `BLLK:87088 + BLFA:128` | Recompiled every build |

### Other Profile Deltas (`1400` → `1600`)
- **`wa530/`** is the **only** pre-existing profile updated between `1400` (`2026-05-13`) and `1600` (`2026-09-07`, adding a 3rd L1C chunk `L1C3`).
- **`1600`** adds two new directories (+20 files total: `102` → `122`): `universal/` (`2026-07-29`) and `wa030/` (`2026-09-03`).
- **`01.00.1300` (`29020`) note:** `za530_pro` on `1300` was an older `2024-12-11` build (`ap.img = 326,048 B`, `plain_ck = 0x25c39273`; `l1c.img = 618,464 B`, `plain_ck = 0xbfc3b231`), so `-DTARGET_G3_1400` applies to `01.00.1400` and `01.00.1600` (and likely `1500`), **not** `01.00.1300`.

---

## 3. Reproducible Verification Command (Own Hardware, Zero Writes)

```sh
# Print IM*H v2 plain_checksum (@0x98) and date_bcd (@0x68) directly on G3 via ADB:
adb shell 'for f in /vendor/modem_firmware/sparrow2/za530_pro/ap.img \
                    /vendor/modem_firmware/sparrow2/za530_pro/l1c.img \
                    /vendor/modem_firmware/sparrow2/za530_lite/ap.img; do
  echo -n "$f: plain_ck=0x"
  dd if="$f" bs=1 skip=152 count=4 2>/dev/null | od -An -tx4 | tr -d " \n"
  echo ""
done'
```
