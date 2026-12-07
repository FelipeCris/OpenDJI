#!/usr/bin/env python3
"""
s2_profile_preflight.py — Read-only Sparrow2 profile & dji_sdrs_agent preflight
helper for OpenDJI (MIT License).

Inspects stock DJI Goggles N3 / Goggles 3 SDR state before volatile bringup
(sdr/s2_ap_bringup.py):
  - ro.product.device & ro.build.version.incremental
  - dji.sdrs_agent_service & init.svc.dji_sdrs_agent
  - /dev/.pigeon_bringup_done witness
  - /cali/sdr/nvram/pigeon_current_type (MULTI_BIN active profile)
  - root /vendor/modem_firmware/sparrow2/{ap,l1c}.img vs <profile>/ SHA-256
  - internal Sparrow2 USB identity (2ca3:1020 / 2ca3:0040 / 18d1:d00d)

Strictly read-only (zero writes, zero RF TX, zero device IDs printed).

Usage:
  python3 s2_profile_preflight.py --selftest        # offline unit checks
  python3 s2_profile_preflight.py --check           # read-only ADB check
  python3 s2_profile_preflight.py --check --adb "adb -t 2"
"""
from __future__ import annotations

import argparse
import json
import shlex
import subprocess
import sys
from dataclasses import dataclass, asdict

# Stock Goggles 3 (e3t_zv902) multi_type_compatibility profiles from /system/etc/dji.json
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

# Reference stock /vendor/modem_firmware/sparrow2/za530_pro digests (G3 fw 01.00.1600 / 38460)
REF_G3_38460_ZA530_PRO: dict[str, str] = {
    "ap.img": "58b074006d34cfe9f5a0d86f7972df9c4f6783adee333b2c9172d6f61011cea6",
    "l1c.img": "05563b6cd1182ba8de79f97278272a103858119b9c2238e80c63940b12bc8cc6",
}


@dataclass
class PreflightReport:
    device: str
    build_inc: str
    sdrs_prop: str
    sdrs_svc: str
    bringup_done: bool
    pigeon_profile: str
    usb_sparrow2: str
    root_ap_sha256: str
    profile_ap_sha256: str
    root_l1c_sha256: str
    profile_l1c_sha256: str
    recommended_stage_dir: str
    ready_for_takeover: bool
    warnings: list[str]


def parse_profile(raw: str) -> str:
    """Normalize /cali/sdr/nvram/pigeon_current_type content."""
    cleaned = raw.strip().strip("\r\n\x00 ")
    if not cleaned:
        return ""
    for ch in cleaned:
        if not (ch.isalnum() or ch == "_"):
            return ""
    return cleaned


def resolve_stage_dir(profile: str, profile_dir_exists: bool) -> str:
    """Return the safest Sparrow2 firmware staging directory for fastboot."""
    if profile and profile_dir_exists:
        return f"/vendor/modem_firmware/sparrow2/{profile}"
    return "/vendor/modem_firmware/sparrow2"


