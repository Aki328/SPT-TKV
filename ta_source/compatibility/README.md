# Compatibility profiles

> **New here:** [`PROFILE_GUIDE.md`](PROFILE_GUIDE.md) is the canonical usage
> document — the manifest field reference, runtime resolver semantics, and the
> consolidated audit record with open items. This file stays the short
> status/module reference.
>
> **A game update just dropped?** [`REFRESH_RUNBOOK.md`](REFRESH_RUNBOOK.md) is
> the ordered procedure, and the two files that make it checkable:
> `tools/verify/verify_manifest.py` (bytes) and `tools/verify/ida_manifest.py`
> (names). Read the runbook before editing any RVA — the order it gives is
> most-stable-symbol-first, and the byte-level checks alone cannot tell you a
> pattern resolved to the wrong function.
>
> **Reviewing a profile someone else derived?** The runbook's
> [§6.1 deep audit](REFRESH_RUNBOOK.md#61-deep-audit--what-to-check-when-you-did-not-derive-the-profile)
> is the checklist: which oracle proves which claim, and the checks a passing
> `verify_manifest.py` cannot make. It is how the 1.3.0.1.48558 donation was
> audited — it passed every gate and still carried two patterns pointing at
> unrelated functions.

Each game build gets its own manifest instead of modifying a global offset
file. The current checked-in profile is:

```text
profiles/1.3.0.2.48779/manifest.json
```

It was generated from the legacy configuration as a seed (`import --clear-rvas`),
then re-derived symbol by symbol. The 1.3.0.2 update is a **metadata-reordering
patch, not a code rewrite**: `GameAssembly.dll`'s `.text`, `.pdata` and `.reloc`
are byte-identical to 1.3.0.1.48558 (identical `.pdata` means no function moved),
and only the PE timestamp changed — which is exactly the field the runtime gate
enforces, so a new profile is still required even though no code moved.
`UnityPlayer.dll` is unchanged in every section and its timestamp. All 21 symbols
therefore carry over at the same RVAs: the BattlEye natives were re-derived by
name from `GameAssembly.pdb` and confirmed by a unique pattern scan and by IDA
against the 48779 `.i64`, the nine `il2cpp_*` pattern symbols re-scan unique at
the same bodies, and the five export symbols resolve by name (the profile
deliberately bakes no il2cpp RVA, so the runtime scan self-verifies). Identity,
patterns and names were checked against the local PE files on 2026-11-13, and
`verify_manifest.py` re-derives the same 21 of 21 against them. The profile is
**`validated`** (21 symbols, 14 required); promoting it to `verified` needs a
runtime load, and the log line to look for is in `REFRESH_RUNBOOK.md`'s worked
example.

The previous build's profile is kept as the rollback path and is never selected
against a newer game: `profiles/1.3.0.1.48558/manifest.json` (`validated`, 21
symbols). Five older ones sit beside it — `1.3.0.0.48484`, `1.2.5.0.48146`,
`1.2.0.0.47965` and `1.2.0.0.47888` (`validated`) and `1.1.5.1.47510` (`staged`).
`deploy.py` ships only the newest profile directory and prunes stale ones at
install, because the launcher-side selector ranks profiles by `status` and breaks
ties by first-encountered directory order, which is alphabetical — oldest first.
That tie-break has teeth here: `UnityPlayer.dll` is byte-identical across all
seven builds, so every one of them matches the launcher's anchor and identity
cannot break the tie. Only the build-side pruning decides which profile is on
disk.

No checked-in profile has unresolved entries: all optional native symbols carry
both a manifest RVA and a pattern, so validation reports nothing. (`1.1.5.1.47510`
remains at `staged` — its promotion is a decision nobody has needed to make,
since it is no longer the profile that ships.)

## Status meanings

- `unverified` — imported or edited without module-backed validation
- `staged` — module data was collected, but warnings remain
- `validated` — PE identity, RVAs, and declared patterns passed static checks
- `verified` — reserved for a profile that has also passed runtime testing

`validated` is not a claim that every optional feature has been exercised in a
live game session.

## Validate the current profile

The current profile validates clean — no diagnostics at all, with or without
`--strict`:

```powershell
python tools/manifest_tool.py validate `
  compatibility/profiles/1.3.0.2.48779/manifest.json `
  --module-dir TarkovAddons/GameDump/130248779
# Manifest validation passed          (exit 0, zero issues)

python tools/manifest_tool.py validate `
  compatibility/profiles/1.3.0.2.48779/manifest.json `
  --module-dir TarkovAddons/GameDump/130248779 --strict
# Manifest validation passed          (exit 0, zero issues)

python tools/verify/verify_manifest.py `
  compatibility/profiles/1.3.0.2.48779/manifest.json TarkovAddons/GameDump/130248779
# PASS 21 symbol(s) verified against 2 module(s)   (exit 0)
```

The third command is the independent one: `manifest_tool.py validate` checks the
manifest against itself, `verify_manifest.py` re-derives identity and every
pattern from the raw bytes and shares no code with it.

A *fresh import* is also clean today, and the difference from the historical
behaviour is the thing to understand. Re-running the import against the current
`offsets.cfg`/`patterns.cfg` emits **21** symbols, `status=validated`, zero
warnings (measured 2026-11-13) — because the cfg slots carry the 1.3.0.2 patterns,
so every native symbol arrives with at least a pattern. When the
`be_service_check` and `hwid_check` slots are blank (their documented default
for a new build), the same import instead warns per blank slot:

```
WARNING symbols[2]: native symbol has no manifest RVA or pattern; ...
WARNING symbols[3]: native symbol has no manifest RVA or pattern; ...
```

The shipped profile carries post-import enrichment the importer does not
produce — PDB-confirmed RVAs, `native` resolvers, per-symbol notes. That
difference is pinned by `ShippedProfileDriftTests`.

The module directory is intentionally not part of the manifest. It is local
input used to verify the profile's PE identity and signatures, and it is
gitignored — `GameDump/` must be regenerated locally, so no test depends on it.

## Launcher module mapping

The launcher-side entries are split across the two native modules as follows:

| Entry | Native module |
|---|---|
| `be_service_check` | `UnityPlayer.dll` |
| `load_be_client` | `GameAssembly.dll` |
| `be_client_start` | `GameAssembly.dll` |
| `be_client_init` | `GameAssembly.dll` |
| `load_be_client_known_offset` | `GameAssembly.dll` |
| `run_validation_movenext_offset` | `GameAssembly.dll` |
| `hwid_check` | `GameAssembly.dll` |

`UnityEngine` is a managed namespace/name; the PE file used by the resolver is
`UnityPlayer.dll`. The generated profile preserves this distinction and the
module mapping is covered by a regression test.

`hwid_check` deserves a note. It is read by the launcher's `feature/spoofer.cpp`
through `compat_profile::symbol()` — the manifest, not this tree's `patterns.cfg`
— but it used to appear in no configuration file at all, so it silently fell
through to a signature compiled into the DLL with nothing in version control
describing it. That history is why the slot exists at all: listing the key in
`patterns.cfg` makes it visible to `tools/manifest_tool.py`, which imports it as
a tracked non-required `GameAssembly.dll` symbol, so a future game update that
breaks the signature shows up in validation instead of failing silently at
runtime.

The slot is no longer blank: since the 1.2.0.0.47888 refresh it carries a live
pattern, and the 1.3.0.2.48779 manifest entry has it at `rva: 0xA38B6E` with
`source: pattern-scan`, so a fresh import resolves it like every other symbol.
The RVA addresses the **call site**, not a function entry — the pattern is the
"call above the HWID check" signature and `TarkovLauncherBypass` overwrites it
with `xor rax,rax; nop; nop`. The entry's own note records that the 48484
pattern still matches exactly once on the 1.3.0.2 module, inside the same state
machine's `MoveNext` as before, rather than at an unrelated call.

## Runtime behavior

The main `TarkovAddonsMod.dll` looks for manifests under:

```text
<data directory>/compatibility/profiles/<version>/manifest.json
```

where the data directory is `ta/` beside the DLL when it exists and the DLL
directory otherwise (`module_paths::data_directory_wide()`). This is the F15
lesson: the loader, the build, and `deploy.py` must all name the same root, and
`tools/tests/test_profile_path.py` exists to hold them to it.

It selects a profile only when the loaded `GameAssembly.dll` matches both
`SizeOfImage` and its PE timestamp. `staged`, `validated`, and `verified`
profiles are eligible; the loader resolves the 14 required IL2CPP entries and
stops safely if any required entry is missing.

If no manifest directory is packaged, startup falls back to the legacy
`offsets.cfg`/`patterns.cfg` resolver for migration compatibility. If a
manifest directory exists but no profile matches the loaded module, startup
fails closed rather than using a potentially stale profile.

The launcher side consumes the same manifests through its own
`compat_profile.cpp`: it selects a profile out-of-process (anchored on
`UnityPlayer.dll`) and `disabler.cpp` resolves and patches
`load_be_client`, `be_client_start`, and `be_client_init` from it. The
main-DLL runtime resolves only the `il2cpp_*` entries and does not patch the
launcher-side symbols.

## Adding a newer build

**Follow [`REFRESH_RUNBOOK.md`](REFRESH_RUNBOOK.md).** It supersedes the sketch
below, which is kept only because the importer flags below are still true.

1. Keep the existing profile unchanged.
2. `--isil-root` is optional: it seeds build-identity detection from an ISIL
   reference tree, and the 1.2.0.0.47888 refresh ran with none — pass
   `--game-version` (and `--profile-id` if you want an id other than the
   derived `eft-<version>`) instead.
3. Use `--clear-rvas` so stale native addresses are not copied.
4. Supply the newer `GameAssembly.dll` and `UnityPlayer.dll` through
   `--module-dir`.
5. Run strict validation and review every unresolved or ambiguous symbol.
6. Promote the profile to `verified` only after runtime testing.

Old patterns may be retained as candidates, but they must not be treated as
valid merely because they came from an older profile.

An import is a **seed, not a profile**. It emits whatever the cfg files say and
`--module-dir` can check — PE identity and pattern uniqueness — but it cannot
name the address a pattern lands on, so it cannot tell a correct pattern from a
plausible one. That gap has twice produced a manifest that validated clean while
being wrong. `tools/verify/ida_manifest.py` closes it when a licensed IDA and a
matching `.i64` are available.
