#!/usr/bin/env python3
"""
s2_ap_bringup.py — Volatile Sparrow2 AP SDR Hook Bringup (N3 & G3 MULTI_BIN aware).

Features:
  1. Safe MULTI_BIN profile selection (`--profile <name|auto|root>`) + automatic read of
     `/cali/sdr/nvram/pigeon_current_type` without breaking N3 (`e3t_zv300`) or G3 `1400`.
  2. Read-only pre-reset preflight (`--preflight-only` or automatic pre-check):
     verifies `ro.product.device`, `ro.build.version.incremental`, `dji_sdrs_agent` state,
     `/dev/.pigeon_bringup_done`, resolved stage directory, `IM*H` v2 `plain_checksum`
     (`@0x98`, invariant across per-build `TBIE` re-encryption between G3 `1400` and `1600`),
     and SHA-256 digests of `ap.img` and `l1c.img` BEFORE touching `gpio0`.
  3. Guards against the G3 `za530_lite` vs `za530_pro` identical-byte-size pitfall.
  4. Deterministic agent-stop handoff: polls `init.svc.dji_sdrs_agent == stopped` (up to 5 s)
     before pulsing `gpio0` to avoid concurrent brload/fastboot races.
  5. Offline `--selftest` unit suite verifying all resolution & preflight rules without ADB.

100% volatile RAM only — power-cycle restores 100% stock firmware; `/cali/sdr/nvram/` is
strictly read-only.
"""
from __future__ import annotations

import argparse
import posixpath
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parent

# Stock G3 (e3t_zv902) multi_type_compatibility profiles from /system/etc/dji.json
KNOWN_G3_PROFILES: tuple[str, ...] = (
    "wa520",
    "wa233",
    "wa140",
    "wm1695",
    "wa521",
    "za530_lite",
    "za530_pro",
    "wa020",
    "wa530",
)

# Build-invariant IM*H v2 plain_checksum (@0x98, u32 LE) verified identical across
# G3 fw 01.00.1400 (32055) and fw 01.00.1600 (38460) despite per-build TBIE re-encryption.
KNOWN_PLAIN_CHECKSUMS: dict[tuple[str, str], dict[str, str]] = {
    ("e3t_zv902", "za530_pro"): {
        "builds": "01.00.1400 & 01.00.1600",
        "ap.img": "bc2e9631",
        "l1c.img": "4e891ef0",
    },
    ("e3t_zv902", "za530_lite"): {
        "builds": "01.00.1400 & 01.00.1600",
        "ap.img": "c529992d",
        "l1c.img": "47831be8",
    },
    ("e3t_zv902", "wa521"): {
        "builds": "01.00.1300-01.00.1600",
        "ap.img": "ada4fc24",
        "l1c.img": "2bdb249c",
    },
    ("e3t_zv902", "wa520"): {
        "builds": "01.00.1300-01.00.1600",
        "ap.img": "97e878ca",
        "l1c.img": "88dc0350",
    },
}

# Reference full-file SHA-256 digests (per-build TBIE ciphertext; build 38460 / fw 01.00.1600)
KNOWN_PROFILE_DIGESTS: dict[tuple[str, str], dict[str, str]] = {
    ("e3t_zv902", "za530_pro"): {
        "build": "38460 (fw 01.00.1600)",
        "ap.img": "58b074006d34cfe9f5a0d86f7972df9c4f6783adee333b2c9172d6f61011cea6",
        "l1c.img": "05563b6cd1182ba8de79f97278272a103858119b9c2238e80c63940b12bc8cc6",
    },
}

PROFILES = {
    "e3t_zv300": {
        "label": "Goggles N3 (e3t_zv300, fw 01.00.0900)",
        "multi_bin": False,
        "hook_bin": ROOT / "s2_ap_hook.bin",
        "omc_check_addr": 0x88C,
        "omc_slot": 0x890,
        "expected_omc": "00028781",
        "l1c_band4_check": 0x71047E3C,
        "l1c_band4_patches": [
            (0x71047E30, 0x00000000),
            (0x71047E3C, 0x0ADF08EC),
            (0x71047E40, 0x00537924),
            (0x71047E48, 0x00000000),
            (0x7104B054, 0x00000888),
            (0x7104B058, 0x000008EC),
            (0x7104B064, 0x00000064),
            (0x7104B068, 0x000001F4),
        ],
    },
    "e3t_zv902": {
        "label": "Goggles 3 (e3t_zv902, fw 01.00.1400)",
        "multi_bin": True,
        "hook_bin": ROOT / "s2_ap_hook_g3.bin",
        "omc_check_addr": 0x894,
        "omc_slot": 0x898,
        "expected_omc": "0000a625",
        "l1c_band4_check": 0x71047084,
        "l1c_band4_patches": [
            (0x71047078, 0x00000000),
            (0x71047084, 0x0ADF08EC),
            (0x71047088, 0x00537924),
            (0x71047090, 0x00000000),
            (0x710493F4, 0x00000888),
            (0x710493F8, 0x000008EC),
            (0x71049408, 0x01F40000),
            (0x7104940C, 0x02270000),
        ],
    },
}

