# Freed-class UAF / memory-reuse status

Status of the "types-inflation" / freed-generic-class corruption hunt, recorded
2026-12-10 (build 1.3.5.1.48982, Unity 6000.5.7).

## The bug

A freed inflated generic class (a `klass`/`gclass` in the Boehm metadata region,
logged `class_region=boehm-heap`) is read through a stale reference. Its
`klassIndex`/`byvalTypeIndex`/`declaringTypeIndex` fields have been overwritten
by the next allocation's bytes, so the stale read produces an out-of-bounds
`types[garbage_index]` deref. Manifestations: `types-inflation` skip,
`crash probe` case=18 (`garbage-byval-type-deref-fromtypedef` at
`GameAssembly+0x5FD644`), and the case 1/2/3/5/6/7 family.

## What is now established

1. **The recycler is the backend URL's UTF-8 bytes.** `EFT.ClientBackend<T>`
   builds `https://<host>/client/<endpoint>` via
   `String.Concat(BackendUrls.Main, "/client/…")` and hands it to
   `UnityWebRequest.set_url`; the UTF-8 byte buffer is what recycles the freed
   block. The fragments resolve as:
   - `rcx="Core"` + `xmm0="Coreinci"` = the freed typeDef's adjacent index
     fields (`byvalTypeIndex` "Core" + `declaringTypeIndex` "inci"), not a string.
   - `xmm1="e.Coate.Coreinci"` / `xmm5="rkov.ru/client/l"` = the URL bytes
     (`…escapefromtarkov.ru/client/languages|locale|locations…`).
   - `"e.Coated.Coreincident"` does not exist anywhere — it is field bytes.

2. **"Null the data" in `GenericClass::CreateClass` does not apply.** CreateClass
   makes exactly one allocation (the `klass`, `0x138 + 16*vtable_count`), fully
   calloc-zeroed by `MetadataCalloc`, and writes `byval_arg`/`this_arg`
   deterministically. `Il2CppGenericClass` has no `data` field; the type-argument
   array is `Il2CppGenericInst::type_argv`, allocated in
   `MetadataCache::GetGenericInst`. The clobbered bytes live in the
   `Il2CppTypeDefinition` metadata record, which CreateClass neither allocates
   nor writes.

3. **`TA_GC_STRESS` is NOT the trigger.** The corruption reproduces with
   `TA_GC_STRESS=0` (pid=2696 session had no forced-GC line).

4. **The vanilla game does not crash**, so this is not a vanilla UAF "everyone
   hits". The corruption is mod-induced (see open questions).

## Instrumentation now in place (all committed)

- **Allocator attribution** — `MetadataCalloc` (0x635030) is MidHooked
  (`il2cpp/class_init_observe.h`); `il2cpp/class_init_ledger.h` keeps a 65536-entry
  ring of (addr, caller) = 1 MiB, plus the bump region base/size so `when` is
  derived as `victim - base` (answerable for all 68k+ allocations, no eviction).
  Match line: `boehm-alloc match: victim=.. offset=.. (alloc#~<gen>) caller=GameAssembly+0x..|evicted`.
- **Fragment decode** — `types-inflation` skip logs the raw index bytes
  (`0x100062; ascii="b......."; utf16="b..."`).
- **Negative control** — `TA_DISABLE_META_OBSERVE=1` no-ops the
  `MetadataCalloc`/`CreateClass` listeners and the `Class::Init`/`FromIl2CppType`
  mailbox pushes, keeping the safety guards on, for a bare-mod A/B.

## Open questions

1. **Observer vs functional.** Does the mod's instrumentation (hooks + ring
   latency + forced GC) disturb the game's memory/timing enough to line up the
   freed-generic window with the URL allocation, or does the mod's functional
   behavior (manual-map, `Class::Init`, a non-cached inflation path) reach the
   latent UAF? Decided by the `TA_DISABLE_META_OBSERVE=1` negative control:
   corruption gone → observer; persists → functional.

2. **Who creates the freed class?** The `boehm-alloc match` caller on the next
   crash answers this (mod-reachable vs game-only inflation site).

3. **Why does the vanilla never free the inflated generics?** Likely cached/pinned
   by `MetadataCache::GetGenericInstanceType`; if the mod produces unpinned
   inflations (a non-cached `MakeGenericType`/`GetGenericInstanceType` path),
   that is the amplifier, independent of the observers.