def evaluate_readiness(
    *,
    device: str,
    build_inc: str,
    sdrs_prop: str,
    sdrs_svc: str,
    bringup_done: bool,
    pigeon_profile: str,
    profile_dir_exists: bool,
    usb_sparrow2: str,
    root_ap_sha256: str,
    profile_ap_sha256: str,
    root_l1c_sha256: str,
    profile_l1c_sha256: str,
) -> PreflightReport:
    warnings: list[str] = []
    prof = parse_profile(pigeon_profile)

    if sdrs_prop != "1":
        warnings.append(f"dji.sdrs_agent_service={sdrs_prop!r} (expected '1' before takeover)")
    if sdrs_svc != "running":
        warnings.append(f"init.svc.dji_sdrs_agent={sdrs_svc!r} (expected 'running' before takeover)")
    if not bringup_done:
        warnings.append("/dev/.pigeon_bringup_done absent (stock modem may still be booting)")
    if "2ca3:1020" not in usb_sparrow2:
        warnings.append(f"internal Sparrow2 runtime USB 2ca3:1020 not seen ({usb_sparrow2 or 'none'})")

    if device == "e3t_zv902":
        if not prof:
            warnings.append("/cali/sdr/nvram/pigeon_current_type missing or invalid")
        elif prof not in KNOWN_G3_PROFILES:
            warnings.append(f"unknown G3 Sparrow2 profile {prof!r}")
        if prof and profile_ap_sha256 and root_ap_sha256 and root_ap_sha256 != profile_ap_sha256:
            warnings.append(
                f"root ap.img ({root_ap_sha256[:12]}) differs from {prof}/ap.img ({profile_ap_sha256[:12]}); "
                "stage from profile dir or verify hook offsets"
            )
        if prof and profile_l1c_sha256 and root_l1c_sha256 and root_l1c_sha256 != profile_l1c_sha256:
            warnings.append(
                f"root l1c.img ({root_l1c_sha256[:12]}) differs from {prof}/l1c.img ({profile_l1c_sha256[:12]})"
            )
        if prof == "za530_lite":
            warnings.append(
                "za530_lite shares exact file sizes with za530_pro but has different SHA-256 digests; "
                "verify AP/L1C hook offsets before patching"
            )

    stage_dir = resolve_stage_dir(prof, profile_dir_exists)
    ready = (
        sdrs_prop == "1"
        and sdrs_svc == "running"
        and bringup_done
        and "2ca3:1020" in usb_sparrow2
    )
    return PreflightReport(
        device=device,
        build_inc=build_inc,
        sdrs_prop=sdrs_prop,
        sdrs_svc=sdrs_svc,
        bringup_done=bringup_done,
        pigeon_profile=prof,
        usb_sparrow2=usb_sparrow2,
        root_ap_sha256=root_ap_sha256,
        profile_ap_sha256=profile_ap_sha256,
        root_l1c_sha256=root_l1c_sha256,
        profile_l1c_sha256=profile_l1c_sha256,
        recommended_stage_dir=stage_dir,
        ready_for_takeover=ready,
        warnings=warnings,
    )


def _adb_shell(adb_cmd: list[str], script: str, timeout: float = 10.0) -> str:
    res = subprocess.run(
        adb_cmd + ["shell", script],
        text=True,
        capture_output=True,
        timeout=timeout,
        check=True,
    )
    return res.stdout


def run_device_check(adb_str: str) -> PreflightReport:
    adb_cmd = shlex.split(adb_str)
    probe_sh = r"""
echo "DEV=$(getprop ro.product.device)"
echo "INC=$(getprop ro.build.version.incremental)"
echo "PROP=$(getprop dji.sdrs_agent_service)"
echo "SVC=$(getprop init.svc.dji_sdrs_agent)"
[ -e /dev/.pigeon_bringup_done ] && echo "DONE=1" || echo "DONE=0"
P=$(tr -d '\r\n' < /cali/sdr/nvram/pigeon_current_type 2>/dev/null || true)
echo "PROF=$P"
[ -n "$P" ] && [ -d "/vendor/modem_firmware/sparrow2/$P" ] && echo "PDIR=1" || echo "PDIR=0"
USB=""
for d in /sys/bus/usb/devices/*/idVendor; do
  [ -f "$d" ] || continue
  dir="${d%/idVendor}"
  v=$(cat "$d" 2>/dev/null || true)
  p=$(cat "$dir/idProduct" 2>/dev/null || true)
  case "$v:$p" in
    2ca3:*|18d1:d00d)
      spd=$(cat "$dir/speed" 2>/dev/null || true)
      USB="${USB}${v}:${p}@${spd}M "
      ;;
  esac
done
echo "USB=$USB"
echo "RAP=$(sha256sum /vendor/modem_firmware/sparrow2/ap.img 2>/dev/null | cut -d' ' -f1)"
echo "RL1C=$(sha256sum /vendor/modem_firmware/sparrow2/l1c.img 2>/dev/null | cut -d' ' -f1)"
if [ -n "$P" ] && [ -d "/vendor/modem_firmware/sparrow2/$P" ]; then
  echo "PAP=$(sha256sum /vendor/modem_firmware/sparrow2/$P/ap.img 2>/dev/null | cut -d' ' -f1)"
  echo "PL1C=$(sha256sum /vendor/modem_firmware/sparrow2/$P/l1c.img 2>/dev/null | cut -d' ' -f1)"
else
  echo "PAP="
  echo "PL1C="
fi
"""
    raw = _adb_shell(adb_cmd, probe_sh)
    kv: dict[str, str] = {}
    for line in raw.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            kv[k.strip()] = v.strip()
    return evaluate_readiness(
        device=kv.get("DEV", ""),
        build_inc=kv.get("INC", ""),
        sdrs_prop=kv.get("PROP", ""),
        sdrs_svc=kv.get("SVC", ""),
        bringup_done=kv.get("DONE") == "1",
        pigeon_profile=kv.get("PROF", ""),
        profile_dir_exists=kv.get("PDIR") == "1",
        usb_sparrow2=kv.get("USB", ""),
        root_ap_sha256=kv.get("RAP", ""),
        profile_ap_sha256=kv.get("PAP", ""),
        root_l1c_sha256=kv.get("RL1C", ""),
        profile_l1c_sha256=kv.get("PL1C", ""),
    )


