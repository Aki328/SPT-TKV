# Refreshing a compatibility profile after a game update

Runbook for what to do when Battlestate ships a new build. The procedure was
first measured on `1.1.5.1.47510` (2026-10-05/06) and then executed end-to-end
on `1.2.0.0.47888` (2026-10-06/07) — see the
[worked example](#worked-example--the-120047888-refresh-as-executed-2026-10-0607)
near the end for that run, including everything that differed from what this
document predicted. **None of the numbers are a promise about the next build.**
Treat the commands as the procedure and the values as examples.

`1.3.0.1.48558` (2026-11-03) was *not* derived by this procedure: it arrived as
a donation and was audited against five independent oracles instead. That audit
is §6.1, and it is the section to read if someone hands you a profile — the
donation passed every gate in §6 and still carried seven wrong statements in its
notes and two patterns that pointed at unrelated functions.

The short version: the update is not "edit some hex numbers". It is *re-derive
each symbol from a named oracle, in a specific order, and let the byte-level
checkers confirm nothing moved silently.* The order matters and is the part that
is easy to get wrong.

---

## 0. Before anything: what "the build changed" actually means

You need the new binaries. They are gitignored (`GameDump/`) and must be
obtained locally:

```
TarkovAddons/GameDump/<new-build>/GameAssembly.dll
TarkovAddons/GameDump/<new-build>/UnityPlayer.dll
```

The **decrypted `global-metadata.dat` no longer comes from the in-game capture**
(that detour was removed — anti-tamper retaliates against it). It now comes from
the external utility `glitter-n-shine` (vendored at `glitter-n-shine/`), which
decrypts the metadata through the launcher's authenticated `/client/metadata`
session. It is an interactive injector, not a spawn-from-inside-the-game step,
so it is run on the host — see `tools/glitter_dump.py` for the exact build/run
commands and `--verify`:

Optionally, and each gives you a different kind of oracle:

| oracle | path | what it answers |
|---|---|---|
| PE bytes | the two DLLs | is a pattern/RVA still correct? |
| `.i64` | `<dir>/<module>.i64` | **what function is this address?** |
| PDB | `TarkovAddons/GameDump/<build>/GameAssembly.pdb` | what is this RVA's managed name? |
| `dump.cs` | `TarkovAddons/GameDump/<build>/dump.cs` | managed signatures + generic instantiations |
| ISIL | `TarkovAddons/ISIL-references/IsilDump` | call relationships in managed code |
| `export` table | in `GameAssembly.dll` | does this public name exist, and at which RVA? Obfuscated names do not identify the semantic API. |

**The PDB/dump.cs/ISIL directories are keyed by a different number than the
binaries directory.** `115147510_tarkov-dump/` holds the DLLs;
`115Dump/115147510/` (i.e. `GameDump/115147510/`) holds `dump.cs` and the PDB.
They must correspond, and nothing enforces that. Check the identity fields, not
the folder names.

### 0a. Unity 6 obfuscated exports: recover the map, do not guess it

On `1.3.5.0.48914` / Unity `6000.5.7f1`, GameAssembly's on-disk executable
sections remain encrypted, but its raw export directory is readable and contains
246 named exports. That table is a valid byte-level existence/RVA oracle; it is
not a semantic API-name oracle because the names are obfuscated.

Use three bound inputs:

1. `UnityPlayer.dll`'s ordered IL2CPP resolver supplies the obfuscated alias for
   each semantic API. **`IL2CPP_API_NAME_N` labels the alias following that
   diagnostic**, and zero-based record order matches `il2cpp-api-functions.h`.
   Some diagnostics substitute the preceding alias for the numeric label; numeric
   anchors re-establish the ID offset. This build has 236 records, a seven-ID
   gap for profiler APIs 154–160, and one trailing inferred ID 242 beyond the
   supplied 242-name header. None affects the 17 required APIs.
2. `GameAssembly.pdb` public symbols name those aliases and give their RVAs.
   CodeView prints the section number in hex and the section-relative offset in
   **decimal**; add the PE section's virtual address to that decimal offset.
3. `GameAssembly.dll`'s export table must contain the same alias at the same RVA.

Run the reusable checker, which also enforces the exact oracle hashes recorded
in the manifest:

```powershell
python tools/verify/unityplayer_il2cpp_resolver.py --manifest compatibility/profiles/1.3.5.0.48914/manifest.json --module-dir TarkovAddons/GameDump/135048914 --api-header TarkovAddons/libil2cpp-archive-6000.5.7/il2cpp-api-functions.h
```

The PE and PDB CodeView GUIDs differ on this build. The checker reports that
fact; the exact PDB SHA-256 plus all 17 public-name/RVA matches are the identity
gate, not a claimed GUID match.

The 17 required mappings recovered this way are in
`compatibility/profiles/1.3.5.0.48914/manifest.json`. They are export-name
mappings with no baked RVA or pattern. Keep the profile `staged` until a normal
authorized launch proves runtime resolution and behavior; offline agreement
proves identity, not that the loader can resolve the name in the live process.

Do not add legacy BattlEye/HWID patch targets to this profile as part of an
engine migration.

---

## 1. Establish the new module identity FIRST

Do this before touching any symbol. Every later check is conditioned on it.

```powershell
python tools/verify/verify_manifest.py <old-manifest> <new-module-dir>
```

Or read the fields directly:

```powershell
python -c "import sys;sys.path.insert(0,'tools');import manifest_tool as mt;from pathlib import Path;print(mt.describe_module(Path(r'TarkovAddons\GameDump\<build>\GameAssembly.dll')))"
```

Write the resulting `size` / `pe_timestamp` / `text_sha256` into the new
profile's `modules` block.

> **Two conventions a validator will otherwise get wrong.** `size` is
> `SizeOfImage`, not file size — they differ by a lot on a 100 MB DLL. And
> `text_sha256` is over the **raw on-disk** `.text` bytes, not `VirtualSize`.
> Getting either wrong produces a module block that never matches.

The runtime gate only enforces `SizeOfImage` + PE timestamp. `text_sha256` is
stronger than the loader actually checks, so it is offline-only — which is
exactly why it is worth having here.

---

## 2. Re-derive symbols in this order

The order is not arbitrary. It goes **most-stable-first**, so that the work you
do first is the work least likely to be invalidated by the next thing you do.

### 2a. `export`-resolver symbols — 5 in the current profile, do these first

```
il2cpp_array_new              il2cpp_domain_get_assemblies
il2cpp_field_get_value_object  il2cpp_object_new
il2cpp_string_new
```

(`il2cpp_runtime_class_init` is the sixth export on some builds; the 48558
profile resolves it by pattern instead. Count what the manifest declares, not
what an older guide says.)

These carry **no RVA and no pattern**. The runtime resolves them by name from
the export table, so they are the most update-stable entries in the profile and
the least work.

Verify each name still exists in the new module:

```powershell
python tools/verify/verify_manifest.py <manifest> <new-module-dir>
```

`cannot inspect` / `export ... is absent` means the API was removed or renamed.
That is a code change, not a profile change: update `TarkovAddons/il2cpp/exports.h`
and `il2cpp_offsets.h`, not just the JSON.

**Do not assume the export is a body.** Two shapes pass every name check and
still produce a broken profile:

- a **leading `E9`/`FF 25` thunk** — `follow_export_thunk` handles it;
- an **arity adapter** — `il2cpp_string_new` computes `strlen` into `rdx` and
  tail-jumps to the 2-arg `il2cpp_string_new_len` body. Calling that body
  directly is the documented zero-length-string bug. On 48484 the export was
  instead a complete 1-arg body; the shape **changed between builds**, so
  re-read the entry every time rather than trusting the last profile's prose
  (`cmp byte [rcx+rdx]` in a loop at the export = adapter; `call strlen`
  followed by one allocation = 1-arg body).

### 2b. `pattern`-resolver symbols — 9 in the current profile, and these are the trap

`il2cpp_domain_assembly_open`, `il2cpp_field_static_get_value`,
`il2cpp_field_static_set_value`, `il2cpp_type_get_object`,
`il2cpp_class_from_name`, `il2cpp_class_get_field_from_name`,
`il2cpp_class_get_method_from_name`, `il2cpp_class_get_nested_types`, and (on
48558) `il2cpp_runtime_class_init`.

These have a pattern and **no RVA**. Each pattern resolves to a *different
address* than the export of the same name, and that is correct — see §4. Do not
"fix" them to match the export.

For each one:

1. run `find_pattern_matches` / `verify_manifest.py` and confirm the pattern is
   **still unique** in the new module;
2. record the new RVA it resolves to;
3. run `ida_manifest.py` to confirm the export still reaches that address.

If a pattern now matches **zero or many** places, it is dead. Replace it rather
than widening it blindly, and find the shortest prefix that is unique again
(`run_validation_movenext_offset` needed 28 bytes on 1.2.0 because 24 matched 8+
places; on 48558 the old 28-byte pattern's first 26 bytes still matched exactly
once, and the full pattern is 30 — the bytes diverge where the state-machine
spill slot outgrew an `imm8`).

**There is usually no PDB name for a pattern's target.** These symbols resolve
the *unwrapped body*; the PDB names the export (the wrapper), if it names
anything. Re-derive by reading the export, following its `call` / `jmp` / tail
`jmp` to the body, and then checking the body's semantics against the body the
previous profile used (see §4 and §6.1). A name found by pointing a symbol
lookup at the pattern's RVA is often the enclosing function, not the body.

### 2c. `native` symbols with a real RVA — 6 of them

`be_client_init`, `be_client_start`, `be_service_check`, `load_be_client`,
`load_be_client_known_offset`, plus `run_validation_movenext_offset`.

Four of the six are in `parse_pdb.py`'s `SYMBOL_PATTERNS` (the two `BEClient`
entries and the two `RunValidation` entries); `load_be_client_known_offset` is a
second name for `load_be_client` and is copied, not looked up; `be_service_check`
lives in `UnityPlayer.dll`, which ships no PDB at all (§ below). Do not assume
the next build names the same four: on 1.1.5.1 the PDB named the `MoveNext`
state machine but had **no global symbol at all** for the
`AsyncTaskMethodBuilder.Start<RunValidation>` instantiation — which is the
`load_be_client` patch target.

