# DJI Assistant 2 Official Firmware Install Channel (Loopback WS `:19870`, `IM*H` v2 & USB `0x00/0x2A → 0xBC`)

Documents the end-to-end host-to-goggles official firmware update pipeline observed in **DJI Assistant 2 (Consumer Drones Series) `2.1.40.0`** targeting **DJI Goggles 3 (`ZV902`)**. Complements [`zv902-g3-firmware-matrix.md`](zv902-g3-firmware-matrix.md) and [`../protocol/duml-and-duss.md`](../protocol/duml-and-duss.md).

**Status:** ✅ USB `0x00/0x2A → 0xBC` framing and `IM*H` v2 container integrity byte-verified against live CDN/USBPcap captures · ⚠️ local WebSocket client round-trip and endpoint discovery verified statically against `app.asar` and partially live against `DJIService.exe` (full live device-handle enumeration pending).

---

## 1. End-to-End Host Architecture (`✅` Static + Live Capture)

```text
DJI Assistant 2.exe / DJIBrowser.exe (Electron, DJIApp/app.asar)
    │  Local loopback WebSocket (ws://localhost:19870/...)
    │  AES-256-CBC (IV = 16x 0x00, PKCS#7, Base64 JSON)
    ▼
DJIService.exe ──► HTTPS GET terra-2-g-a.djicdn.com (IM*H v2 .cfg.sig / .fw.sig)
    │              └─ local cache: DJIData\firm_cache\
    │  fs_usb.dll (BULK-v1 / BULK-v2) -> libusb0_dji.dll
    ▼
USB VID 0x2CA3 / PID 0x0020 (MI_04, EP 0x04 OUT / EP 0x85 IN)
    └─ Continuous DUML v1 stream -> dst 0xBC (Firmware Center)
```

- **CDN delivery:** `DJIService.exe` fetches signed `IM*H` v2 files from `terra-2-g-a.djicdn.com` (Alibaba OSS with time-limited `auth_key`, TTL `7,200 s`) using HTTP `200`/`206` (`ETag` and `Content-MD5` match the full container MD5).
- **Pass-through flashing:** `DJIService.exe` transmits each `IM*H` v2 container **verbatim** over USB — it does **not** decrypt `UFIE` payloads or strip RSA-3072 signatures on the PC. Verification and decryption occur strictly on-device.

---

## 2. Local Loopback WebSocket (`ws://localhost:19870`) (`⚠️` Static + Partial Live)

### 2.1 Transport & Endpoints (from `app.asar`: `build__ws.js`, `build__ws-v2.js`)

The Electron UI communicates with `DJIService.exe` over loopback WebSocket on port `19870` (secondary listeners observed in `app.asar`: `:19871`, `:9999`, `:19881`):

| Endpoint Path | Role | Example Commands |
|---|---|---|
| `/general` | Control channel (connection/device status, activation) | `get_connect_status`, `refresh_device_status` |
| `/controller/p4_ext/<deviceID>` | Device file/log transfer (`<deviceID>` = `activeDevice.FILE` handle) | `get_file_list`, `download_data_file` |
| `/controller/flight_record/<deviceID>` | Flight-record listing & download | `get_file_list`, `download_file_list` |
| `/export_flight_log/` | Flight log export (no `<deviceID>` suffix) | `get_file_list`, `get_log_list`, `export_log_list` |
| `/developer_mode/` | Developer mode endpoint | `login_status`, `enable_adb` |

**Message schema quirks (`✅` static `app.asar` + live probe):**
- **No automatic WS handshake message:** `onopen` enables command dispatch directly; however, sending an unrecognized command to `/general` causes `DJIService.exe` to close the socket cleanly with WebSocket status `1000`.
- **Two parameter shapes:**
  - **v2 (nested, lowercase):** `{"CMD": "<cmd>", "SEQ": "<seq>", "VALUE": {"dir": "/"}}`
  - **v1 (flat, uppercase):** `{"CMD": "<cmd>", "SEQ": "<seq>", "DIR": "/"}`
  - When a command takes no parameters, **omit `"VALUE"` completely** (sending `"VALUE": {}` is rejected).
- **Response correlation:** Replies match by `"SEQ"` and report status in `"ERROR"` (`"SUCCESS"`/`"FAILURE"`/`"TIMEOUT"` in v1; lowercase in v2).

