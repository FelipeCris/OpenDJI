#!/usr/bin/env python3
"""OpenDJI repository hygiene check (CONTRIBUTING.md §7). Standard library + git only.

Modes:
  staged    check the index (used by tools/dev/hooks/pre-commit)
  tree      check every tracked file in the working tree
  history   check every blob reachable from any ref (size limit only; used by pre-push)
  --selftest  run the built-in tests in a throwaway git repository

Errors (block): files > 5 MiB, forbidden paths (flight logs, firmware/partition images),
files that .gitignore excludes but were force-added, private keys / access tokens.
Warnings (do not block unless --strict): personal home paths such as C:\\Users\\<name> or /home/<name>.
"""

import argparse
import fnmatch
import os
import re
import subprocess
import sys
import tempfile

MAX_BYTES = 5 * 1024 * 1024
TEXT_SCAN_LIMIT = 2 * 1024 * 1024

# SECURITY.md §3: never commit flight logs, vendor firmware or partition images.
FORBIDDEN_GLOBS = (
    "*/flight_record/*", "flight_record/*",
    "*.DAT", "*DJIFlightRecord*",
    "*.img", "*.img.gz", "*bootarea*",
)

SECRET_PATTERNS = (
    (re.compile(rb"-----BEGIN (?:RSA |EC |DSA |OPENSSH |ENCRYPTED )?PRIVATE KEY-----"), "private key"),
    (re.compile(rb"\bgh[pousr]_[A-Za-z0-9]{36,}\b"), "GitHub token"),
    (re.compile(rb"\bAKIA[0-9A-Z]{16}\b"), "AWS access key id"),
    (re.compile(rb"\bxox[abprs]-[A-Za-z0-9-]{10,}\b"), "Slack token"),
)

# Personal home paths. Placeholders such as <name>, <user>, USER, $USER, %USERNAME% are allowed.
_PLACEHOLDER = r"(?![<$%]|USER\b|USERNAME\b|user\b|name\b|Public\b|Default\b|runner\b|you\b)"
PERSONAL_PATH = re.compile(
    (r"(?:[A-Za-z]:[\\/]+Users[\\/]+" + _PLACEHOLDER + r"[A-Za-z0-9._-]+"
     r"|/home/" + _PLACEHOLDER + r"[A-Za-z0-9._-]+"
     r"|/Users/" + _PLACEHOLDER + r"[A-Za-z0-9._-]+)").encode()
)