def run_selftest() -> int:
    assert parse_profile("za530_pro\r\n") == "za530_pro"
    assert parse_profile("../etc") == ""
    assert resolve_stage_dir("za530_pro", True) == "/vendor/modem_firmware/sparrow2/za530_pro"
    assert resolve_stage_dir("za530_pro", False) == "/vendor/modem_firmware/sparrow2"

    ok = evaluate_readiness(
        device="e3t_zv902",
        build_inc="38460",
        sdrs_prop="1",
        sdrs_svc="running",
        bringup_done=True,
        pigeon_profile="za530_pro\n",
        profile_dir_exists=True,
        usb_sparrow2="2ca3:1020@5000M",
        root_ap_sha256=REF_G3_38460_ZA530_PRO["ap.img"],
        profile_ap_sha256=REF_G3_38460_ZA530_PRO["ap.img"],
        root_l1c_sha256=REF_G3_38460_ZA530_PRO["l1c.img"],
        profile_l1c_sha256=REF_G3_38460_ZA530_PRO["l1c.img"],
    )
    assert ok.ready_for_takeover is True
    assert ok.warnings == []

    mismatch = evaluate_readiness(
        device="e3t_zv902",
        build_inc="38460",
        sdrs_prop="1",
        sdrs_svc="running",
        bringup_done=True,
        pigeon_profile="za530_lite",
        profile_dir_exists=True,
        usb_sparrow2="2ca3:1020@5000M",
        root_ap_sha256="aaaa",
        profile_ap_sha256="bbbb",
        root_l1c_sha256="cccc",
        profile_l1c_sha256="cccc",
    )
    assert mismatch.ready_for_takeover is True
    assert len(mismatch.warnings) == 2

    not_ready = evaluate_readiness(
        device="e3t_zv902",
        build_inc="38460",
        sdrs_prop="0",
        sdrs_svc="stopped",
        bringup_done=False,
        pigeon_profile="wa521",
        profile_dir_exists=True,
        usb_sparrow2="",
        root_ap_sha256="",
        profile_ap_sha256="",
        root_l1c_sha256="",
        profile_l1c_sha256="",
    )
    assert not_ready.ready_for_takeover is False
    print("s2_profile_preflight.py: selftest PASS")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Read-only Sparrow2 profile & sdrs_agent preflight")
    ap.add_argument("--selftest", action="store_true", help="Run offline unit checks (no device)")
    ap.add_argument("--check", action="store_true", help="Run read-only ADB check against own goggles")
    ap.add_argument("--adb", default="adb", help="ADB command prefix (e.g. 'adb -t 2')")
    ap.add_argument("--json", action="store_true", help="Output JSON report")
    args = ap.parse_args()

    if args.selftest:
        return run_selftest()
    if not args.check:
        ap.print_help()
        return 2

    rep = run_device_check(args.adb)
    if args.json:
        print(json.dumps(asdict(rep), indent=2))
    else:
        print(f"device={rep.device} build={rep.build_inc} profile={rep.pigeon_profile or '(none)'}")
        print(f"sdrs_agent: prop={rep.sdrs_prop} svc={rep.sdrs_svc} bringup_done={rep.bringup_done}")
        print(f"usb: {rep.usb_sparrow2 or '(none)'}")
        print(f"stage_dir: {rep.recommended_stage_dir}")
        print(f"ready_for_takeover: {rep.ready_for_takeover}")
        for w in rep.warnings:
            print(f"  WARN: {w}")
    return 0 if rep.ready_for_takeover else 1


if __name__ == "__main__":
    raise SystemExit(main())