## Long-term direction (if the observer hypothesis holds)

Rework the entryway from hooks + managed calls (`safetyhook` trampolines,
`call_or<…>("get_Player")`, `Class::Init` listener) toward pure memory r/w
(direct field access at offsets, no code rewrite, no managed call). This is a
large rework and is post-A/B, not started.

## Step 0 (instrumentation fixes, 2026-12-11, commit ba15f00ae)

Done before the A/B, because the attribution instrument answered nothing and
the A/B metric was unmeasurable:

- **Region history.** Bump-region opens now live in a 16384-entry history ring
  (`il2cpp/class_init_ledger.h`) instead of a single base/size/gen slot. The
  slot was overwritten on every region open, so any victim from an older
  region produced `boehm-alloc match: no match` — 0 hits / 9 no-match in the
  pid 20252/20852 sessions (2026-12-10 log). Offset + generation now come
  from the region containing the victim.
- **Size + ours restored.** Boehm ring entries carry allocation size (from
  `rdi` at the MetadataCalloc hook) and the mod-initiated bit
  (`g_our_managed_call_depth > 0` at record time), 24 B/entry. Find prefers
  the allocation containing the victim (`match=exact`/`inside`) over the
  fuzzy newest-first fallback, which misnames callers in a bump heap.
  CreateClass ring likewise carries `ours` and prefers exact klass base.
- **Skip counters.** The types-inflation guard's once-per-site latches are
  now per-site counters; each skip line logs the 1st skip and every 1000th
  with `skip_total=` appended. The A/B outcome metric is total skips (+
  case 18 count), not crash/no-crash — the guards stay on in both arms.

Verification: new harness case `tools/harness/test_class_init_ledger.cpp`
(46 native cases; counts updated from `test_doc_counts`). Mutating the
containing pass and the create-ring exact pass each flip it red on the
named properties. Full `run_windows.bat`: new case passes;
`il2cpp_call_abi` LNK2019 (logger/Profile stubs) is pre-existing — its
sources are untouched by this change and include none of the edited
headers. `pytest tools/tests`: 1590 passed, 9 skipped. Full Prod build
after the commit: exit 0, and a forced recompile of the affected TUs shows
0 warnings / 0 errors.

Next: Step 1 baseline run (observer-on, `TA_DUMP_HTTP_WIRE=1` in
`tarkovaddons_debug.cfg` for `set_url` timestamps) on the raid route, then
Step 2 Tier-A A/B (`TA_DISABLE_META_OBSERVE=1`), >=3 runs/arm, comparing
`skip_total` sums and case-18 counts. Pre-registered reads: Tier-A clean ->
ring/midhook/mailbox latency is the trigger; Tier-A dirty -> Tier-B (also
skip `hk_class_init`/`hk_class_from_type`/type-clobber-probe installs);
Tier-B dirty -> functional path, hunt unpinned inflations at CreateClass
birth records.

## Update 2026-12-15b: fault moved to 0x5D9010; loop-range catch + attribution depth

Pid 25492 (log saved `tarkovaddons_log_2026-12-15_204937_pid25492.txt`):
same skips/case 18, but the `0x5D8FA8` garbage read landed mapped (guard
passed it, no skip line), and the fatal moved downstream to `0x5D9010`
(`mov r8,[rax+rcx*8]`, types-index load; rcx sign-extended garbage tagged
dword, fault = types_base + index*8 wrapped). Folded into case 12 with the
game's own index==-1 continuation (r8=0, continue `0x5D9014`), a proactive
guard site validating the index at `0x5D9010`, and a loop-range VEH catch
(any READ fault in `[0x5D8F50,0x5D9095)` takes the loop-exit rejoin) so the
rest of the loop body (`0x5D8FBB`…`0x5D905F`) cannot kill one site per run.

Attribution depth, measured: CreateClass births reached 65,792 by 20:46 in
pid 25492 (the old "handful per boot" comment was wrong), evicting both the
256-entry create ring and the 65536-entry boehm ring many times over. Create
ring raised to 131072 entries; guard skip path now also emits the create-ring
line; both no-match lines print eviction counters (boehm: allocs+regions,
create: births) so the next no-match distinguishes eviction from a
pre-listener birth from the numbers alone.

