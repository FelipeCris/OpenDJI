# <Topic Title>

<!-- Copy to findings/<area>/<kebab-case-topic>.md, then link it from findings/README.md and
     add a dated entry to findings/FINDINGS_LOG.md. Rules: CONTRIBUTING.md §1–§3. -->

One-paragraph summary: what this is, on which devices/firmware, and why it matters for OpenDJI.

**Devices / firmware covered:** `ZV300` (N3) `01.00.0900` · `ZV902` (G3) `01.00.1400` / `01.00.1600`
**Status:** ✅ live-verified · ⚠️ static/host/partial · ❌ disproven — per claim, see below.

---

## 1. Key Findings

1. **<Claim>** (`✅` / `⚠️` / `❌`): one or two sentences.
   - Evidence: `<binary>` fw `<build>` `<function>@<offset>` · or live command + observed output.

## 2. Method

- Static: tools and versions (e.g. `llvm-objdump`, Ghidra 12), stock files analysed (path, firmware
  build, SHA-256 prefix).
- Live: device, firmware, exact commands, date.
- Host: test name and how to run it.

## 3. Details

Tables, offsets, struct layouts, protocol frames. Short annotated excerpts only. Never paste vendor
binaries or full decompiler dumps.

## 4. Disproven / Dead Ends (`❌`)

| Attempt | Scope (device, firmware, method, date) | Why it failed |
|---|---|---|

## 5. Pending Hardware Checks

1. <What still has to be verified live, and how to verify it safely (read-only first).>