### 2.2 Method to Recover the Local IPC AES-256-CBC Keys (No Keys Published)

Per project policy, no extracted keys or obfuscated key literals are published here. Researchers inspecting their own installed copy of `DJI Assistant 2` can reproduce the local WebSocket cipher parameters as follows (`✅` verified against `2.1.40.0`):

1. **Unpack the Electron bundle:** Extract `DJIApp/app.asar` from the local DJI Assistant 2 installation directory (standard Electron ASAR header + payload layout).
2. **Locate the cipher wrapper:** Inspect `build__utils.js` and `build__dass.js` for `aes_encryption` / `aes_decryption`. Confirm the cipher mode:
   - **Algorithm:** `AES-256-CBC` (32-byte ASCII/raw keys)
   - **IV:** 16 zero bytes (`0x00 * 16`)
   - **Padding / encoding:** `PKCS#7`, UTF-8 JSON plaintext, `Base64` WebSocket text frame
   - **Directionality:** Separate 32-byte keys are used for TX (`Client → DJIService.exe`, `secret_key_enc`) and RX (`DJIService.exe → Client`, `secret_key_dec`).
3. **Trace the obfuscated key builder:** In `build__dass.js`, locate the key-decoding helper (`genrpivate`) that decodes two obfuscated literals into `secret_key_enc` and `secret_key_dec`:
   - Split the obfuscated string on the literal delimiter `*$`.
   - Apply JavaScript-style `%XX` hex unescaping to each segment to obtain a byte array `c[0..L-1]` for segment index `i` (`0`-based).
   - Reverse the per-segment differential encoding:
     - `r[0] = (c[0] - L - (2 * i + 1)) & 0xFF`
     - `r[n] = (c[n] - r[n - 1]) & 0xFF` for `n >= 1`
   - Concatenate the decoded segments to recover each 32-byte key.
4. **Verify locally:** Confirm round-trip encrypt/decrypt with a synthetic JSON payload (`{"CMD":"get_connect_status","SEQ":"test-1"}`), then verify live against `ws://localhost:19870/general` while `DJIService.exe` is running (observed: clean connection accepted without TLS/protocol errors).

---

## 3. `IM*H` v2 Container Framing (`✅` Verified on 15 Objects)

Every module transferred during an official `ZV902` update uses the `IM*H` v2 container layout (little-endian):

| Offset | Size (B) | Field | Verified Value / Rule |
|---|---:|---|---|
| `0x00` | 4 | `magic` | `"IM*H"` (`49 4D 2A 48`) |
| `0x04` | 4 | `header_ver` | `2` |
| `0x08` | 4 | `total_size` | Exact file length (`== target_size == header_size + signature_size + payload_size`) |
| `0x0C` | 4 | `reserved` | `00 00 82 00` on `CNFG`/`2805`/`1403`; `00 00 00 00` on `2803` (`CPLD`) (meaning of `0x82` ⚠️ unknown) |
| `0x10` | 4 | `header_size` | `0xE0` (`0xC0` fixed header + `1 × 0x20` chunk table entry) |
| `0x14` | 4 | `signature_size` | `0x180` (384 B, RSA-3072 signature) |
| `0x18` | 4 | `payload_size` | Length of `[0x260, EOF)`, padded to 32-byte alignment |
| `0x1C` | 4 | `target_size` | Matches `total_size` |
| `0x20` | 4 | `flags` | `00 00 00 00` (`os`/`arch`/`compression`/`antiversion`) |
| `0x24` | 4 | `auth_alg` | `0x00000003` (plaintext) or `0x00040003` (`UFIE` encrypted) |
| `0x28` | 4 | `auth_id` | `"PRAK"` |
| `0x2C` | 4 | `enc_id` | `"\0\0\0\0"` (plaintext) or `"UFIE"` (`2805` in `1500`–`1600`) |
| `0x30` | 16 | `wrapped_key` | Non-zero in `UFIE` objects; all zeros in plaintext objects |
| `0x40` | 32 | `module_id` | NUL-padded ASCII: `"0000"`, `"2803"`, `"2805"`, `"1403"` |
| `0x60` | 4 | `module_type` | `"CNFG"`, `"CPLD"`, `"ZV90"`, `"GFSK"` |
| `0x64` | 4 | `module_ver` | 4 reversed version bytes (e.g., `11 43 00 0A` → `10.00.67.17`) |
| `0x68` | 4 | `date_bcd` | Reversed `YYYYMMDD` BCD (e.g., `19 10 26 20` → `2026-10-19`) |
| `0x6C` | 4 | `stored_checksum` | `-(sum_u32_le(header[0x6C=0] + chunk_table + payload)) mod 2^32` (15/15 ✅) |
| `0x98` | 4 | `plain_checksum` | `sum_u32_le(logical_chunk_pad4)` (13/13 plaintext objects ✅) |
| `0x9C` | 4 | `chunk_count` | `1` |
| `0xA0` | 32 | `payload_sha256` | SHA-256 of `[0x260, EOF)` (15/15 ✅) |
| `0xC0` | 32 | `chunk_entry` | `<4sIIIQ8s`: chunk ID, `rel_off = 0`, `logical_len`, `flags = 0`, `addr = 0`, `res = 0` |
| `0xE0` | 384 | `signature` | RSA-3072 signature block |
| `0x260` | var | `payload` | XML (`CNFG`), OTA ZIP (`2805` `0900`–`1400`), `UFIE` ciphertext (`2805` `1500`–`1600`), or raw `CPLD`/`GFSK` image |