Re-derive the RVA **by name** from the PDB, not by patching the old hex:

```powershell
python tools/parse_pdb.py "TarkovAddons\GameDump\<build>\GameAssembly.pdb" --output rvas.json
```

Then inject, which refuses to silently drop a name:

```powershell
python tools/manifest_tool.py update-rvas <manifest> --rvas rvas.json --source pdb
```

> **`update-rvas` fails loudly on an unknown symbol name** (exit 1, writes
> nothing) rather than warning and applying the rest. That is deliberate. It
> exists because the old behaviour printed `WARN skipping unknown symbol`,
> `Updated 3 symbol(s)` and exited **0**, which is how `0x1B76260` came to be
> recorded nowhere in version control. `--allow-unknown` overrides, deliberately.

`be_service_check` is in `UnityPlayer.dll`, which ships **no PDB**. It cannot be
re-derived by name at all; its pattern is the only handle. If the pattern dies
there is no automated path back — budget for manual work.

> **Runtime auto-search (first-run path).** When no profile matches the live
> build, `be_stage` no longer just dumps and exits: after the sections are
> fully plaintext it scores the three GameAssembly targets against the
> compiled-in 48-byte patterns at every `.pdata` function begin, patches only
> a unique hit with ≥85% fixed-byte match and a ≥3-byte margin over the
> runner-up, then saves the dump (pre-patch bytes restored), releases the boot
> waiters, and signals abort so the addon stops loading for offline
> investigation. Every outcome — hit RVA and score, or best-scoring miss — is
> logged in `ta_diag_log.txt` next to the game executable; treat a logged hit
> as a *candidate to verify by name* (§6.1 step 7), not as a derived profile.
> The compiled-in patterns in `be_stage.cpp` must be kept in sync with the
> manifests when a pattern is ever re-derived.

### 2d. `hwid_check` — a call site, not a function

Its RVA addresses the **call instruction** above the HWID check, not a function
entry. First byte is `E8`; a PDB name lookup for it finds the *enclosing*
function and is therefore both plausible and wrong as an identity. Keep the
pattern.

The enclosing function, its size and the offset are all build-specific — do not
carry any of them forward:

| build | RVA | where it sits | call target |
|---|---|---|---|
| 1.3.0.1.48558 | `0xA38B6E` | `+0x29E` inside `0xA388D0..0xA38E38` (1384 B), the `EFT.TarkovApplication.<StartTask>::MoveNext` state machine | `0x52D0` |
| 1.3.0.0.48484 | — | `+0x153` inside an 808-byte function | — |
| 1.2.5.0.48146 | — | `+0x29E` | — |