USB3_CTL = ROOT / "s2_usb3_ctl"

# Stage manifest: (fastboot_partition, source_kind, filename)
#   - "root":    always /vendor/modem_firmware/sparrow2/<filename>
#   - "nvram":   always /cali/sdr/nvram/<filename> (strictly read-only!)
#   - "profile": <stage_dir>/<filename> if present in profile subdir, else root fallback
STAGE_SPEC: list[tuple[str, str, str]] = [
    ("modem-pub_key",         "root",    "bootarea.img"),
    ("modem-sparrow-scp",     "profile", "scp.img"),
    ("modem-sparrow-info",    "nvram",   "share_info.bin"),
    ("modem-sparrow-amt",     "nvram",   "amt.bin"),
    ("modem-sparrow-pwr",     "profile", "pwr.bin"),
    ("modem-sparrow-cpnvram", "nvram",   "cp_nvram.bin"),
    ("modem-sparrow-rfnvram", "nvram",   "rf_nvram.bin"),
    ("modem-sparrow-ipc",     "profile", "ipc.bin"),
    ("modem-sparrow-dsp",     "profile", "dsp.img"),
    ("modem-sparrow-l1c",     "profile", "l1c.img"),
    ("modem-sparrow-cp",      "profile", "cp.img"),
    ("modem-sparrow-ap",      "profile", "ap.img"),
]

SPARROW2_ROOT = "/vendor/modem_firmware/sparrow2"
NVRAM_ROOT = "/cali/sdr/nvram"


@dataclass
class StagePlan:
    product: str
    build_inc: str
    requested_profile: str
    detected_profile: str
    effective_profile: str
    stage_dir: str
    stages: list[tuple[str, str]]
    ap_sha256: str
    l1c_sha256: str
    ap_plain_ck: str
    l1c_plain_ck: str
    root_ap_sha256: str
    root_l1c_sha256: str
    sdrs_prop: str
    sdrs_svc: str
    bringup_done: bool
    warnings: list[str]
    errors: list[str]


def parse_profile_name(raw: str) -> str:
    """Strictly validate a MULTI_BIN profile identifier (alnum + underscore only)."""
    cleaned = raw.strip().strip("\r\n\x00 ")
    if not cleaned or len(cleaned) > 32:
        return ""
    for ch in cleaned:
        if not (ch.isalnum() or ch == "_"):
            return ""
    return cleaned