---

## 4. Official USB `0x00/0x2A → 0xBC` Handshake & Byte Validation (`✅` Live-Verified)

Captured via USBPcap during live DJI Assistant 2 flashes (`01.00.0900`–`01.00.1600`) on `VID 0x2CA3 / PID 0x0020`, `MI_04` (`EP 0x04 OUT`, `EP 0x85 IN`):

### 4.1 Stream Framing Note (USBPcap)
Unlike single-frame request/response tools, `DJIService.exe` writes a **continuous DUML v1 byte stream** to `EP 0x04 OUT` split across USB bulk URBs of up to `2,048 B`. Reassemble per `(bus, device, endpoint)` before scanning for `0x55` DUML headers.

### 4.2 File Transfer Sequence (`src = 0x2A` PC → `dst = 0xBC` Firmware Center, `cmd_set = 0x00`, `cmd_id = 0x2A`)

| Step | Sub-op (`payload[0]`) | Payload Layout | Purpose & Observed Values |
|---|---|---|---|
| 1. Announce | `0x01` | `[0x01][size:u32_le][name_len:u8][name\0]` | Declares target file size and filename (e.g., `zv902_2805_v10.00.67.17_...sig`) |
| 2. Data blocks | `0x04` | `[0x04][block_idx:u32_le][data]` | Up to **980 B** payload per block (`998 B = 0x3E6` DUML frame); file offset = `block_idx * 980` |
| 3. Finalize | `0x03` | `[0x03][md5:16 B]` | Container MD5 (matches CDN `ETag` / `Content-MD5`); device replies `0xBC → 0x2A` ACK payload `0x00` |

- **Observed module upload order:** `CNFG` (`0000`) → `CPLD` (`2803`) → `ZV902_E3T` (`2805`) → `GFSK` (`1403`).
- **Auxiliary control commands observed on `0x2A ↔ 0xBC`:** `0x00/0x4F` (version/identity XML), `0x00/0x81` (64 B periodic device beacons), `0x00/0x85` and `0x00/0x42` (upgrade status/progress polling; exact field semantics ⚠️ partial).
- **Byte-for-byte CDN validation:** Sampling 14 windows across full USBPcap install captures matched **28,342 consecutive/sampled 980-byte USB OUT blocks (`27.77 MB`)** at exact `block_idx * 980` offsets against the saved `terra-2-g-a.djicdn.com` HTTP bodies with **0 byte discrepancies**, and matched `op=0x03` MD5 digests 100% against the CDN `ETag`s.
- **Device → PC export contrast (`EP 0x85 IN`, `0x5D → 0x0A`):** When DJI Assistant 2 pulls logs/exports from the goggles, `0x5D` wraps `0x00/0x2A` `op=0x04` blocks (`976 B` payload / `994 B` DUML frame) inside 24-byte `DUSS` (`0xDEAD1221` LE) containers carrying 32 frames (`31,808 B` payload + `24 B` header = `31,832 B`).
