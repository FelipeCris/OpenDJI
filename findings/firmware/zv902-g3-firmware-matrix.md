# ZV902 (`Goggles 3`) Firmware & Crypto Matrix (`01.00.0900`–`01.00.1600`)

Complements [`zv300-firmware-matrix.md`](zv300-firmware-matrix.md) (Goggles N3 / `ZV300`) with the verified release, module, and container-encryption matrix for **DJI Goggles 3 (`e3t_zv902` / `ZV902`)** across six public releases (`01.00.0900` through `01.00.1600`).

**Status:** ✅ host/CDN-verified across 15 unique `IM*H` v2 objects (116 official CDN responses captured from `DJI Assistant 2 2.1.40.0`) · ✅ hardware-verified baseline on `01.00.1600` (build `38460`).

---

## 1. Methodology (Reproducible Without Shipping Binaries)

All metadata below was collected without distributing proprietary firmware binaries:
1. Trigger official firmware queries/downloads in **DJI Assistant 2 (Consumer Drones Series) `2.1.40.0`** against DJI's official CDN (`terra-2-g-a.djicdn.com`).
2. Verify each downloaded `IM*H` v2 container offline:
   - Parse the `0xE0`-byte header (`magic = "IM*H"`, `header_ver = 2`, `signature_size = 0x180`, payload at `0x260`).
   - Validate `payload_sha256` (`@0xA0`), `stored_checksum` (`@0x6C`), `plain_checksum` (`@0x98`, plaintext objects), and manifest `md5` / `md5_unsign` against the `CNFG` (`0000`) XML payload.
3. For plaintext `2805` (`ZV902_E3T`) releases (`01.00.0900`–`01.00.1400`), strip the `0x260`-byte `IM*H` header+signature, verify ZIP CRC-32 across all 15 OTA members, decompress Brotli (`system.new.dat.br` → `system.new.dat`), and reconstruct the ext4 filesystem image via `sdat2img` (`system.transfer.list` + `system.new.dat` → `654,311,424 B` ext4 image).

---

## 2. Verified `ZV902` Release Matrix (`antirollback="0"` on All 6)

Every `CNFG` (`0000`) manifest across `01.00.0900`–`01.00.1600` is a `4,480 B` `IM*H` v2 object with a `3,847 B` plaintext XML payload declaring **`antirollback="0"`** and **`enforce="0"`**, referencing three firmware modules: `2803` (`CPLD`), `2805` (`ZV902_E3T`), and `1403` (`ZV902_GFSK`).

| Release | Build Inc. | `2805` Internal Ver. | `2805` Date | `2805` Size (B) | `2805` Container SHA-256 | `2805` `md5_unsign` | `2805` Crypto (`enc_id`) | `1403` GFSK Ver. | Status |
|---|---:|---|---|---:|---|---|---|---|---|
| `01.00.0900` | `21787` | `10.00.42.40` | `2025-07-08` | 266,410,592 | `4120b62e4caa705c7baece44ac7c5129cdf272fa3fcd5312a8daee877939f410` | `d588ac764cf9715f2f927c905923ebbc` | Plaintext ZIP (`""`) | `48.00.00.83` | ✅ |
| `01.00.1000` | `24626` | `10.00.50.34` | `2025-10-24` | 271,215,040 | `7b7ad1e6e6a998ad97c0b7f3c1b900019416e0c7e20237af90a76c0664ba1f7b` | `af90ad93b71adb4a1fa26228c1bc6246` | Plaintext ZIP (`""`) | `48.00.00.83` | ✅ |
| `01.00.1300` | `29020` | `10.00.59.40` | `2026-03-25` | 282,358,176 | `46e9690c63c1330a676899584d50805d4aa4e52bc9bb20a24ebf40e64be335d0` | `876993a56d08c0be587c156926a36273` | Plaintext ZIP (`""`) | `48.00.00.84` | ✅ |
| `01.00.1400` | `32055` | `10.00.62.24` | `2026-06-09` | 281,614,784 | `1f781be556de2bc175c2483bd956dd9275a1731c535406f296a124b639f454ba` | `65cd5ba1c430f7511297e58c1fcdd1a1` | Plaintext ZIP (`""`) | `48.00.00.84` | ✅ |
| **`01.00.1500`** | — *(UFIE)* | `10.00.62.25` | `2026-08-20` | 281,967,328 | `a3a8f9dd0f41a23e939feb68448ebb6515d3984e7f4c8b6c3f613d8239bc2561` | `7c01b1773890aa2369c524387bc83b9d` | **`UFIE` encrypted** (`0x00040003`) | `48.00.00.84` | ✅ |
| **`01.00.1600`** | `38460` | `10.00.67.17` | `2026-10-19` | 288,007,328 | `3c9efe2a01a4905453ebbd02a382253d8158b5f03b1bac294bf5130707ce841b` | `b9d01ac0627780ec2105b3985eb70d00` | **`UFIE` encrypted** (`0x00040003`) | `48.00.00.84` | ✅ |

> **Note on `md5_unsign` for `UFIE` releases:** For plaintext `2805` packages (`0900`–`1400`), `md5_unsign` matches the raw payload chunk MD5 directly (`chunk_md5`). For `UFIE`-encrypted `1500` and `1600`, `md5_unsign` is the MD5 of the *pre-encryption* payload (it does **not** match the ciphertext `chunk_md5`: `94a1b453e2204d42c9c28998d7f570e2` on `1500`, `cefde8c61f66682dfd5769f5b4fef03e` on `1600`).

---

## 3. Plaintext vs. Encrypted Module Breakdown