def git(*args, data=None, ok=(0,)):
    r = subprocess.run(["git", *args], input=data, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode not in ok:
        raise RuntimeError(r.stderr.decode("utf-8", "replace").strip() or f"git {args[0]} failed")
    return r.stdout


def forbidden(path):
    p = path.replace("\\", "/")
    return any(fnmatch.fnmatch(p, g) for g in FORBIDDEN_GLOBS)


def force_added(paths):
    """Tracked/staged paths that .gitignore would exclude (i.e. added with git add -f)."""
    if not paths:
        return []
    out = git("check-ignore", "--no-index", "-z", "--stdin",
              data=b"\0".join(p.encode() for p in paths) + b"\0", ok=(0, 1))
    return [os.fsdecode(p) for p in out.split(b"\0") if p]


def scan_content(path, data, errors, warnings):
    if b"\0" in data[:8192]:
        return  # binary: skip text heuristics
    for rx, what in SECRET_PATTERNS:
        if rx.search(data):
            errors.append(f"{path}: looks like a {what}")
    m = PERSONAL_PATH.search(data)
    if m:
        line = data.count(b"\n", 0, m.start()) + 1
        warnings.append(f"{path}:{line}: personal path '{m.group().decode('utf-8', 'replace')}'")


def staged_entries():
    entries = []
    for e in git("ls-files", "--stage", "-z").split(b"\0"):
        if not e:
            continue
        meta, path = e.split(b"\t", 1)
        _, oid, stage = meta.split()
        entries.append((os.fsdecode(path), oid.decode(), stage.decode()))
    return entries


def blob_sizes(oids):
    if not oids:
        return {}
    out = git("cat-file", "--batch-check=%(objectname) %(objecttype) %(objectsize)",
              data="\n".join(oids).encode() + b"\n")
    sizes = {}
    for row in out.decode().splitlines():
        oid, kind, size = row.split()
        if kind == "blob":
            sizes[oid] = int(size)
    return sizes


def check(mode):
    errors, warnings = [], []
    if mode == "history":
        objs = {}
        for row in git("rev-list", "--objects", "--all").decode("utf-8", "replace").splitlines():
            oid, _, path = row.partition(" ")
            objs[oid] = path or oid
        for oid, size in blob_sizes(list(objs)).items():
            if size > MAX_BYTES:
                errors.append(f"{objs[oid]}: {size:,} bytes in history (limit 5 MiB)")
        return errors, warnings

    if mode == "staged":
        entries = staged_entries()
        changed = set(os.fsdecode(p) for p in
                      git("diff", "--cached", "--name-only", "-z", "--diff-filter=ACMR").split(b"\0") if p)
        sizes = blob_sizes([oid for _, oid, st in entries if st == "0"])
        paths = []
        for path, oid, stage in entries:
            if stage != "0":
                errors.append(f"{path}: unresolved merge conflict")
                continue
            paths.append(path)
            if sizes.get(oid, 0) > MAX_BYTES:
                errors.append(f"{path}: {sizes[oid]:,} bytes (limit 5 MiB)")
            if forbidden(path):
                errors.append(f"{path}: forbidden path (SECURITY.md §3)")
            if path in changed and sizes.get(oid, 0) <= TEXT_SCAN_LIMIT:
                scan_content(path, git("cat-file", "blob", oid), errors, warnings)
    else:  # tree
        paths = [os.fsdecode(p) for p in git("ls-files", "-z").split(b"\0") if p]
        for path in paths:
            if not os.path.isfile(path):
                continue
            size = os.path.getsize(path)
            if size > MAX_BYTES:
                errors.append(f"{path}: {size:,} bytes (limit 5 MiB)")
            if forbidden(path):
                errors.append(f"{path}: forbidden path (SECURITY.md §3)")
            if size <= TEXT_SCAN_LIMIT:
                with open(path, "rb") as f:
                    scan_content(path, f.read(), errors, warnings)

    for p in force_added(paths):
        errors.append(f"{p}: excluded by .gitignore but tracked (git add -f?)")
    return errors, warnings


def report(mode, errors, warnings, strict):
    for w in warnings:
        print(f"warning: {w}", file=sys.stderr)
    if strict:
        errors = errors + warnings
    if errors:
        print("Blocked by repository policy (CONTRIBUTING.md §7):", file=sys.stderr)
        for e in errors:
            print(f"  {e}", file=sys.stderr)
        print("Keep heavy evidence out of git (publish a manifest + SHA-256) and remove private data.",
              file=sys.stderr)
        return 1
    print(f"OK: repository policy ({mode}, max 5 MiB per file).")
    return 0


def selftest():
    here = os.path.abspath(__file__)
    failures = 0

    def run(cwd, *args):
        return subprocess.run([sys.executable, here, *args], cwd=cwd,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def expect(name, cond):
        nonlocal failures
        print(f"  [{'PASS' if cond else 'FAIL'}] {name}")
        failures += 0 if cond else 1

    with tempfile.TemporaryDirectory() as d:
        def g(*a):
            subprocess.run(["git", *a], cwd=d, check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        def w(name, data):
            with open(os.path.join(d, name), "wb") as f:
                f.write(data)

        g("init", "-q")
        g("config", "user.email", "selftest@example.invalid")
        g("config", "user.name", "selftest")
        w(".gitignore", b"*.bin\n")
        w("ok.md", b"Build in C:\\Users\\<name>\\src and /home/$USER/odji\n")
        g("add", "ok.md", ".gitignore")
        expect("clean text with placeholders passes", run(d, "staged").returncode == 0)

        w("big.txt", b"x" * (MAX_BYTES + 1))
        g("add", "big.txt")
        expect("file > 5 MiB blocked", run(d, "staged").returncode == 1)
        g("rm", "-q", "--cached", "big.txt")

        os.makedirs(os.path.join(d, "logs", "flight_record"))
        w(os.path.join("logs", "flight_record", "a.txt"), b"x")
        g("add", "logs/flight_record/a.txt")
        expect("flight_record path blocked", run(d, "staged").returncode == 1)
        g("rm", "-q", "--cached", "logs/flight_record/a.txt")

        w("system.img", b"x")
        g("add", "system.img")
        expect("partition image blocked", run(d, "staged").returncode == 1)
        g("rm", "-q", "--cached", "system.img")

        w("fw.bin", b"\0\1")
        g("add", "-f", "fw.bin")
        expect("force-added ignored file blocked", run(d, "staged").returncode == 1)
        g("rm", "-q", "--cached", "fw.bin")

        # Fixtures are assembled at runtime so this file does not trip its own check.
        w("key.txt", b"-----BEGIN OPENSSH " + b"PRIVATE KEY-----\nabc\n")
        g("add", "key.txt")
        expect("private key blocked", run(d, "staged").returncode == 1)
        g("rm", "-q", "--cached", "key.txt")

        w("notes.md", b"dumped to C:\\" + b"Users\\alice\\goggles\n")
        g("add", "notes.md")
        r = run(d, "staged")
        expect("personal path only warns", r.returncode == 0 and b"personal path" in r.stderr)
        expect("personal path blocked with --strict", run(d, "staged", "--strict").returncode == 1)
        g("commit", "-q", "-m", "x")
        expect("history mode passes on small history", run(d, "history").returncode == 0)
    print("selftest:", "ALL PASS" if failures == 0 else f"{failures} FAILED")
    return 1 if failures else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("mode", nargs="?", choices=("staged", "tree", "history"), default="staged")
    ap.add_argument("--strict", action="store_true", help="treat warnings as errors")
    ap.add_argument("--selftest", action="store_true", help="run built-in tests")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    os.chdir(os.fsdecode(git("rev-parse", "--show-toplevel").strip()))
    errors, warnings = check(a.mode)
    return report(a.mode, errors, warnings, a.strict)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, RuntimeError, ValueError) as exc:
        print(f"check_repo: could not validate repository: {exc}", file=sys.stderr)
        sys.exit(1)