def build_stage_plan(
    *,
    product: str,
    build_inc: str,
    requested_profile: str,
    detected_profile: str,
    profile_files: set[str],
    ap_sha256: str,
    l1c_sha256: str,
    root_ap_sha256: str,
    root_l1c_sha256: str,
    sdrs_prop: str,
    sdrs_svc: str,
    bringup_done: bool,
    ap_plain_ck: str = "",
    l1c_plain_ck: str = "",
) -> StagePlan:
    warnings: list[str] = []
    errors: list[str] = []

    if product not in PROFILES:
        errors.append(f"Unsupported goggles product {product!r}")
        return StagePlan(
            product=product, build_inc=build_inc, requested_profile=requested_profile,
            detected_profile=detected_profile, effective_profile="", stage_dir=SPARROW2_ROOT,
            stages=[], ap_sha256=ap_sha256, l1c_sha256=l1c_sha256,
            ap_plain_ck=ap_plain_ck, l1c_plain_ck=l1c_plain_ck,
            root_ap_sha256=root_ap_sha256, root_l1c_sha256=root_l1c_sha256,
            sdrs_prop=sdrs_prop, sdrs_svc=sdrs_svc, bringup_done=bringup_done,
            warnings=warnings, errors=errors,
        )

    is_multi = bool(PROFILES[product]["multi_bin"])
    det = parse_profile_name(detected_profile)
    req = requested_profile.strip()

    effective = ""
    if req == "root":
        effective = ""
    elif req and req != "auto":
        parsed_req = parse_profile_name(req)
        if not parsed_req:
            errors.append(f"Invalid --profile name {req!r} (only [A-Za-z0-9_] allowed)")
        elif not is_multi:
            warnings.append(f"Product {product} has no MULTI_BIN profiles; ignoring --profile {parsed_req!r} and using root")
        else:
            effective = parsed_req
            if not {"ap.img", "l1c.img"}.issubset(profile_files):
                errors.append(
                    f"Requested profile {effective!r} missing ap.img/l1c.img under {SPARROW2_ROOT}/{effective}/"
                )
    else:
        # Auto mode: use pigeon_current_type on MULTI_BIN targets (G3) when dir has ap.img & l1c.img;
        # cleanly fall back to root on N3 (e3t_zv300) or single-dir G3 builds.
        if is_multi and det:
            if {"ap.img", "l1c.img"}.issubset(profile_files):
                effective = det
            else:
                warnings.append(
                    f"pigeon_current_type={det!r} has no complete subdir under {SPARROW2_ROOT}/{det}/; falling back to root"
                )
        elif is_multi and not det:
            warnings.append("/cali/sdr/nvram/pigeon_current_type absent; staging root /vendor/modem_firmware/sparrow2")

    stage_dir = f"{SPARROW2_ROOT}/{effective}" if effective else SPARROW2_ROOT

    stages: list[tuple[str, str]] = []
    for part, kind, fname in STAGE_SPEC:
        if kind == "root":
            stages.append((part, f"{SPARROW2_ROOT}/{fname}"))
        elif kind == "nvram":
            stages.append((part, f"{NVRAM_ROOT}/{fname}"))
        else:
            if effective and fname in profile_files:
                stages.append((part, f"{stage_dir}/{fname}"))
            else:
                stages.append((part, f"{SPARROW2_ROOT}/{fname}"))

    # Preflight safety & provenance warnings
    if sdrs_prop != "1":
        warnings.append(f"dji.sdrs_agent_service={sdrs_prop!r} (expected '1' before clean takeover)")
    if sdrs_svc != "running":
        warnings.append(f"init.svc.dji_sdrs_agent={sdrs_svc!r} (expected 'running')")
    if not bringup_done:
        warnings.append("/dev/.pigeon_bringup_done absent (stock modem may not have finished boot)")

    if is_multi and effective:
        if effective not in KNOWN_G3_PROFILES:
            warnings.append(f"Profile {effective!r} is not in KNOWN_G3_PROFILES")
        if effective == "za530_lite":
            warnings.append(
                "za530_lite shares exact file sizes with za530_pro but has different SHA-256 digests; "
                "hook offsets will be fail-closed verified in LK via expected_omc"
            )
        if root_ap_sha256 and ap_sha256 and root_ap_sha256 != ap_sha256:
            warnings.append(
                f"Root ap.img ({root_ap_sha256[:12]}) differs from {effective}/ap.img ({ap_sha256[:12]}); "
                f"staging explicitly from {stage_dir}/"
            )
        if root_l1c_sha256 and l1c_sha256 and root_l1c_sha256 != l1c_sha256:
            warnings.append(
                f"Root l1c.img ({root_l1c_sha256[:12]}) differs from {effective}/l1c.img ({l1c_sha256[:12]})"
            )

        # Prefer build-invariant IM*H v2 plain_checksum (@0x98) over encrypted SHA-256
        # (TBIE re-encrypts identical plaintext with a fresh nonce on every vendor build).
        pck_ref = KNOWN_PLAIN_CHECKSUMS.get((product, effective))
        ap_ck_norm = ap_plain_ck.lower().removeprefix("0x")
        l1c_ck_norm = l1c_plain_ck.lower().removeprefix("0x")
        if pck_ref and ap_ck_norm and l1c_ck_norm:
            if ap_ck_norm != pck_ref["ap.img"] or l1c_ck_norm != pck_ref["l1c.img"]:
                warnings.append(
                    f"{effective} IM*H plain_checksum differs from verified {pck_ref['builds']} "
                    f"(got ap=0x{ap_ck_norm} l1c=0x{l1c_ck_norm}, expected ap=0x{pck_ref['ap.img']} l1c=0x{pck_ref['l1c.img']}); "
                    "LK expected_omc check remains fail-closed"
                )
        else:
            ref = KNOWN_PROFILE_DIGESTS.get((product, effective))
            if ref and ap_sha256 and l1c_sha256:
                if ap_sha256 != ref["ap.img"] or l1c_sha256 != ref["l1c.img"]:
                    warnings.append(
                        f"{effective} SHA-256 differs from reference {ref['build']} "
                        f"(ap={ap_sha256[:12]}, l1c={l1c_sha256[:12]}); LK expected_omc check remains fail-closed"
                    )

    return StagePlan(
        product=product,
        build_inc=build_inc,
        requested_profile=req or "auto",
        detected_profile=det,
        effective_profile=effective,
        stage_dir=stage_dir,
        stages=stages,
        ap_sha256=ap_sha256,
        l1c_sha256=l1c_sha256,
        ap_plain_ck=ap_plain_ck,
        l1c_plain_ck=l1c_plain_ck,
        root_ap_sha256=root_ap_sha256,
        root_l1c_sha256=root_l1c_sha256,
        sdrs_prop=sdrs_prop,
        sdrs_svc=sdrs_svc,
        bringup_done=bringup_done,
        warnings=warnings,
        errors=errors,
    )