| Module ID | Type (`@0x60`) | Role / Handler | Version(s) | Size (B) | Container SHA-256 | Payload State | Notes |
|---|---|---|---|---:|---|---|---|
| `0000` | `CNFG` | Release manifest | `01.00.09.00`–`16.00` | 4,480 | *(varies per release)* | **Plaintext XML** (`3,847 B`) | Always plaintext; `antirollback="0"`, `enforce="0"` |
| `2803` | `CPLD` | Dual-OLED CPLD (`libstandard_md_up.so`) | `22.11.11.52` | 146,560 | `1e4fd5e7a34c0c5d1a252a2e318fb4bd7b2c882884660a6d7ed9e18ce86a6225` | **Plaintext** (`145,944 B`) | Bit-identical across all 6 releases; `reserved@0x0C = 00000000` |
| `1403` | `GFSK` | 2.4 GHz GFSK (`libstandard_md_up.so`) | `48.00.00.83` (`0900`–`1000`) | 68,160 | `92f0780eab9a037841f8ddffb32f4ae697ac35fa804fd90604e0c661dcfccfd4` | **Plaintext** (`67,524 B`) | Plaintext `IM*H` v2 (`PRAK`, `auth_alg = 0x00000003`) |
| `1403` | `GFSK` | 2.4 GHz GFSK (`libstandard_md_up.so`) | `48.00.00.84` (`1300`–`1600`) | 68,288 | `f4a0f5ff629fb57676c8d3a9e9a42a78daa9900607d291f3f0dabb0a0ec80cd5` | **Plaintext** (`67,652 B`) | Unchanged from `1300` through `1600` |
| `2805` | `ZV90` | E3T Android OTA (`libeagle_md_up.so`) | `0900`–`1400` | 266–282 MB | *(see §2)* | **Plaintext Android `BLOCK` OTA ZIP** | 15 ZIP members, 60/60 CRCs verified across the 4 releases |
| `2805` | `ZV90` | E3T Android OTA (`libeagle_md_up.so`) | `1500`–`1600` | 282–288 MB | *(see §2)* | **`UFIE` encrypted** (entropy ~7.9998) | `auth_alg = 0x00040003`, non-zero 16 B key field `@0x30` |

### `CNFG` (`0000`) Container Hashes (All `4,480 B`, `PRAK`, Plaintext XML)

| Release | Date (`@0x68`) | `CNFG` SHA-256 |
|---|---|---|
| `01.00.0900` | `2025-07-25` | `2feaefd78baf9f6f0647edb57bdce35b58ad1a05c17f55614ddc96ed71d43bfe` |
| `01.00.1000` | `2025-10-29` | `7165c8c73ef956b307afc53a8171e7228b1a2dd010412f2f17ded2f493713325` |
| `01.00.1300` | `2026-03-26` | `71764cb4cb58d53550ee1f9ce8965c3f79897531e9f3fcb4fa52dd18a65e66b8` |
| `01.00.1400` | `2026-06-17` | `8a23223ff1a15a9c4f5358c470cabc0e0ca2225a9e3faa0d6da429ad6a48c1ae` |
| `01.00.1500` | `2026-08-31` | `9640e62969d7fbb39a49fee242048a29c9e1d8da28a7168bf8551080edbd2683` |
| `01.00.1600` | `2026-10-19` | `52a4e4c842aa0ad896a5a7216de493d8bd1f1316713056a606eb1224d255175d` |

---

## 4. Plaintext OTA Structure (`0900`–`1400`) & Cross-Version Comparison

All four plaintext `2805` releases unpack cleanly to an Android `BLOCK` OTA ZIP containing 15 members:
- `system.new.dat.br` (~220 MB compressed → `559.9`–`574.9 MB` `.new.dat` → `654,311,424 B` ext4 after `sdat2img`)
- `vendor.new.dat.br` (~30 MB compressed)
- `META-INF/com/google/android/{update-binary,updater-script}` (ARM64 updater)
- Nested `IM*H` v2 boot images (`normal.img`, `scp.img`, `tos.img`) — themselves encrypted with `PRAK` + `TBIE` (`enc=4`), matching the on-device eMMC partitions.

### Reconstructed `/system` Inventory Deltas (`0900`–`1400`, ✅ Static)

| Release | `system.new.dat` (B) | Reconstructed ext4 (B) | File Entries | `lib64/libeagle_md_up.so` | `bin/dji_sys` (B) | Notable Init/Script Changes |
|---|---:|---:|---:|---|---:|---|
| `01.00.0900` | 559,882,240 | 654,311,424 | 2,029 | `68,184 B` (`ADBEDA97...146FA139`) | 1,718,464 | Baseline (`start_dji_system.sh` `1,157 B`) |
| `01.00.1000` | 562,884,608 | 654,311,424 | 2,029 | Identical SHA-256 | 1,718,464 | Different `dji_sys` binary hash |
| `01.00.1300` | 574,668,800 | 654,311,424 | 2,032 | Identical SHA-256 | 1,718,472 | Adds `bin/start_dji_camera.sh` (`444 B`); `start_dji_system.sh` → `1,212 B` |
| `01.00.1400` | 574,877,696 | 654,311,424 | 2,032 | Identical SHA-256 | 1,718,432 | `dji_sys` −32 B vs `1300` |

> **Parallel with `ZV300` (`N3`):** `ZV902` follows the exact same encryption transition as `ZV300` (`1100+`), flipping `2805` from plaintext ZIP to `UFIE` at **`01.00.1500`** (`10.00.62.25`, `2026-08-20` — note `ZV300 01.00.1100` shares internal version `10.00.62.25`), while keeping `antirollback="0"` and `enforce="0"` across all releases. As a result, official downgrades between `01.00.0900` and `01.00.1600` via DJI Assistant 2 remain unblocked (`✅` verified across multi-version install captures).