What *is* stable is the **pattern**, and only as a candidate: on 48558 the 48484
32-token pattern still matched exactly once, at the same logical call site. The
audit's job is to confirm the new hit's enclosing function and call target, not
to assume the match is the same instruction because the bytes matched. (The
"same byte sequence, different function" case is real — see §6.1's false-positive
list.)

---

## 3. Record what you resolved against, and how

Per symbol, set `source` to what actually produced the value (`pdb`,
`ida-pattern-scan`, …) and put the **PDB name** in `notes`. That name is what
lets the next person check your work without re-running anything.

Write notes in terms that survive a rebuild. **Never write a compiler-generated
ordinal.** `EFT.AnticheatValidationOperation+<RunValidation>d__10::MoveNext` is
wrong the moment any method is added earlier in that class: the compiler numbers
async state machines in declaration order, and this PDB has 279 distinct `d__NN`
values, up to `d__1640`. Record `+<RunValidation>::MoveNext`. Same rule for
`d__`, `<>c`, and `<Foo>b__` — anything the compiler names.

For the same reason, prefer a symbol's *stable* name over its address everywhere
in the tree. The one address that is safe to write down is a **pattern**, because
`verify_manifest.py` re-checks it against the new bytes.

---

## 4. The pattern-vs-export question, and why it is not a bug

Expect every `il2cpp_*` pattern symbol to resolve to a different address than
the export of the same name. Measured on `1.1.5.1.47510`:

| shape | symbols |
|---|---|
| export is a 5 B thunk to the pattern's RVA | `il2cpp_domain_assembly_open`, `il2cpp_field_static_set_value`, `il2cpp_type_get_object` |
| export `call`s / `jmp`s the pattern target | `il2cpp_class_get_field_from_name`, `il2cpp_class_get_nested_types` |
| export reaches it indirectly at depth 2 | `il2cpp_class_from_name`, `il2cpp_class_get_method_from_name`, `il2cpp_field_static_get_value` |

The patterns resolve the **unwrapped body**; the export is a wrapper around it.
The forwarding stubs are why the indirect cases are fine:

```
sub_18033A2B0:  xor r9d, r9d ; jmp sub_180208CF0
sub_1803165B0:  xor r8d, r8d ;  jmp sub_1800E41C0
```

Each zeroes a register before jumping, and the body reads it. That is the whole
reason calling the body directly is legal — and why the call sites in
`exports.h` pass that argument explicitly, e.g. the 4-arg cast with a literal
`0` as the 4th argument to `il2cpp_class_get_method_from_name`. **If you change
a cast's arity, or drop the explicit zero, you reintroduce a real bug** and no
checker in this repo will catch it.

### 4.1 The measured 48558 shapes

Re-measured 2026-11-03 by disassembling every export entry (capstone, four-hop
limit) — do not reuse this table, re-measure it, but do reuse the *categories*:

| shape | symbol (export RVA → body RVA) |
|---|---|
| complete body at the export | `array_new` `0x5C2850`, `domain_get_assemblies` `0x5C3D40` (37 B), `field_get_value_object` `0x5C4500`, `object_new` `0x5C5A60` |
| leading `E9` tail jmp | `domain_get` `0x5C3D20`→`0x52C8C0`, `field_static_set_value` `0x5C4750`→`0x5B8EA0`, `runtime_class_init` `0x5C5B60`→`0x5BEE50`, `type_get_object` `0x5C6250`→`0x5EC9D0` |
| tail jmp at the end of a wrapper | `class_get_nested_types` `0x5C2D90`→`0x5D31F0` (+0x41) |
| direct `call` inside a wrapper | `class_get_field_from_name` `0x5C30C0`→`0x5D3030` (+0xF2), `field_static_get_value` `0x5C4700`→`0x5B8B40` (+0x37) |
| direct `call` with an argument shuffle | `class_get_method_from_name` `0x5C3350`→`0x5D30F0` (+0xFC, `xor r9d,r9d` first), `class_from_name` `0x5C2AF0`→`0x5AEE00` (+0xF9, TLS-checking wrapper) |
| arity adapter (`strlen`, then tail `E9`) | `string_new` `0x5C5BA0`→`0x574B80` (the 2-arg `_len` body) |

Two of these differ in kind from 1.1.5.1: none of these fourteen exports is an
`FF 25` thunk on this build, and `class_from_name` is a wrapper rather than the
old depth-2 indirect. That is exactly why the entry has to be re-read each time.

`ida_manifest.py` prints `cannot classify (no function bounds)` for four of the
nine pattern symbols on this build. That is a fact about the `.i64` (no function
record at that EA), **not** evidence that the export fails to reach the body —
the classification above came from disassembling the export entry itself. Do not
read a `cannot classify` column as a failure.

### 4.2 The body has to be the *same function*, not just a reachable one

A reachable body can still be the wrong one. Check each body against the one the
previous profile used, on the field it touches — an offset or guard that matches
is what distinguishes "the same function moved" from "a look-alike":

| symbol | semantic marker measured on 48558 |
|---|---|
| `class_from_name` | `cmp [rcx+0x30],0` — the image check |
| `class_get_field_from_name` | walks `[klass+0x80]` fields, count `[klass+0x124]`, stride `0x20` (`shl rax,5`) |
| `class_get_method_from_name` | `mov esi,r9d` (the flag), walks `[klass+0x98]` / `[klass+0x120]` |
| `class_get_nested_types` | first 20 of 21 bytes identical to 48484's body; the `jz` displacement moved |
| `field_static_get_value` | `mov rax,[rcx+8]; test byte [rax+8],0x40` |
| `field_static_set_value` | `cmp dword [rsi+0x18],-1` — `THREAD_STATIC_FIELD_OFFSET` |
| `runtime_class_init` | `cmp [rcx+0xE0],ebp` — the initialized flag |
| `domain_get` | lazy getter: `[rip+g_domain]`, `mov ecx,0x38; call` on miss |
| `type_get_object` | stores `rcx`, nulls `[rsp+0x38]`, then calls |

`field_static_get_value` and `field_static_set_value` are not interchangeable:
GET tests the type attribute at `[FieldInfo->type+8]`, SET tests the field's
`offset` at `+0x18` and allocates thread-static storage. Swapping them produces
a patch that validates and corrupts state at runtime.