def probe_device_preflight(s2, transport: str, product: str, requested_profile: str) -> StagePlan:
    """Strictly read-only ADB probe to build a verified StagePlan before touching gpio0."""
    req_clean = parse_profile_name(requested_profile) if requested_profile not in ("", "auto", "root") else ""
    probe_sh = f"""
echo "INC=$(getprop ro.build.version.incremental)"
echo "PROP=$(getprop dji.sdrs_agent_service)"
echo "SVC=$(getprop init.svc.dji_sdrs_agent)"
[ -e /dev/.pigeon_bringup_done ] && echo "DONE=1" || echo "DONE=0"
DET=$(tr -d '\\r\\n' < {NVRAM_ROOT}/pigeon_current_type 2>/dev/null || true)
echo "DET=$DET"
REQ="{req_clean}"
if [ "{requested_profile}" = "root" ]; then
  PROF=""
elif [ -n "$REQ" ]; then
  PROF="$REQ"
else
  PROF="$DET"
fi
echo "RAP=$(sha256sum {SPARROW2_ROOT}/ap.img 2>/dev/null | cut -d' ' -f1)"
echo "RL1C=$(sha256sum {SPARROW2_ROOT}/l1c.img 2>/dev/null | cut -d' ' -f1)"
echo "RAPCK=$(dd if={SPARROW2_ROOT}/ap.img bs=1 skip=152 count=4 2>/dev/null | od -An -tx4 2>/dev/null | tr -d ' \\n')"
echo "RL1CCK=$(dd if={SPARROW2_ROOT}/l1c.img bs=1 skip=152 count=4 2>/dev/null | od -An -tx4 2>/dev/null | tr -d ' \\n')"
if [ -n "$PROF" ] && [ -d "{SPARROW2_ROOT}/$PROF" ]; then
  FILES=$(ls -1 "{SPARROW2_ROOT}/$PROF" 2>/dev/null | tr '\\n' ' ')
  echo "PFILES=$FILES"
  echo "PAP=$(sha256sum "{SPARROW2_ROOT}/$PROF/ap.img" 2>/dev/null | cut -d' ' -f1)"
  echo "PL1C=$(sha256sum "{SPARROW2_ROOT}/$PROF/l1c.img" 2>/dev/null | cut -d' ' -f1)"
  echo "PAPCK=$(dd if="{SPARROW2_ROOT}/$PROF/ap.img" bs=1 skip=152 count=4 2>/dev/null | od -An -tx4 2>/dev/null | tr -d ' \\n')"
  echo "PL1CCK=$(dd if="{SPARROW2_ROOT}/$PROF/l1c.img" bs=1 skip=152 count=4 2>/dev/null | od -An -tx4 2>/dev/null | tr -d ' \\n')"
else
  echo "PFILES="
  echo "PAP="
  echo "PL1C="
  echo "PAPCK="
  echo "PL1CCK="
fi
"""
    raw = s2.run_adb(transport, probe_sh, timeout=12.0)
    kv: dict[str, str] = {}
    for ln in raw.splitlines():
        if "=" in ln:
            k, v = ln.split("=", 1)
            kv[k.strip()] = v.strip()
    pfiles = set(kv.get("PFILES", "").split()) if kv.get("PFILES") else set()
    ap_sha = kv.get("PAP") or kv.get("RAP", "")
    l1c_sha = kv.get("PL1C") or kv.get("RL1C", "")
    ap_ck = kv.get("PAPCK") or kv.get("RAPCK", "")
    l1c_ck = kv.get("PL1CCK") or kv.get("RL1CCK", "")
    return build_stage_plan(
        product=product,
        build_inc=kv.get("INC", ""),
        requested_profile=requested_profile,
        detected_profile=kv.get("DET", ""),
        profile_files=pfiles,
        ap_sha256=ap_sha,
        l1c_sha256=l1c_sha,
        ap_plain_ck=ap_ck,
        l1c_plain_ck=l1c_ck,
        root_ap_sha256=kv.get("RAP", ""),
        root_l1c_sha256=kv.get("RL1C", ""),
        sdrs_prop=kv.get("PROP", ""),
        sdrs_svc=kv.get("SVC", ""),
        bringup_done=kv.get("DONE") == "1",
    )


