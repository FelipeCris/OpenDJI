# Contributing to OpenDJI — Development & Documentation Rules

These rules extend [`SECURITY.md`](SECURITY.md) (safety invariants) and the existing
[`findings/`](findings/README.md) conventions. They come from what has worked in long,
multi-session reverse-engineering work on DJI goggles: evidence has to be traceable, a failed
attempt should never have to be repeated, and every change should be reviewable in isolation.

> **TL;DR:** cite your evidence and scope your status badge, document while you work (failed
> attempts too), keep each PR to one topic, keep the repository small and free of vendor binaries and
> private data, and never present a passing host test as proof that something works on hardware.

---

## 1. Evidence & Status Rules

OpenDJI already uses three status badges (see [`findings/README.md`](findings/README.md)). Apply them
to **every claim**, not only to whole documents:

| Badge | Meaning | Minimum evidence required |
|---|---|---|
| ✅ | Live-verified on hardware | Device model + firmware version + the command/tool run + the observed output (log excerpt, measurement, photo of the screen) |
| ⚠️ | Static RE, host-verified, or partial | Binary path + firmware version + function/offset (or the host test that passes) + what is still unverified |
| ❌ | Disproven | What was tried, how, on which firmware, and the date. **Scope it**: "❌ on G3 `1400` via X (2026-12-07)", never a bare "doesn't work" |

Rules:

1. **Cite the source of every non-obvious fact.** For static RE, name the stock binary, the
   firmware build and the address (e.g. `libduml_hal.so` G3 `01.00.1600`, `ioctl_disp_get_feature`
   `0x77d74`). For live results, name the device codename (`ZV300`, `ZV902`) and the firmware.
2. **Separate fact from inference.** If a field name, struct layout or behavior is inferred and not
   observed, mark it ⚠️ and say so (`+0x1c` copied but never logged: name is a hypothesis).
3. **A passing host test is not hardware proof.** Host or mock tests verify logic and ABI layout.
   They never prove that a kernel driver, a DSP or the radio behaves as assumed. Code that has only
   run on a host or under `qemu` stays ⚠️ until it runs live, and it lists its *pending hardware
   checks*.
4. **Negative results are findings.** A scoped ❌ saves the next contributor days of work. Record it in
   [`findings/FINDINGS_LOG.md`](findings/FINDINGS_LOG.md) like any other finding.
5. **Firmware versions are part of the claim.** A result on N3 `0900` does not carry over to G3 `1400`
   or `1600` unless parity has been checked. Say which builds were checked.

## 2. Document As You Go

Documentation is part of the change and ships in the same PR as the code or finding.

1. **New finding → [`findings/FINDINGS_LOG.md`](findings/FINDINGS_LOG.md)** (newest first) with
   status and a link to the topic document. Update the topic document under `findings/<area>/`, or
   create one from [`findings/TEMPLATE.md`](findings/TEMPLATE.md).
2. **Keep the indexes current:** add new documents to [`findings/README.md`](findings/README.md), new
   addresses, opcodes, paths and acronyms to [`findings/LEXICON.md`](findings/LEXICON.md), and
   user-visible changes to [`CHANGELOG.md`](CHANGELOG.md) under *Unreleased*.
3. **Write it down when you learn it,** not at the end of the session. Partial notes marked ⚠️ are
   better than a perfect write-up that never lands.
4. **Record failed approaches** with their scope (see §1.4), including tool failures that cost time
   (for example a decompiler script that cannot resolve a symbol name, and the fallback that worked).
5. **Every document lists its pending hardware checks** in a short section, so testers know what to
   verify next.
6. **No internal scratch files in the repository.** Session handoffs, agent prompts and private notes
   stay out of the tree. Put the context reviewers need in the PR description, and the durable result
   in `findings/`.

## 3. Clean-Room & Provenance

1. **Stock firmware and original code only.** Analyse stock DJI firmware you obtained legitimately
   for your own hardware, and write original code under the repository license (MIT). Do not copy,
   translate or redistribute code, binaries, file formats or assets from third-party proprietary mods or
   tools. Comparing *observable behavior* is fine; reproducing their implementation is not.