---

## 5. Update the legacy cfg files too

The manifest does not replace `offsets.cfg`/`patterns.cfg`; both remain seeds
and a runtime fallback. After a rebuild:

- `patterns.cfg`: any pattern you replaced in §2b.
- `offsets.cfg`: any RVA you changed in §2c, **including the two
  `load_be_client_known_offset` / `run_validation_movenext_offset` slots**.

Keep the comment above each key describing the function, and keep the
"blank means use the built-in signature" convention. A key that exists in a cfg
but has no manifest symbol is an invisible dependency — `hwid_check` was one
once, invisible for its whole life.

Then confirm coverage, which should be total:

```powershell
python tools/verify/verify_manifest.py <manifest> <new-module-dir>
#   cfg offsets.cfg: 20 keys, 20 present in the manifest, 0 absent
#   cfg patterns.cfg: 15 keys, 15 present in the manifest, 0 absent
```

(Both figures re-measured 2026-11-03 against the 48558 profile. 13 was the
1.1.5.1-era `offsets.cfg` figure; it moved when the `hwid_check` and
`be_service_check` slots were given explicit values. Re-measure, don't quote.)

**What "aligned" means for a profile that bakes no il2cpp RVA.** On 48558 every
`il2cpp_*` RVA in `offsets.cfg` is deliberately **blank** — the profile resolves
those by pattern or export, so a stale address would be an unverified assertion
the runtime never needs. The eight pattern-resolver `il2cpp_*` slots in
`patterns.cfg` are filled with the manifest's patterns; the other six required
symbols (the five `export`-resolver ones plus `il2cpp_runtime_class_init`) are
absent from that file by design, because the legacy path resolves them through
`resolve_export_body` (`il2cpp_offsets.h:745-756`). Check which resolver the
manifest declares before deciding where a key belongs.

That makes `patterns.cfg` **load-bearing** on the no-profile path: the
compiled-in defaults in `il2cpp_offsets.h` are still the 48484 patterns (e.g.
`class_from_name` starts `4C 89 44 24 18`, while 48558's body starts
`48 89 5C 24 10`). A deployment that ships 48558 without the updated cfg would
resolve `domain_get` and `type_get_object` by export and leave the other six to
stale 48484-era patterns — which either fail to match or, worse, match a
look-alike. Update the cfg in the same commit as the profile, not later.

`pytest tools/tests` includes `ShippedProfileDriftTests`, which fails if the
shipped profile diverges from what the importer produces from the cfg files. Its
`KNOWN_MISSING_FROM_SHIPPED` tuple is **empty** and must stay empty.

---

## 6. Verify, in increasing strength

```powershell
# 1. schema + bytes, needs the new module dir
python tools/verify/verify_manifest.py <manifest> <new-module-dir>
#    expect: PASS <N> symbol(s) ... exit 0

# 2. the generator's own view
python tools/manifest_tool.py validate <manifest> --module-dir <new-module-dir> --strict
#    expect: Manifest validation passed, exit 0

# 3. names and call chains, needs a licensed IDA + matching .i64
python tools/verify/ida_manifest.py <manifest> <new-module-dir>
#    expect: All gates passed, exit 0

# 4. no regression in the offline suite
python -m pytest tools\tests
```

**Step 3 is the one that can tell you something is right** rather than merely
consistent. Step 1 cannot: it proves the bytes match, not that the bytes are the
right function. Two separate wrong-but-consistent states have already existed in
this repo, and both passed step 1:

- a manifest missing 2 of its symbols entirely;
- `parse_pdb.py` returning a valid RVA for the wrong method.

If step 3 reports `INPUT HASH MISMATCH`, the `.i64` is from a different build
and every name it gives you is fiction. Do not work around it — re-import the
database against the new DLL.

### 6.1 Deep audit — what to check when *you* did not derive the profile

The §6 commands are gates. Passing them proves the profile is **internally
consistent with the bytes**, which is a different claim from "correct". The
1.3.0.1.48558 profile arrived as a donation, passed every gate on the first run,
and still carried seven wrong statements in its notes and two patterns that
pointed at the wrong functions. This is the checklist that found them; run it
whenever a profile arrives from someone else, and whenever a refresh's own notes
start asserting *why* a value is right.

#### What each oracle actually proves

| question | oracle | a pass means | it still cannot answer |
|---|---|---|---|
| is this the build I think? | PE headers of **each** module | `SizeOfImage` / `pe_timestamp` / raw `.text` sha256 agree with the GameDump copy | whether the launcher will see the same build |
| is the manifest self-consistent? | `manifest_tool.py validate --strict` | schema, required symbols, resolver and pattern counts, RVA bounds | whether any value is right |
| do the bytes match the declarations? | `verify_manifest.py` | identity, whole-file-unique patterns, declared RVA **is** the pattern's hit, export names exist, cfg coverage | which function a hit is |
| what is at this RVA? | PDB (`parse_pdb.py`) or IDA `get_name(ea)` **at the exact EA** | the symbol's address equals the RVA you declared | whether the code does what its name says |
| does the export reach the body? | capstone/IDA walk from the export entry | `E9` / `FF 25` / `call` / tail `jmp` leads to the declared body | that the body is the intended function |
| is it the intended function? | body semantics vs the previous build's body (§4.2) | the field offsets, guards and strides match | runtime behaviour |
| who calls it? | xrefs, disassembly, ISIL | the expected edge exists at the expected offset | whether it is reached at runtime |
| what shape does managed code expect? | `dump.cs` + `script.json` | field offsets, method names and signatures line up | anything on another build — both files are per-build |

#### The checks, in the order that makes a failure cheap

1. **Identity, module by module.** Between 1.3.0.0.48484 and 1.3.0.1.48558,
   `GameAssembly.dll` changed in full (127,672,320 vs 108,625,920 bytes) while
   `UnityPlayer.dll` did not change at all. So `be_service_check` carried over
   *in place* and every GameAssembly address was re-derived. Never infer one
   module's identity from the other's; that is why the launcher gate is per
   module.
2. **Treat every sentence in `provenance.notes` as an unfalsified hypothesis.**
   A note is a dated claim, not evidence. The 48558 notes asserted that no
   48558 PDB or dump.cs existed (both existed, and were the confirming oracles);
   that the BattlEye calls were "compiled out" (all three are present); that a
   pattern was "28 tokens" (32); and that `0x35780` was the string body (it is
   mid-function on this build). Every one of those reads like provenance.
3. **Pattern hit must equal the declared address, and both must be a function
   start.** `verify_manifest.py` prints a `NOTE` when a pattern and the export
   of the same name disagree — that is expected for il2cpp (§4) — but a
   *declared RVA* that is not the pattern's hit is a defect, and a function
   symbol whose RVA is not in `.pdata` needs an explanation (`hwid_check` is a
   call instruction; that is the only sanctioned exception).
4. **Name lookups must be at the exact EA.** A nearest-symbol search is not a
   name lookup: it returns the *enclosing* function for an address inside one
   (correct context, wrong identity) and can return a symbol *after* the address
   at all (which reads like a name if you do not check direction — that is how
   `0x35780` was mis-identified). Use IDA `get_name(ea)` or an exact
   `segment:offset` match in the PDB.
5. **Walk every export to its body, then check the body's semantics** — §4.1
   and §4.2. "The export reaches it" is necessary, not sufficient; a wrapper can
   call the wrong body.
6. **Measure call edges starting from an address you actually have.** On 48558:
   `RunValidation` stub `0xA445C0` → `AsyncTaskMethodBuilder.Start<stateMachine>`
   at `+0x1F2`; that body calls `MoveNext` at `+0xCE`; `MoveNext` calls
   `BEClient.Update` `+0x15A`, `BEClient.Stop` `+0x208`, `BEClient.Start`
   `+0x3C7`; `BEClient.Start` calls `CreateInstance` `+0x1EE` and `Init`
   `+0x25E`. **An absence claim is not evidence.** The donation's first pass
   concluded the BattlEye calls had been compiled out; a reverse scan cannot
   find a call to an address you do not have, and `Start`'s address was the one
   it did not have.
7. **Name every unique hit, not just the ones you declared.** A pattern that is
   unique, whose RVA is in range, and whose first bytes look like a prologue can
   still be an unrelated function. 48558 produced three of these:

   | candidate | what it really is |
   |---|---|
   | `0x4488AC0`, old `be_client_start` pattern's single hit | `System.Runtime.Remoting.Lifetime.Lease.ProcessSponsorResponse(object,bool)` — instance method, zero callers. Real `BEClient.Start` is `0x678AF0` |
   | `0x1DB3C20`, old 13-byte `type_get_object` pattern | `TransformTools.Random(Vector2Int,bool)` — 2-arg, `test dl,dl`; the real body `0x5EC9D0` has a different 4th instruction |
   | `0xC04740`, a body-shape candidate for `be_client_init` | a voxel-particle `AppendVoxels` method |

   The name comes from `dump.cs`/`script.json` at the exact address; the
   disproof is usually an argument count, a return shape, or a call xref.
8. **Use `dump.cs` for layout, never for ordinal names.** The 48558
   `<RunValidation>::MoveNext` layout — `state@0`, `builder@8`, `this@0x20`,
   `logDelegate@0x28`, `isLogLevelEnabled@0x30`, `framesLeft@0x38`,
   `awaiter@0x3C` — is what confirms the static analysis picked the right state
   machine, and the literal `0xA` stored into `framesLeft` is what rules out
   the `JsonTextReader` decoy. But `d__NN` is declaration order and `script.json`
   addresses are per-build; use them to check this build, not to name in prose.
9. **Check the launcher's patch budget.** `remote_bytes_match` reads exactly
   `PATCH_WINDOW = 48` bytes at the declared RVA and byte-compares the pattern
   against them, one window byte per pattern token — wildcards included. A
   pattern longer than 48 tokens can never match, and a short one only validates
   a prefix. On 48558 the GameAssembly patch targets are 30–40 tokens (longest
   `be_client_start`, 40), `hwid_check` is 32, and `be_service_check` is 23.
   `hwid_check` is then overwritten with `xor rax,rax; nop; nop` — a 5-byte
   write, which only makes sense at the `E8` call instruction and nowhere else.
10. **Compare the packaged copy to the committed copy byte-for-byte** — §6.2.
    The build tree is the artefact that ships; the repo file is not.
11. **Reproduce the profile from its seed.** A fresh `import` against the
    aligned cfg files must emit the same 21 names with zero warnings
    (measured 2026-11-03). `ShippedProfileDriftTests` pins the shipped profile's
    shape against the importer; its `KNOWN_MISSING_FROM_SHIPPED` tuple is empty
    and must stay empty.
12. **Run the negative controls** (§7) before believing any of the above.

#### What the 48558 audit changed

| defect in the donation | what it would have cost |
|---|---|
| notes claimed no 48558 PDB or dump.cs existed | would have justified carrying unverified RVAs and skipping the name check; both files existed and were used |
| `load_be_client` note said "static analysis, not carried" and named nothing | uncheckable by the next reader; now names the PDB symbols and RVAs |
| the old `type_get_object` hit called `Vector2Int.Random` | wrong class; it is `TransformTools.Random(Vector2Int,bool)` |
| `hwid_check` note: "32-byte pattern", "1.2.5 +0x153", "28 tokens" | wrong unit, wrong build's offset, wrong count (32 tokens) |
| `string_new` note pointed at `0x35780` as the two-arg body | `0x35780` is mid-function on 48558; the two-arg body is `0x574B80` |
| `load_be_client` source said "no 48558 PDB exists" while the RVA was PDB-confirmed | contradicts itself; the source of a value must be the one that produced it |
| a CAVEAT claimed the `BEClient.Start/Update/Stop` calls were compiled out | all three are in `MoveNext`; the earlier scan lacked `Start`'s address |

None of those is reachable by a byte checker. All of them are reachable by
asking "what would prove this sentence false?" and then running that.

### 6.2 The packaging check

The manifest is data, and CMake treats `configure_file()` input as a template.
Without `COPYONLY`, every `@...@` pair is read as a variable reference and
replaced with the empty string, so a note containing
`state@0x0/builder@0x8/this@0x20/...` ships as `state0x8/this0x28/...`. The
deployed profile then differs from the committed one while both parse and both
validate — the corruption is only in prose, which is why nothing failed.

The 48558 rebuild caught it by hashing the generated file against the repo copy.
Fixed by `COPYONLY` on all three copies (`TarkovAddons`, `TarkovLauncherBypass`,
`TarkovLauncherEntrypoint/vk_swiftshader`), and pinned by
`test_profile_path.py`:

```powershell
python -m pytest tools\tests\test_profile_path.py -q
# one test asserts every configure_file of a manifest carries COPYONLY;
# another globs build/ and out/ and compares each generated copy to the
# repo file byte for byte. Negative-controlled by removing COPYONLY.
```

A second trap in the same area: the profile list is enumerated with
`file(GLOB ... CONFIGURE_DEPENDS)`. Without `CONFIGURE_DEPENDS`, a new profile
directory is silently not built until something else forces a reconfigure.

---

## 7. Negative controls: confirm the checks can fail

A green run is only evidence if the same command goes red on a known-bad input.
Before trusting any of this on a new build, spend two minutes:

```powershell
# move one RVA off its pattern -- must fail
python tools/manifest_tool.py update-rvas <copy> --rvas <file with one wrong RVA>
python tools/verify/verify_manifest.py <copy> <module-dir>   # expect exit 1

# corrupt the module hash -- must fail
python tools/verify/verify_manifest.py <corrupted copy> <module-dir>  # expect exit 1

# point it at nothing -- must exit 2, NOT 0
python tools/verify/ida_manifest.py <manifest> <nonexistent-dir>  # expect exit 2
```

If any of those passes, the checker is broken, not the manifest. This is not
hypothetical caution: during this work a negative control of mine **failed to
fire**, and the cause was a vacuous control rather than a tool bug — it had
cleared `patterns[]` *and* moved the RVA, and `resolution_order:
["pattern","export"]` never consults an RVA at all, so the tamper was inert. A
control that cannot fail is worse than none.

---

## 8. Order of operations, condensed

1. obtain the new DLLs; check the PDB/dump.cs directory matches, then hash
   **each** module separately — one can be unchanged while the other is not
2. write the new `modules` identity (`SizeOfImage`, timestamp, `.text` hash)
3. `export` symbols — verify the names still exist (5 declared on 48558; add
   `il2cpp_runtime_class_init` if the manifest resolves it by export), then
   classify each entry as body / thunk / wrapper / adapter (§4.1)
4. `pattern` symbols — re-scan, confirm unique **and** that the hit is the
   intended function, not merely the only match (§6.1 step 7)
5. `native` RVA symbols — 6 of them; re-derive **by name** from the PDB, then
   `update-rvas`; `hwid_check` is a call site and keeps its pattern
6. re-derive the `il2cpp_*` arity casts in `exports.h` if any wrapper changed
7. update `offsets.cfg` / `patterns.cfg`; confirm 0 absent
8. `verify_manifest.py` → `validate --strict` → `ida_manifest.py` → `pytest`
9. for a profile you did not derive, run §6.1 in full; then the negative
   controls (§7)
10. commit, then `deploy.py build`, `build_diag.py`, install, and launch through
    `BsgLauncher.exe`

Steps 3→5 are ordered most-stable-first on purpose. Doing the RVA-dependent work
first and the name-based work last means a mistake in the hard part does not
invalidate the easy part.

---

## Worked example — the 1.2.0.0.47888 refresh, as executed 2026-10-06/07

The run above, written down so the next update is a checklist rather than a
re-derivation. Commit chain: `f0ba59d71` (seed, unverified) → `54c6b683b`
(fix + verification) → `d2861e494` (cfg alignment) → `7dd4017c1` (deploy
newest-only). Every command below was run from the repo root.

**Materials.** `TarkovAddons/GameDump/120047888/` held everything in one
directory — both DLLs, `GameAssembly.pdb`, and both `.i64` files — unlike
1.1.5.1, whose dump and PDB lived in two differently-numbered directories.
**No ISIL tree existed for the new build** at the time (the 1.1.5.1 tree had
just been removed as stale), and that turned out not to matter: `import` works
without `--isil-root`; it only affects provenance. One prerequisite that *does*
bite: `parse_pdb.py` needs `pip install purelypdb`.

**1 — Seed the profile.** Import from the legacy cfg, RVAs cleared, identity
checked against the new dump:

```powershell
python tools/manifest_tool.py import `
  --offsets TarkovAddons/offsets.cfg `
  --patterns TarkovAddons/patterns.cfg `
  --clear-rvas `
  --module-dir TarkovAddons/GameDump/120047888 `
  --output compatibility/profiles/1.2.0.0.47888/manifest.json
```

This yields 21 symbols at `unverified`. Without `--isil-root`, nothing detects
the build for you — pass `--game-version 1.2.0.0.47888` (the profile id
derives from it as `eft-<version>`) or set the `profile` block by hand after
the import. (As it happened, the seed also carried
three PDB-derived RVAs from an earlier in-progress attempt — that history is
not part of the procedure; a clean import starts with every RVA null.)

**2 — Re-derive native RVAs from the PDB, by name.** First update
`tools/parse_pdb.py`'s `SYMBOL_PATTERNS` for the new PDB, *then* run it — the
matcher details are in the file's comments and cost real time here:

```powershell
pip install purelypdb
python tools/parse_pdb.py "TarkovAddons\GameDump\120047888\GameAssembly.pdb" --output rvas.json
python tools/manifest_tool.py update-rvas `
  compatibility/profiles/1.2.0.0.47888/manifest.json --rvas rvas.json --source pdb
```

- The 1.2.0 PDB changed notation: `$$` as the member separator and
  dot-nested types (`.<RunValidation>d__10`). The matcher normalizes both
  generations, so one pattern set serves both.
- **The decoy.** The stale `("BEClient", "CreateInstance")` entry bound
  `load_be_client` to `0x18D0F70` — on this build `CreateInstance` is a *real
  method* with no call edge to `MoveNext`, so patching it leaves `BEClient.Start`
  called and the bypass inert. Correct binding: `("RunValidation", "Start")`,
  which the 1.2.0 PDB names explicitly → `0x40B2290`. Three oracles agreed
  (PDB name, unique pattern, IDA call edge to `MoveNext` at `+0x85`).
- If the tool prints `AMBIGUOUS`, fix the pattern — never take the first hit.

**3 — The symbols no PDB names.** Hand-write `rvas_scan.json` (three entries)
and inject it the same way, with an honest source label:

```json
{ "be_service_check": "0x491E60",
  "hwid_check": "0x3B86B93",
  "load_be_client_known_offset": "0x40B2290" }
```

```powershell
python tools/manifest_tool.py update-rvas `
  compatibility/profiles/1.2.0.0.47888/manifest.json `
  --rvas rvas_scan.json --source pattern-scan
```

Where the values come from: `be_service_check` by unique pattern scan on
`UnityPlayer.dll` (it ships no PDB); `hwid_check` by unique scan on
`GameAssembly.dll` (it is a call site — §2d — so no PDB name exists even in
principle); `load_be_client_known_offset` is `offsets.cfg`'s second name for
`load_be_client`'s address — one address, two symbols, both must exist so
`update-rvas` can address either.

**4 — Restore per-symbol shape by hand.** `update-rvas` writes only `rva` and
`source`; the importer emits degraded shape. For each native symbol, set
`resolver: native`, `resolution_order: ["native", "pattern"]`,
`fallback: "pattern"`, `kind: "function"` (the `_offset`-suffix heuristic will
otherwise call it data), a `notes` string naming the PDB symbol, then the
`provenance` block and `status: "validated"`. The 1.1.5.1 profile is the
reference shape — diff against it.

**5 — Verify, in the §6 order.** All three passed on the first honest attempt:

```powershell
python tools/verify/verify_manifest.py compatibility/profiles/1.2.0.0.47888/manifest.json TarkovAddons/GameDump/120047888
#    PASS 21 symbol(s), exit 0        (note: POSITIONAL args, no --module-dir)
python tools/manifest_tool.py validate compatibility/profiles/1.2.0.0.47888/manifest.json --module-dir TarkovAddons/GameDump/120047888 --strict
python tools/verify/ida_manifest.py compatibility/profiles/1.2.0.0.47888/manifest.json TarkovAddons/GameDump/120047888
#    All gates passed                 (names confirmed every symbol)
```

Plus the three §7 negative controls (all fired) and a fresh-import
cross-check: re-running step 1 into a scratch file after the cfg alignment
emitted the same 21 names, `status=validated`, zero warnings.

**6 — cfg alignment, commit, build, launch.** Fill `offsets.cfg`/`patterns.cfg`
with the new values (§5), commit, `build.ps1`, install, launch through
`BsgLauncher.exe`. The proof the profile loaded, from
`tarkovaddons_log.txt`:

```
IL2CPP compatibility profile loaded: eft-1.2.0.0.47888 (1.2.0.0.47888) from ...\ta\compatibility\profiles\1.2.0.0.47888\manifest.json
IL2CPP API Loaded via compatibility profile
```

**7 — Deploy only the newest profile.** `tools/deploy.py` (since `7dd4017c1`)
ships exactly the newest version-named profile directory and prunes stale ones
from the install on `install`. Reason: the launcher-side selector
(`TarkovLauncherBypass/util/compat_profile.cpp`) ranks by `status` and breaks
ties by first-encountered — directory enumeration order, which is alphabetical,
so the *oldest* wins a tie. `UnityPlayer.dll` was **byte-identical** between
1.1.5.1 and 1.2.0, so both profiles matched the launcher's out-of-process
anchor and only that ranking decided. Today `validated` beats `staged` by luck
of the current statuses; shipping one profile removes the question.

**What differed from this runbook's 1.1.5.1-era assumptions** — read this list
before the next build:

- `load_be_client`'s address **is PDB-named on 1.2.0** (the 1.1.5.1 trap "no
  PDB symbol, derive from dump.cs/ISIL/IDA" no longer applies), and a real
  `CreateInstance` method now exists to be wrongly bound.
- `UnityPlayer.dll` can be byte-identical across builds — never assume the
  launcher anchor distinguishes two profiles.
- The dump layout (one directory vs two) and the PDB's naming conventions both
  changed between these two builds; nothing enforces either. Check, don't
  assume.
- `il2cpp_*` needed **zero work**: all 8 patterns still unique, all 6 export
  names still present — only addresses moved. Expect this to be the common
  case; do not start by re-deriving them.

---

## `load_be_client` — the name is wrong, the patch is not

A known, deliberately-unfixed naming defect, documented so the next person does
not "fix" it without a live launch. Read this before touching `0xEE2660`.

> **1.2.0.0.47888 update (2026-10-06).** The addresses moved but every
> conclusion held: `load_be_client` / `load_be_client_known_offset` →
> `0x40B2290`, `run_validation_movenext_offset` → `0x237F900`, and
> `BEClient.Start`/`Init` → `0x1F62400`/`0x1EABFE0`. Two facts *changed*:
> the 1.2.0 PDB names the generic instantiation explicitly (so the "no PDB
> symbol" trap below no longer applies — but a real `CreateInstance` method
> at `0x18D0F70` now exists as a decoy, see the worked example), and the
> launcher consumes the manifest directly (`disabler.cpp` patches this
> symbol by name). Everything below is the 1.1.5.1.47510 analysis.

**What the address is.** `sub_180EE2660`, a 192-byte function. `dump.cs` places
`AsyncTaskMethodBuilder.Start<AnticheatValidationOperation.<RunValidation>d__NN>`
there, and the ISIL call site shows `rcx=builder`, `rdx=stateMachine`, which is
that signature. It is **not** `RunValidation`'s entry point, and there is no
`BattlEye.BEClient::CreateInstance` anywhere in the game — that name came from
`CreateInstanceResult`, the *return type* of `BEClient::Start`.

**Why two manifest symbols carry one RVA.** `load_be_client` and
`load_be_client_known_offset` are both `0xEE2660`. Not a duplicate:
`offsets.cfg` documents the address as `load_be_client_known_offset`, and
`disabler.cpp:83` patches the manifest symbol `load_be_client`. Both names must
exist so `update-rvas` can address either.

**The name is a description of the effect, and it is accurate — do not "fix" it.**
The chain, all four links verified:

```
RunValidation()                    ISIL AnticheatValidationOperation.txt
  → 0xEE2660                       the Start<stateMachine> + get_Task pair
    → MoveNext()                   0x1B76260 = run_validation_movenext_offset
      → BEClient.Start(...)        ISIL ..._RunValidation_d__10.txt instr 112
      → BEClient.Update()          instr 347
      → BEClient.Stop()            instr 388
```

`BEClient.Start` is called with the game version string
(`"Escape from Tarkov 1.1.5.1.47510"`) and returns `CreateInstanceResult`, which
is where that name comes from — it is `Start`'s *return type*, not a
`CreateInstance` method. Patching `0xEE2660` with `ret` means `MoveNext` never
runs, so `BEClient.Start` is never called: the function's job *is* to load
BEClient. The symbol is named for what it does.

**Why renaming would still be a mistake.** `disabler.cpp:83` selects the patch
target *by name*, and `disabler.cpp:297` repeats those names in the error an
operator sees when nothing patched:

```
the manifest must declare an RVA and a validation pattern for each of
load_be_client, be_client_start and be_client_init
```

Renaming the manifest symbol changes what the launcher patches unless
`disabler.cpp` changes in the same commit. Since the existing name is correct,
there is no reason to.

**On the three call sites.** `sub_180EE2660` is the shared body of the generic
`AsyncTaskMethodBuilder.Start<TStateMachine>`, and it has three callers:

| call site | shape |
|---|---|
| `0x1801c8fe4` | `add rcx, 10h ; jmp` — a 9-byte instantiation thunk |
| `0x182a15061` | `call`, from a 1424-byte function |
| `0x183fd5689` | `call`, from a 271-byte function |

All three pass `r8 = qword_185B6B270` — the same method-table slot — with the
state machine in `rdx` and the builder in `rcx`, then call `sub_183838430`
(`get_Task`) afterwards. So these are the same instantiation `RunValidation`
uses, not unrelated async methods: an earlier note here claimed the patch would
"skip every state machine in the game", and that was wrong. It reaches the
`Start` body for this builder layout.

Whether a *live* launch reaches it from any path other than `RunValidation` is
the only remaining open question, and it is a runtime question. `Start` returns
`void` and the real epilogue at `0x180ee270f` does not set `rax`, so the bare
`ret` is safe in the sense that matters — nothing reads a return value.

**Do not** "correct" the address to something that looks more like RunValidation.
`RunValidation`'s own body is `run_validation_movenext_offset` = `0x1B76260`,
a separate symbol the launcher does not patch — patching *that* instead would
skip `MoveNext` while leaving `Start` to initialise the builder, which is a
different and untested behaviour.

---

## Traps that have already cost time

- **`inf_get_start_ea()` is not the image base.** It returned `0x180519F18`
  against a true `0x180000000`, putting every lookup in the wrong segment and
  reporting `<unnamed>` for all 21 symbols — indistinguishable from "IDA has no
  names". Use `ida_nalt.get_imagebase()`.
- **Both RVAs fit inside *both* modules.** `SizeOfImage` cannot decide which
  module a symbol belongs to. Only reading the bytes can: in `UnityPlayer.dll`,
  `0x1B76260` is relocation data and `0xEE2660` is mid-function.
- **Executable ranges are not named `.text`.** This database splits code across
  `.text` and a segment literally called `il2cpp`. Test IDA's permission bit,
  not the name.
- **A unique byte sequence does not name a function.** That is all step 1 can
  prove.
- **`load_be_client` and `load_be_client_known_offset` are the same address**
  (`0xEE2660`) under two names. Not a duplicate — one is the manifest's name for
  the launcher patch target, the other is `offsets.cfg`'s. Both must exist so
  `update-rvas` can address either. See the `load_be_client` section above before
  touching it: the patch reaches **three** call sites, not one.
- **`0xEE2660` has no PDB symbol — on 1.1.5.1.** It is a compiler-emitted
  generic instantiation, so on that build its identity came from `dump.cs`,
  the ISIL call site and IDA. **1.2.0 changed this:** the PDB names it
  explicitly (`AsyncTaskMethodBuilder$$Start<...<RunValidation>d__10>`), and
  in the same breath made `BattlEye.BEClient$$CreateInstance` a *real method*
  at `0x18D0F70` — which the old `("BEClient","CreateInstance")` pattern
  happily bound. A correct-looking PDB answer can still be the wrong function;
  check the call edge.
- **A `MoveNext` pattern must name the nested type.** `MoveNext` appears 10231
  times in this PDB and 852 of 2069 classes have more than one. `+<RunValidation>`
  carries the specificity.
- **`update-rvas` exit 0 used to mean "possibly wrong".** It no longer does.
- **`import` always writes its output file**, even when validation fails. Never
  promote a failing profile by hand-editing `status`.
- **A nearest-symbol lookup is not a name lookup.** It returns the enclosing
  function for an address inside one (right context, wrong identity), and can
  return a symbol *after* the address when nothing precedes it — which reads as
  a name unless you check the direction. On 48558, `0x35780` has no function
  entry at or below it, which is what makes it "mid-function" rather than
  "`il2cpp_string_new_len`". Look up the exact EA.
- **Never carry an address between builds.** `0x35780` was the complete 1-arg
  `il2cpp_string_new` body on 48484 and is mid-function on 48558, whose two-arg
  body is `0x574B80`. `load_be_client` has been `0xEE2660`, `0x40B2290` and
  `0x29F63A0` on three consecutive builds. Carry the *procedure*, not the value.
- **"No PDB exists" is a claim to verify, not a reason to skip the check.** The
  48558 notes said no PDB or dump.cs existed for the build; both did, and were
  the oracles that caught two wrong patterns. The shortcut that claim justified
  (carrying static-analysis RVAs) is exactly the work that went unaudited.
- **A subtractive call-site scan can miss direct calls.** It can only find calls
  to an address you already have. A "the call was compiled out" conclusion built
  on one is an absence claim, not evidence — the 48558 `<RunValidation>::MoveNext`
  does call `BEClient.Start/Update/Stop`, and the earlier scan missed all three
  because `Start`'s address was unknown.
- **A unique pattern is not a correct pattern.** Three 48558 candidates matched
  exactly once and were unrelated functions (`Lease.ProcessSponsorResponse`,
  `TransformTools.Random`, a voxel `AppendVoxels`). Name every hit at its exact
  address before trusting it — §6.1 step 7.
- **Pattern length is counted in tokens, one window byte each.** The launcher
  reads 48 bytes and consumes one per token, wildcard or hex, so 40 tokens fits
  and 49 can never match. `32-byte` and `32-token` are the same number only
  because every token here is one byte — do not count characters.
- **`ida_manifest.py`'s `cannot classify (no function bounds)` is not a
  failure.** It means the `.i64` had no function record at that EA; the export
  may still jump or call straight to the body, which is what the disassembly
  walk in §4.1 shows.
- **`configure_file()` is a template engine unless told otherwise.** A note
  containing `@VAR@`-shaped text is silently rewritten in the *packaged* copy;
  both copies still parse and validate. `COPYONLY` is mandatory — §6.2.