## Update 2026-12-15c: loop-range catch fired; downstream 0x8; start rings at be_stage

Pid 6524 (log saved `tarkovaddons_log_2026-12-15_213432_pid6524.txt`): the
`0x5D9010` garbage read landed mapped (guard passed it), loop-range VEH catch
fired live at `0x5D905F`, process survived the field-build loop, then died
downstream in SetupFields' caller chain at `0x667D8B` (`mov edx,[rbx+8]`,
rbx=0, READ 0x8): the loop-exit return's calloc-zeroed trailing entries pass
null type pointers onward. Counters: allocs=1758839 (boehm ring evicted ~27x),
births=69810 (create ring complete yet victim absent -> not CreateClass-born
after listener), regions=2211 (all remembered yet victim in none -> born in
the ~3 s window before the old late listener install, or not MetadataCalloc).

Fixes: case-12 loop-exit continuations (VEH + guard) now zero the klass
field_count word `[r14+0x124]` so downstream walks skip the zeroed tail;
new case 19 pins `0x667D8B` (return-null via the helper's own `0x667DA2`);
boehm ring 65536 -> 262144 entries (6 MiB, recent-window attribution);
MetadataCalloc + CreateClass listeners now start at the be_stage
decrypt-ready callback (pre-init resolution via `code_body_rva_pre_init`
fallback), so the boot decrypt burst is recorded from the first allocation
the hook can see. The victim class itself remains the Tier-A/B question.

## Update 2026-12-15d: be_stage start crashed in Zydis; addr() base guard

First launch with the be_stage start (pid 16776) died instantly in our own
DLL at `TarkovAddons+0xD1A0A` (`ZydisCollectOptionalPrefixes+0x4A`, READ
`0x635083` absolute): the decrypt-ready callback sets the decrypt flag, then
installs listeners; `unity6_body::addr()` with `module_base` still null
returned the bare fallback RVA `0x635030` as a pointer, the gate passed it
(flag set), and safetyhook's disassembler read absolute `0x635083`.
Fix: `addr()` returns 0 when `module_base` is null (pre-init callers use
`code_body_rva_pre_init`, which the listener installers already fall back
to). Early start itself is sound; the combination flag-set + base-unset was
the bug. Log saved `tarkovaddons_log_2026-12-15_223506_pid16776.txt`.

## Update 2026-12-15e: be_stage callback install reverted (boot hang)

With the addr() guard in, the next launch (pid 21964) hung instead: both
listeners logged installed at decrypt-ready (+1.6 s, be_stage thread), then
nothing — init thread never reached crash-probe arming. The callback fires
at head-section decrypt while the deep-.text hook sites are still ciphertext
(staged decrypt) and the init thread is concurrently inside
crash_probe::install(); installing MidHooks from the be_stage thread in that
window stalls boot. Reverted to init()-time installs (proven path); the
addr() guard and enlarged rings stay. A future early start needs per-symbol
plaintext polling on a dedicated thread, off the be_stage thread entirely.

## Update 2026-12-15: Step 1 baseline crash at 0x5D8FA8, folded into case 12

Step 1 baseline (observer-on, cfg normalized, `TA_GC_STRESS=0`, saved log
`tarkovaddons_log_2026-12-15_202618_pid17908.txt`): raid-load materialization
reproduced the family — byval_arg/parent/declaring skips on one klass
(backend-URL fragments, `skip_total=1` each), case 18 and case 7 caught and
repaired, then a FATAL uncaught READ at `GameAssembly+0x5D8FA8`
(`movsxd r12,[rcx+rax]`, SetupFields field-build loop, helper entered
`0x5D8EA0`; fault = rcx+rax exactly, rcx a garbage offset from `[r10+0x90]`).
Step 0 attribution worked for the fatal victim (inside a 933 KB game-only
MetadataCalloc, caller `0x5D8EF8`, `ours=0`, gen 2107 — which also showed the
1024-entry region history too small, raised to 16384 above); the
types-inflation victim still unmatched (pre-listener birth or ring eviction).

Coverage added, closest-match fold into case 12 (`garbage-fields-type-read`):
classify pins `0x5D8FA8` beside `0x5D899F`; continuation selects per-site
rejoin — the field-build function's loop-exit restore block `0x5D9095`
(callee-saved restored from entry stack slots, returns the calloc base;
NOT case 12's `0x5D8DC1`, a different frame). A proactive guard MidHook at
the same site (`hk_field_build_load`) validates rcx+rax before the load and
jumps to the same loop exit. Harness `test_freed_type_classifier` pins both
sites (mutation of the fold flips the two new assertions red). This catches
the site; it does not chase the escapee — Tier-A/B reads above unchanged.

## Update 2026-12-14: a case-10 manifestation the -1 gate missed

SPT pid 15184 died at `GameAssembly+0x5D90F7` — `SetupFieldsLocked`'s
ENTRY-POINT `size_inited` test (`test byte [rcx+0x136],1`), the probe case
10 already knew. The klass in rcx was `0x88606000259` (recycled-block
garbage, odd/unaligned), faulting at `0x8860600038F` — not the -1 sentinel
the gate required, so the fault reached the unhandled filter unswallowed.
Reached via `GCHandle.Alloc` ← `UnityWebRequest..ctor(byte[])` ← HTTP
transport async, with the `set_url` weather call on the same thread in the
same second; no mod frame anywhere in the unwind. `boehm-alloc match: no
match` — rcx itself was garbage, so there was no victim block to attribute.

Fix: case 10 widened to RVA-pinned-alone like its sibling case 7 (the
instruction's only operand is `[rcx+0x136]`; a fault there can only mean
klass is garbage, whatever value it holds), label renamed
`garbage-klass-test-read`, held by `tools/harness/test_freed_type_classifier.cpp`
(negative-controlled: restoring the -1 gate turns the two variable-garbage
arms red by name). This does not decide open question 1 — observers were on
(default) for this crash.

## Update 2026-12-16: GC write-barrier routing + tree-wide store audit

Applied `docs/gc_w_b.patch` (merged onto current `master` after the
`origin/master` SPT-port merge):

- `il2cpp/gc_hooks.h` resolves `il2cpp_gc_wbarrier_set_field`
  (`WriteBarrier::GenericStore`, RVA `0x66AFE0`, alias
  `ZhGVQUVhdBlJxvjPE5OgIncLl5UyPr4loMAYRDUoJzyXJkJoNVfEnWUWf5JVaxBV`
  confirmed against `GameDump/135148982/GameAssembly_decrypted.dll`) through
  the 48982/49322 compatibility profiles, falling back to the verified alias.
- Both first-party reference-store entry points — `il2utils::try_write_field`
  and `Il2CppObjectInstance::set_field` — route pointer writes into
  reference-typed fields through the barrier and refuse the write when it is
  unresolved. Value-typed stores stay on the direct path. Shared
  `field_type_is_value` moved into `il2utils`.
- Also from the patch: `types_inflation_guard.h` byval_arg MidHook rejoin
  moved `0x5FD644` -> `0x5FD647` (emulating the displaced `movups xmm0,[rax]`),
  `il2utils::hook_state` made a named inline-variable namespace (fixes the
  COMDAT-folded cross-TU `unhook_method` registry split), and `gc_stats.h`
  logs heap/used/free/working-set at boot/menu/raid/transit boundaries.
- Pinned by new native harness case `tools/harness/test_gc_write_barrier.cpp`
  (48 native cases; negative control removing the `try_write_field` barrier
  branch turns the barrier assertions red).

Tree-wide audit of other write-barrier-shaped mechanisms (all merged files,
including the new SPT ports):

- Every Category D reference writer in `docs/ABI_ATTRIBUTION.md` already calls
  `il2utils::try_write_field` (`eft_api.h` handbook `Name`, `WorldModule`
  `Id_spawn`, `AiLimitModule` `_goalEnemy`, `InventoryEditorModule`
  `set_object_field`), so all are now barrier-covered. All `set_field` callers
  — including `spt_tripwire_patches.h`, `spt_cutscene_action_patches.h`, and
  `always_on.h` `_onlinePveRaidStates` — are covered too.
- No raw pointer-sized `obj + offset = ptr` stores, `memcpy` into managed
  reference fields, or writes to `Il2CppClass` fields exist outside the
  hardened helpers. Generic `try_write_field` wrappers instantiate only value
  types (`int`/`float`/`bool`/`color`).
- The sole array-element reference store is `pool_loader.h` `elems[0] =
  resource_key` on a freshly allocated 1-element array (young-gen, scanned in
  full by a minor collection; IL2CPP's array barrier is the separate
  `il2cpp_gc_wbarrier_set_arrayref` export, not `set_field`).
- No first-party code calls `MakeGenericType` / `GetGenericInstanceType`
  directly. Reflection `System.Type` materialization (`il2cpp_type_get_object`
  in `hideout_reflection.h` and `grenade_throw_probe.h`) uses the game's
  cached body; open questions 1–3 above remain decided by the Tier-A/B A/B.

## Update 2026-12-17: case 1 RVA-pinned across the header-copy sequence

Pid 27596 (raid `bigmap`, `TA_DISABLE_META_OBSERVE=1`): byval_arg guard skipped
garbage index `0x676E4579` ("yEng") on klass `0x21D07D37650` (boehm-heap, empty
name/image), then 0x73 bytes later died at `0x5FD6B3` (`mov eax,[r15]`) with
READ `0xC008DE4F` — `r15` was garbage, not the `0x2001840D` sentinel. Case 1
only matched fault addresses in `[0x2001840D, +0x20)`, so the fault reached the
unhandled filter. Case 1 now also RVA-pins ANY READ fault in the five-load copy
sequence `[0x5FD6B3, 0x5FD6E7)`; continuation is unchanged (jump to `0x5FD6E7`,
zero `rax`). Observers were disabled, so the empty boehm/create ring matches
were expected; skip + fatal persisting with observers off is a Tier-A dirty
data point. Pinned in `tools/harness/test_freed_type_classifier.cpp` (5 new
arms red by name before the fix; WRITE and rejoin-at-0x5FD6E7 negative arms).

## Update 2026-12-17b: two more non-canonical faults after case-1 fix (cases 20-23)

Both crashes after `fc8be16e1` were READ faults Windows reported as
`fault=0xFFFFFFFFFFFFFFFF` (a non-canonical `#GP` leaves CR2 unset); the
effective addresses reconstructed from the fault-site disassembly are
non-canonical, not literal `-1`:

1. **Pid 2192, first load (12:35:59, tid 20292):**
   `GameAssembly+0x5E0062` (`mov eax,[rax+rbx]` in the
   `SetupFields` field-build metadata unpack helper entered at `0x5DFF40`,
   called from the field loop at `0x5D8F63`, return `0x5D8F68`).
   Caller `klass=0x24900000000` (URL-recycled garbage; case 7 had already
   been caught at `0x5D9121` and case 2 at `0x5D9148`). `rbx =
   klass->typeMetadataHandle` (`[klass+0x68]` at `0x5D8F50`) was
   `0x000C000B000A0009`; the `[rax+rbx]` metadata dword reads at
   `rbx + r10[0]` are non-canonical (`rax` is a byte offset from the
   field-def). Helper body `[0x5DFF76, 0x5E03DE)` is now **case 20**
   (`field-build-unpack-helper-read`), gated on the helper frame's saved
   return address `[rbp+0x58] == ga+0x5D8F68`. Continuation unwinds the
   pushed `r15..rbp` from `rbp+0x18..0x50`, restores the caller rsp
   (`rbp+0x60`), zeroes `klass->field_count` (`[r14+0x124]`) like case 12,
   and jumps to the loop-exit restore block `0x5D9095` (returns the calloc
   base).

2. **Pid 27188, transit (12:45:54, tid 22552):**
   `GameAssembly+0x646C6A` (`movzx esi,byte ptr [rax+0x135]` in the
   `HasParentUnsafe` helper entered at `0x646C40`; called from the walker
   at `0x646BE6`, return `0x646BEB`). `rcx=0x247713DE000` (boehm-heap
   object), `[rcx] & ~1 = 0x1024508278290`; `[rax+0x135]` is non-canonical.
   Case 7 had been caught at `0x5D9121` earlier in the session. The helper
   body `[0x646C5E, 0x646CA1)` is now **case 21**
   (`hasparent-helper-klass-read`) with any fault address; continuation
   sets `rax=0` and jumps to the helper's own false-return block
   `0x646CE1` (restores rbx/rsi/rdi from the frame, `xor al,al`, ret).
   The pinned cmp `0x646CA1` stays case 5.

Broad sibling coverage for the same stale-klass family:
   - **Case 22** (`hasparent-walk-loop-read`): READ faults in
     `[0x646780, 0x6467AA)` of the `0x646750` walk loop before the pinned
     `0x6467AA` cmp skip the corrupt entry at the loop's own "not a match"
     join `0x6467BC` (r9/r11/rbx/rsp untouched; iterator advances).
   - **Case 23** (`hasparent-walker-body-read`): READ faults in the
     `0x646AA0` walker body `[0x646AB9, 0x646C1A)` before the
     `0x646C40` call abort at the walker's epilogue `0x646C1A` (both
     callers ignore the return value).

`tools/harness/test_freed_type_classifier.cpp` pins all four cases:
2026-12-17 shapes, neighbour/WRITE/return-address/frame negatives, frame
unwind + field_count zeroing for case 20, and the rejoin targets.
Negative control: collapsing the case-21 range turned the three case-21
arms red by name before being restored.

## Update 2026-12-17: Tier-A answered (functional, not observer) + rethinking the angle

**Handoff verification (`e51bd03a6`):** full `Prod|x64` build + link exit 0,
0 errors / 0 warnings; `pytest tools/tests` 1695 passed, 9 skipped (only the
pre-existing `test_world_cache_pointer_reset` `BotBehaviorModule` failure);
native harness 48/50 (only the pre-existing `il2cpp_call_abi` LNK2019 stub
gap; `fault_in_this_module` landed in `8ecb0d702`).

**Tier-A is already answered by `pid 2192` and `pid 27188`.** Both sessions
ran with `TA_DISABLE_META_OBSERVE=1: metadata observers DISABLED`
(`create-ring births=0`, `boehm-alloc allocs=0 regions=0`), and both still hit
the identical corruption (`case=7` at `0x5D9121` with backend URL bytes in
XMM1/XMM5, then the `0x5E0062` and `0x646C6A` non-canonical faults). The
observer hooks are NOT the trigger; the path is functional.

**Re-examining the premise from the Unity 6 source** (the family began right
after the Unity 6 upgrade and survived direct -> lazy type access):

- In Unity 6 (`vm/MetadataAlloc.cpp` + `utils/MemoryPool.cpp`), `MetadataCalloc`
  bump-allocates from `s_MetadataMemoryPool`, which is only freed in
  `~MemoryPool()` at process exit. `GenericMetadata::GetGenericClass` likewise
  keeps every `Il2CppGenericClass*` in a static `s_GenericClassSet` forever.
  **A valid `MetadataCalloc` class cannot be garbage-collected.**
- Yet the faulting "klass" blocks are page/64 KB-aligned blocks holding Boehm
  block headers (`0x24900000000`: `0x249003FFFE0` / `0x249001FFFE0` /
  `0x10000000`), a UnityPlayer vtable (`0x00007FF8D3437E98`), or managed
  UTF-16 strings / URL bytes (`length=0xE8`, `"252167ba..."`,
  `"https://gw-pve.e"`). So the walked slot (`implementedInterfaces[i]` /
  `interfaceOffsets[i].interfaceType` / `type_argv[i]` in `Class::IsAssignableFrom`,
  or `klass` in `SetupFields`) already held a stale or bogus pointer — it was
  not a live metadata class that the GC reclaimed.
- The Unity 6 change that makes bogus generic types reachable is **full generic
  sharing + lazy interface/class init** (`InitFromCodegen` /
  `SetupInterfacesLocked`). Under full generic sharing, a shared-generic body
  reads its hidden trailing `const MethodInfo*` (`rgctx`); dropping it passes
  leftover register/stack garbage into generic instantiation
  (`il2cpp_method_abi.h:30-58`). The 73 `ABI-ATTR(B)` raw `methodPointer` casts
  in `docs/ABI_ATTRIBUTION.md` still drop that argument — notably
  `hideout_enumerate_any` (`hideout_reflection.h:1337,1355,1356`), which drives
  `GetEnumerator` / `MoveNext` / `get_Current` on `<>OfTypeIterator>d__97`1`
  (a generic iterator) during the periodic hideout recipe walk.

**Next steps from this angle (instead of adding case 24+):**
1. Convert the generic-capable Category-B call sites to `il2utils::resolved_method`
   (which always appends the exact `MethodInfo*` and is ABI-harmless on
   non-generic callees), starting with `hideout_enumerate_any`.
2. Test main-thread affinity / a kill-switch for the mod's reflection walks
   (`scene_search`, `game_item_db`, `hideout_reflection`) to see if the stale
   generic slots stop appearing when the mod stops driving lazy generic
   inflation from worker/render threads.

## Update 2026-12-17 (15:27 / 15:34 sessions): filter + hash index live, first-raid downstream fault

Build `0x6B23D4CA` (Category B/D ABI cleanup + `>= 0x138` MetadataCalloc filter +
2M-slot zero-eviction hash index + non-blocking `klass-clobber` retirement):

- **Filter worked; ring still misses the victim.** `pid 22924` recorded
  `allocs=90,157 regions=1,964` and `births=60,352` (vs ~1.8M unfiltered); `pid
  26840` recorded `allocs=102,380` and `births=71,936`. Neither the 262k
  recency ring nor the 131k create ring wrapped, yet the recycled class
  (`0x2950B7DF1D0` / `0x266226C2750`) is in NEITHER. Together with Unity 6's
  non-freeing `s_MetadataMemoryPool`, this confirms the recycled block was not
  a freed `MetadataCalloc` class: it is a Boehm/GC or native block read through
  an already-stale generic/type slot (or born in the first ~2.9 s before the
  listener attached).
- **`klass-clobber` recorded zero `WATCHPOINT HIT`s** in both sessions with the
  enhanced retirement policy on, so no watched live class's `parent` (`+0x58`)
  was overwritten by a watched thread.
- **`pid 22924` (first-raid crash):** four proactive skips on `0x2950B7DF1D0`
  (`byval_arg="b.dl"`, `parent="erne"`, `declaringType="orli"`, field-build
  offset), then a FATAL non-canonical READ in `UnityPlayer.dll+0x144E810`
  (`movss xmm0,[rcx+0x510]`, `rcx=0x10295082AB6C0`) called from
  `GameAssembly+0x2593A9A` <- `+0x1388C4D` <- `+0x5E3E19` <- `+0x5E3DB9` (the
  backend/JSON callback dispatcher). That is a downstream consumer of the same
  recycled-slot corruption, not a `types[]` index or `HasParentUnsafe` read.
- **`pid 26840` survived 51 minutes** (15:34–16:25), catching the stale class
  in `HasParentUnsafe` and crash-probe cases 7/12. A first-chance AV inside our
  own `hasparent_hierarchy_slot_readable` was the `__try` probe working as
  designed. The dump `EscapeFromTarkov.exe.26840.dmp` is a later `0xC0000409`
  (fast-fail/abort) capture after 51 minutes, not a raid-entry fault.

## Update 2026-12-17 (19:45 session, pid 25312): main-thread walks + remaining catches

Build `0x6B23FEF0` with main-thread-marshaled item-DB localization
(`game item db: localized ... tid=24680`) and `TA_DISABLE_META_OBSERVE=0`:

- **Mod worker-thread audit:** no mod worker thread drives managed walks any
  longer. `EspModule::merge_worker_loop` merges plain C++ marker structs;
  `item_pricing` downloads/parses JSON; `tile_raster_map` / `svg_raster_map`
  rasterize pixels; `class_init_observe`'s consumer reads raw bytes behind
  `VirtualQuery` guards; the render thread (`tid=21688`) reads the main-thread
  camera cache (`resolve_esp_camera`).
- **Caught cases still occur on the game's own threads:** cases 7 (`0x5D9121`),
  12 (`0x5D9014`), 20 (`0x5E0062`) and 11 hits of case 16 (`0x646F54`) on one
  recycled Boehm block (`0x23C920C2C90`, overwritten with UTF-16 strings
  `"audio"` / `"content"` / `"assets"`). The main thread (`tid=24680`) and a
  Unity job worker (`tid=24352`) were both inside `Class::IsAssignableFrom` /
  `HasParentUnsafe` at the same time. Case 16 rejoined at `0x64709D` each time
  and the session ended with a clean `/client/game/logout` after ~85 min.