def wait_sdrs_agent_stopped(s2, transport: str, timeout: float = 5.0) -> bool:
    """Stop dji_sdrs_agent cleanly and poll init.svc.dji_sdrs_agent == stopped before gpio0 pulse."""
    s2.run_adb(transport, "setprop dji.sdrs_agent_service 0", timeout=5.0)
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        svc = s2.run_adb(transport, "getprop init.svc.dji_sdrs_agent", timeout=5.0).strip()
        if svc in ("stopped", ""):
            return True
        time.sleep(0.15)
    return False


def wait_usb_pid(s2, transport: str, pid: str, timeout: float = 12.0) -> str | None:
    t0 = time.monotonic()
    while time.monotonic() - t0 < timeout:
        out = s2.run_adb(
            transport,
            f"grep -l {pid} /sys/bus/usb/devices/*/idProduct 2>/dev/null || true",
            timeout=5.0,
        )
        if out.strip():
            return out.strip().splitlines()[0]
        time.sleep(0.25)
    return None


def run_selftest() -> int:
    # 1. N3 (e3t_zv300) — no MULTI_BIN, must resolve strictly to root without errors/warnings
    p_n3 = build_stage_plan(
        product="e3t_zv300", build_inc="0900", requested_profile="auto", detected_profile="",
        profile_files=set(), ap_sha256="1111", l1c_sha256="2222",
        root_ap_sha256="1111", root_l1c_sha256="2222",
        sdrs_prop="1", sdrs_svc="running", bringup_done=True,
    )
    assert not p_n3.errors and not p_n3.warnings, (p_n3.errors, p_n3.warnings)
    assert p_n3.stage_dir == SPARROW2_ROOT
    assert dict(p_n3.stages)["modem-sparrow-ap"] == f"{SPARROW2_ROOT}/ap.img"
    assert dict(p_n3.stages)["modem-sparrow-amt"] == f"{NVRAM_ROOT}/amt.bin"

    # 2. G3 (e3t_zv902) auto-detecting za530_pro with matching 1600 digests
    ref = KNOWN_PROFILE_DIGESTS[("e3t_zv902", "za530_pro")]
    p_g3_pro = build_stage_plan(
        product="e3t_zv902", build_inc="38460", requested_profile="auto",
        detected_profile="za530_pro\r\n",
        profile_files={"scp.img", "dsp.img", "l1c.img", "cp.img", "ap.img"},
        ap_sha256=ref["ap.img"], l1c_sha256=ref["l1c.img"],
        root_ap_sha256=ref["ap.img"], root_l1c_sha256=ref["l1c.img"],
        sdrs_prop="1", sdrs_svc="running", bringup_done=True,
    )
    assert not p_g3_pro.errors and not p_g3_pro.warnings, (p_g3_pro.errors, p_g3_pro.warnings)
    assert p_g3_pro.effective_profile == "za530_pro"
    assert dict(p_g3_pro.stages)["modem-sparrow-ap"] == f"{SPARROW2_ROOT}/za530_pro/ap.img"
    assert dict(p_g3_pro.stages)["modem-sparrow-pwr"] == f"{SPARROW2_ROOT}/pwr.bin"  # root fallback!
    assert dict(p_g3_pro.stages)["modem-pub_key"] == f"{SPARROW2_ROOT}/bootarea.img"

    # 3. G3 with --profile za530_pro overriding a root that currently holds wa521
    p_g3_ovr = build_stage_plan(
        product="e3t_zv902", build_inc="32055", requested_profile="za530_pro",
        detected_profile="wa521",
        profile_files={"scp.img", "dsp.img", "l1c.img", "cp.img", "ap.img"},
        ap_sha256=ref["ap.img"], l1c_sha256=ref["l1c.img"],
        root_ap_sha256="deadbeef0000", root_l1c_sha256="deadbeef1111",
        sdrs_prop="1", sdrs_svc="running", bringup_done=True,
    )
    assert not p_g3_ovr.errors
    assert p_g3_ovr.stage_dir == f"{SPARROW2_ROOT}/za530_pro"
    assert any("differs from za530_pro/ap.img" in w for w in p_g3_ovr.warnings)

    # 4. G3 with --profile root forces root staging (back-compat with G3 1400 without subdirs)
    p_g3_root = build_stage_plan(
        product="e3t_zv902", build_inc="32055", requested_profile="root",
        detected_profile="za530_pro",
        profile_files={"ap.img", "l1c.img"},
        ap_sha256="aaaa", l1c_sha256="bbbb",
        root_ap_sha256="aaaa", root_l1c_sha256="bbbb",
        sdrs_prop="1", sdrs_svc="running", bringup_done=True,
    )
    assert not p_g3_root.errors
    assert p_g3_root.stage_dir == SPARROW2_ROOT

    # 5. Reject path traversal in --profile
    p_bad = build_stage_plan(
        product="e3t_zv902", build_inc="38460", requested_profile="../etc",
        detected_profile="za530_pro", profile_files=set(),
        ap_sha256="", l1c_sha256="", root_ap_sha256="", root_l1c_sha256="",
        sdrs_prop="1", sdrs_svc="running", bringup_done=True,
    )
    assert p_bad.errors and "Invalid --profile" in p_bad.errors[0]

    # 6. Warn explicitly on za530_lite identical-size trap
    p_lite = build_stage_plan(
        product="e3t_zv902", build_inc="38460", requested_profile="auto",
        detected_profile="za530_lite",
        profile_files={"ap.img", "l1c.img", "cp.img", "dsp.img", "scp.img"},
        ap_sha256="499e998e", l1c_sha256="7777",
        root_ap_sha256="499e998e", root_l1c_sha256="7777",
        sdrs_prop="1", sdrs_svc="running", bringup_done=True,
    )
    assert not p_lite.errors
    assert any("za530_lite" in w for w in p_lite.warnings)

    # 7. G3 fw 01.00.1400 (32055) with different TBIE SHA-256 but matching IM*H plain_checksum passes cleanly
    p_g3_1400 = build_stage_plan(
        product="e3t_zv902", build_inc="32055", requested_profile="auto",
        detected_profile="za530_pro",
        profile_files={"scp.img", "dsp.img", "l1c.img", "cp.img", "ap.img"},
        ap_sha256="00001400aaaa", l1c_sha256="00001400bbbb",
        ap_plain_ck="bc2e9631", l1c_plain_ck="4e891ef0",
        root_ap_sha256="00001400aaaa", root_l1c_sha256="00001400bbbb",
        sdrs_prop="1", sdrs_svc="running", bringup_done=True,
    )
    assert not p_g3_1400.errors and not p_g3_1400.warnings, (p_g3_1400.errors, p_g3_1400.warnings)

    print("s2_ap_bringup.py: selftest PASS (7/7 cases)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Volatile Sparrow2 AP SDR hook bringup (N3 & G3 MULTI_BIN aware)")
    ap.add_argument("--profile", default="auto",
                    help="Sparrow2 MULTI_BIN profile: 'auto' (read pigeon_current_type), 'root', or profile name (e.g. za530_pro)")
    ap.add_argument("--transport", default=None, help="Explicit ADB transport ID")
    ap.add_argument("--preflight-only", action="store_true",
                    help="Run read-only profile + SHA-256 preflight and exit without touching gpio0")
    ap.add_argument("--selftest", action="store_true", help="Run offline unit tests (no ADB/device)")
    args = ap.parse_args()

    if args.selftest:
        return run_selftest()

    sys.path.insert(0, str(ROOT))
    import sparrow2_lk_dump as s2  # noqa: E402

    if args.transport:
        transport = args.transport
        product = s2.run_adb(transport, "getprop ro.product.device", timeout=5.0).strip()
    else:
        transport, product = s2.detect_goggles_transport()

    plan = probe_device_preflight(s2, transport, product, args.profile)
    print(f"[*] Preflight: product={plan.product} build={plan.build_inc} "
          f"pigeon_current_type={plan.detected_profile or '(none)'} -> stage_dir={plan.stage_dir}", flush=True)
    print(f"[*] Digests:   ap.img={plan.ap_sha256[:16] or '(none)'} (plain_ck=0x{plan.ap_plain_ck or 'none'}) "
          f"l1c.img={plan.l1c_sha256[:16] or '(none)'} (plain_ck=0x{plan.l1c_plain_ck or 'none'})", flush=True)
    for w in plan.warnings:
        print(f"  [WARN] {w}", flush=True)
    for e in plan.errors:
        print(f"  [ERR]  {e}", file=sys.stderr, flush=True)

    if plan.errors:
        return 1
    if args.preflight_only:
        for part, path in plan.stages:
            print(f"  stage {part:22s} <- {path}")
        return 0

    prof = PROFILES[product]
    hook_bin: Path = prof["hook_bin"]
    if not hook_bin.exists() or not USB3_CTL.exists():
        print("ERROR: Run sdr/build.sh first!", file=sys.stderr)
        return 1

    die_probe = "/data/local/tmp/die_probe"
    print(f"[*] Target {prof['label']} detected at adb transport {transport}", flush=True)

    subprocess.check_call(["adb", "-t", transport, "push", str(hook_bin), "/data/local/tmp/s2_ap_hook.bin"])
    subprocess.check_call(["adb", "-t", transport, "push", str(USB3_CTL), "/data/local/tmp/s2_usb3_ctl"])
    s2.run_adb(transport, "chmod 755 /data/local/tmp/s2_usb3_ctl", timeout=5.0)

    hook_sz = hook_bin.stat().st_size
    copy_sz = (hook_sz + 0xfff) & ~0xfff
    print(f"[*] {hook_bin.name}: {hook_sz} B -> 0x00051000 (copy 0x{copy_sz:x} B)", flush=True)

    console = None
    try:
        # Phase B deterministic quiesce: wait until init.svc.dji_sdrs_agent == stopped before pulsing gpio0
        if not wait_sdrs_agent_stopped(s2, transport, timeout=5.0):
            print("[!] Warning: init.svc.dji_sdrs_agent did not report 'stopped' within 5s", flush=True)

        lk_node = s2.boot_sparrow2_to_lk(
            transport, die_probe, f"{SPARROW2_ROOT}/bootarea.img"
        )
        console = s2.LkConsole(transport)
        time.sleep(0.3)
        console.drain(0.3)
        console.sync_prompt()
        print("[+] LK console ']' synced", flush=True)

        def lk_cmd(cmd: str, wait: float = 0.2) -> str:
            console.send_cmd(cmd)
            time.sleep(wait)
            return console.drain(0.2).decode("latin1", errors="replace").strip()

        lk_cmd("mb 0x6110bcc9 0x57")

        for part, path in plan.stages:
            out = s2.run_adb(
                transport,
                f"DIE_PROBE_ALLOW_SEND=1 {die_probe} {lk_node} fbflash {part} {path}",
                timeout=30.0,
            )
            if "OKAY" not in out:
                raise RuntimeError(f"fbflash {part} ({path}) failed: {out}")
            console.drain(0.15)
        print(f"[+] All 12 stock Sparrow2 images staged from {plan.stage_dir}", flush=True)
        console.sync_prompt()

        omc_check_addr = prof["omc_check_addr"]
        omc_slot = prof["omc_slot"]
        expected_omc = prof["expected_omc"]
        pre = lk_cmd(f"dw 0x{omc_check_addr:x} 8")
        print(f"[*] Pre-patch 0x{omc_check_addr:x}: {pre}", flush=True)
        if expected_omc not in pre.lower():
            raise RuntimeError(
                f"Unexpected word at 0x{omc_slot:x} (expected {expected_omc}, profile={plan.effective_profile or 'root'}): {pre}"
            )

        out = s2.run_adb(
            transport,
            f"DIE_PROBE_ALLOW_SEND=1 {die_probe} {lk_node} fbdownload /data/local/tmp/s2_ap_hook.bin",
            timeout=15.0,
        )
        if "OKAY" not in out:
            raise RuntimeError(f"fbdownload s2_ap_hook.bin failed: {out}")
        console.drain(0.15)
        console.sync_prompt()

        lk_cmd(f"mc 0x61128000 0x51000 0x{copy_sz:x}")
        post_hook = lk_cmd("dw 0x51000 16")
        print(f"[*] Hook @ 0x51000: {post_hook}", flush=True)

        lk_cmd(f"mw 0x{omc_slot:x} 0x00051001")

        l1c_check = prof["l1c_band4_check"]
        pre_l1c = lk_cmd(f"dw 0x{l1c_check:x} 4")
        if "0a8009eb" in pre_l1c.lower():
            for paddr, pval in prof["l1c_band4_patches"]:
                lk_cmd(f"mw 0x{paddr:x} 0x{pval:08x}", wait=0.05)
            print("[+] L1C Band 4 expanded to full 5470.5..5969.5 MHz (NF 0x08ec..0x0adf)", flush=True)
        else:
            print(f"[!] L1C 0x{l1c_check:x} mismatch (skipping band expansion): {pre_l1c}", flush=True)

        for addr in (0x6110bcca, 0x6110bccb, 0x6110bccc, 0x6110bccd, 0x6110bcce, 0x6110bcd0, 0x6110bcd1):
            lk_cmd(f"mb 0x{addr:08x} 0x06", wait=0.05)

        dsp_path = dict(plan.stages)["modem-sparrow-dsp"]
        print(f"[*] Triggering LK stock AP boot (0x6110bcd4) via fbflash modem-sparrow-dsp ({dsp_path})...", flush=True)
        out = s2.run_adb(
            transport,
            f"DIE_PROBE_ALLOW_SEND=1 {die_probe} {lk_node} fbflash modem-sparrow-dsp {dsp_path}",
            timeout=15.0,
        )
        print(f"[*] Trigger fbflash result: {out.strip()}", flush=True)

        boot_lines = console.drain(2.5).decode("latin1", errors="replace")
        console.close()
        console = None

        dev_hit = wait_usb_pid(s2, transport, "1020", 8.0)
        if not dev_hit:
            print("[!] Full AP UART log:\n" + boot_lines)
            raise RuntimeError("Sparrow2 hooked AP did not enumerate 2ca3:1020!")

        dev_dir = posixpath.dirname(dev_hit)
        spd = s2.run_adb(transport, f"cat {dev_dir}/speed 2>/dev/null || true", timeout=5.0).strip()
        print(f"[+] Hooked AP enumerated 2ca3:1020 at {dev_dir} (speed={spd} Mbps)!", flush=True)

        time.sleep(0.5)
        p0 = subprocess.run(["adb", "-t", transport, "shell", "/data/local/tmp/s2_usb3_ctl ping"],
                            text=True, capture_output=True)
        print(f"[*] Pre-sdrs_agent ping (rc={p0.returncode}): {(p0.stdout + p0.stderr).strip()}", flush=True)

        print("[*] Starting dji.sdrs_agent_service=1 (stock 5.8 GHz RFIC/RXDFE bringup)...", flush=True)
        s2.run_adb(transport, "setprop dji.sdrs_agent_service 1", timeout=5.0)
        time.sleep(3.5)

        for attempt in range(5):
            p = subprocess.run(["adb", "-t", transport, "shell", "/data/local/tmp/s2_usb3_ctl ping"],
                               text=True, capture_output=True)
            if p.returncode == 0:
                print(f"[+++] POST-SDRS_AGENT USB 3.0 PING OK: {p.stdout.strip()}", flush=True)
                return 0
            print(f"    retry {attempt+1}: {(p.stdout + p.stderr).strip()}", flush=True)
            time.sleep(0.6)
        return 1
    except Exception as e:
        print(f"[!] ERROR: {e}", file=sys.stderr)
        if console is not None:
            console.close()
        s2.run_adb(transport, "setprop dji.sdrs_agent_service 1", timeout=5.0)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
