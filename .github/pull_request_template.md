## Summary

<!-- One topic per PR (CONTRIBUTING.md §6). What changes and why. -->

## Evidence & status

<!-- Per claim: ✅ live / ⚠️ static-host-partial / ❌ disproven, with source (binary + firmware +
     offset, or device + firmware + command + output). CONTRIBUTING.md §1. -->

| Claim | Status | Evidence |
|---|---|---|

## Testing

- **Host / build:** <!-- commands run and results -->
- **Hardware:** <!-- device + firmware + what was run, or "untested on hardware" -->

## Pending hardware checks

1. 

## Checklist

- [ ] One topic, branched from current `main` (or the stacking is stated above)
- [ ] `findings/FINDINGS_LOG.md`, the topic doc, `findings/README.md` / `LEXICON.md` and `CHANGELOG.md` updated as needed
- [ ] Failed or disproven approaches recorded with their scope
- [ ] Clean-room: stock firmware + original MIT code only; no vendor or third-party binaries, code or formats
- [ ] Device-facing code has a read-only mode, a revert path, and fails closed (`SECURITY.md`, CONTRIBUTING.md §4)
- [ ] Builds warnings-clean; freestanding binaries have no undefined symbols
- [ ] No files > 5 MiB, no private data (serials, MACs, IPs, usernames/home paths, logs, keys)
- [ ] AI assistance disclosed (if any), and the deliverable was reviewed by a human