2. **Never commit vendor binaries,** firmware images, partition dumps or decompiler output dumps. Commit
   the knowledge instead: offsets, struct layouts, short annotated excerpts, and the SHA-256 or version
   of the analysed file so others can reproduce it.
3. **State the method:** for example "static: `llvm-objdump` of X", "Ghidra 12 decompile of Y",
   "live: `adb shell` on G3 `1600`" or "host: `test_foo` under gcc".

## 4. Hardware Safety in Code

[`SECURITY.md`](SECURITY.md) is binding. On top of it, code that talks to a device must:

1. **Offer a read-only path first** (`--query`, `--status`, `--dry-run`) that changes no state.
2. **Be reversible:** any persistent change ships with its revert (`--revert`, `--stop`) and a
   documented recovery path.
3. **Fail closed:** validate preconditions (device codename, firmware build, mount state, free space)
   and refuse to act when they don't match, instead of guessing.
4. **Stay volatile by default:** prefer RAM-only, `/data/local/tmp` or opt-in mechanisms over writing to
   `/system`, `/vendor` or boot-critical partitions.
5. **Keep the kill switch working:** UI mods must honor the loader `DISABLED` marker and the crash
   guard.
6. **Be marked "untested on hardware"** in the PR and the document until someone verifies it live.

## 5. Code Conventions

1. **Build and test entry points:** new components are wired into the existing build scripts
   (`sdr/build.sh`, `mods/Makefile`, `mods/loader/test_host.sh`), so `./sdr/build.sh` and the host tests
   keep covering everything.
2. **Warnings-clean:** C builds pass `-Wall -Wextra` without new warnings for both host (gcc/clang) and
   target (`--target=aarch64-linux-gnu`, or NDK API 28 for Android-linked mods).
3. **Freestanding binaries** (`-nostdlib -ffreestanding`) must link with no undefined symbols. Watch
   for compiler-generated `memcpy`/`memset` calls from struct copies and zeroing loops. Check with
   `llvm-nm -u` (an empty result is expected).
4. **Encode the ABI in the code.** Kernel or ioctl structs reverse-engineered from stock binaries get
   `_Static_assert` checks on `sizeof` and on every field offset that was verified, with a comment citing
   the source.
5. **Make syscalls injectable.** Hardware backends take an ops/syscall table, so host tests can run
   them against a mock kernel and assert the exact ioctl sequence, including what must *never* be
   called.
6. **Bionic (Android 9, API 28) rule:** `LD_PRELOAD`ed code must not touch `stdio`, `pthread` or
   `dirent` during startup (see
   [`findings/mods-and-ui/mod-framework-and-bionic.md`](findings/mods-and-ui/mod-framework-and-bionic.md)).
7. **Python host tools:** standard library first. Any extra dependency is documented in the tool's
   README. Destructive operations require an explicit flag.

## 6. Git & Pull Requests

1. **One topic per PR, and independent where possible.** Branch from the current `main`. Avoid
   stacking on unmerged PRs. If you must, say so in the description.
2. **Branch names:** `feat/<topic>`, `fix/<topic>`, `docs/<topic>`, `research/<topic>`,
   `tools/<topic>`.
3. **Conventional Commits:** `<type>(<scope>): <summary>`, with
   `type ∈ {feat, fix, docs, research, perf, test, chore}` and `scope` = area (`sdr`, `mods`,
   `display`, `duml`, `root`, `findings`…). One logical change per commit.
4. **Stage explicit paths** (`git add <files>`), not `git add -A`. Review `git diff --cached` before
   committing.
5. **Fill in the PR template** ([`.github/pull_request_template.md`](.github/pull_request_template.md)):
   what changed, evidence and status, what was tested (host and hardware, kept separate), and pending
   hardware checks.

## 7. Repository Hygiene

1. **Files over 5 MiB are blocked.** Large evidence (I/Q captures, dumps, firmware) stays out of the
   repository. Publish a manifest (file name, size, SHA-256, how to obtain it) instead.
2. **Never commit private data:** serial numbers, ADB IDs, MACs, private IPs, personal usernames or
   home paths (`C:\Users\<name>`, `/home/<name>`), flight logs, keys, tokens or cookies. Built binaries can
   embed build paths, so check before attaching release artifacts.
3. **Respect `.gitignore`.** Do not use `git add -f` or `--no-verify` to get around the policy.
4. **Opt-in local check:** `tools/dev/check_repo.py` enforces the size limit and the forbidden-path
   rules, and warns about personal paths. Enable it once per clone with:

   ```sh
   git config core.hooksPath tools/dev/hooks
   ```

## 8. AI-Assisted Contributions

AI agents are welcome contributors under the same rules, plus:

1. **A human reviews and verifies** every agent deliverable (build, tests, claims against evidence)
   before it is pushed. The PR author is accountable for it.
2. **Agents never touch hardware, credentials or private data** without the owner's explicit
   authorization for that action.
3. **Delegate with a contract:** a scoped task, expected outputs and the rules in this file. Parallel
   agents work in separate worktrees or branches so their PRs stay independent.
4. **Agents document and commit incrementally, never only at the end.** An agent can be stopped at
   any time (quota, crash, a safety filter), and work that only exists in its context is lost.
   - Keep a progress log per agent or task (one file each, so parallel agents never edit the same
     file). Update it at every finding, failure or decision, with status badges and evidence.
   - Commit after every logical step (code unit, test, finding). Never leave more than one step
     uncommitted. `wip(<scope>): …` commits on the agent's branch are fine; their body states what
     works and what does not. Squash or clean them before opening the PR if needed.
   - Stage only the agent's own files (`git add <paths>`, never `-A`).
   - The reviewer checks that the commits and the log exist, not just the final report.
   - If an agent cannot finish (for example a safety filter blocks the topic), leave a handoff
     (status, sources, remaining deliverables, rules) so a human or another tool can pick it up. Do not
     retry the same content reworded.
5. **Disclose AI assistance** in the PR description or a `Co-Authored-By` trailer.

## 9. Device Scope (N3, G3 and Shared Code)

OpenDJI covers several goggles (`ZV300` N3, `ZV902` G3) and firmware builds. Contributors usually own
only some of them. This section keeps shared code honest about what each change was verified on.

1. **Change behavior only on devices and firmware you can verify.** Verifying means having the stock
   binary at least, and ideally the hardware too. On every other target, keep runtime behavior
   identical to `main`, and include a test that encodes that behavior when the code is shared.
2. **Report suspected issues on other devices as text, not code.** Add a "Notes for `<device>`
   maintainers (unverified)" section to the finding or PR, or open an issue. Someone who owns that
   device can confirm and fix it.
3. **One `main`, no long-lived device branches.** Per-device branches drift apart, and every shared
   fix then has to be ported by hand. Device differences live inside `main` as:
   - **data, not forks:** per-target tables (symbols, offsets, sizes, slot maps) keyed by device +
     firmware build (e.g. `n3_0900`, `g3_1400`, `g3_1600`), next to the component that uses them or
     in a `targets/` sub-folder;
   - **selected by exact identity:** a build flag for bare-metal images (`-DTARGET_G3_1400`), runtime
     detection on Linux/Android (`ro.product.device` + `ro.build.version.incremental`, plus a library
     build ID when patching it). Unknown targets fail closed;
   - **device-exclusive files** carrying a device prefix or living in a device sub-folder
     (`tools/root/n3_auto_root.sh`, `g3_*`).
4. **Shared behavior with small per-device differences** stays in the shared file. Only the
   difference goes into the per-target table or into a clearly gated branch of the code, never into
   a copy of the whole file.
5. **Scope every claim and every change.**
   - Docs: state device + firmware for each claim (§1.5). Do not rewrite a shared N3 + G3 statement
     from one device's evidence; add a device-scoped note next to it instead.
   - `FINDINGS_LOG.md`: start entries with `[N3]`, `[G3]` or `[N3+G3]`.
   - Commit scope: name the device when it applies (`feat(menu-inject,g3): …`).
   - PR title: say which devices it touches and which ones were verified.

