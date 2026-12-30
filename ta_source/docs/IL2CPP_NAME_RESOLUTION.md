# Name-resolved IL2CPP members: a name is not a type

Everything in this file is about one hazard: **the mod asks the runtime for a member by
name, then calls it through a signature the name does not guarantee.** The runtime
answers the name question. It does not answer the type question, and on 2026-11-07 that
difference cost a crash.

Read this before adding a `hideout_cached_method(...)` / `il2utils::resolve_method(...)`
call that is followed by a `static_cast<...>(m->methodPointer)`, and before trusting an
element you read out of a managed array.

---

## 1. What happened

Build `0x6AEEF35B`, 2026-11-07, AV READ of `0x0`:

```
hk_tarkov_application_update -> ModuleManager::apply
  -> HideoutModule::application_update -> refresh_hideout_state
  -> refresh_recipes -> hideout_read_schemes
  -> hideout_scheme_requirement_label           (hideout_reflection.h)
  -> EFT.InventoryLogic.Item$$get_TemplateId    GameAssembly+0x10D417C
     mov rdx, [rdx]                             <- reads 0x0
```

Three facts, each of which had to be checked rather than assumed:

1. **The element was the wrong type.** `BaseHideoutScheme.requirements` is declared
   `Requirement[]` (`+0x48`), and the element at that index was an
   `EFT.InventoryLogic.PistolGrip` — `public class PistolGrip : MasterMod`, an item, not
   a requirement at all. The array held something the field's own type says it cannot
   hold (stale/reused contents; the array is read straight off the field, see §3).
2. **The name is shared.** `get_TemplateId` exists on two unrelated types with
   different signatures:

   ```csharp
   // EFT/Hideout/ItemRequirement.cs   -- the one this walk wanted
   public class ItemRequirement : Requirement {
       public string get_TemplateId() { }        // pointer return
   }

   // EFT/InventoryLogic/Item.cs       -- the one the parent walk reached
   public class Item : ... {
       public MongoID get_TemplateId() { }       // 24-byte struct, returned by value
   }
   ```

   `PistolGrip` **inherits** `Item.get_TemplateId`, so "is this a valid method for this
   object" answers *yes*. Only the signature differs.
3. **The signature is the ABI.** On x64 a member function that returns a pointer/primitive
   receives `this` in `RCX`. A member returning a struct by value receives a hidden result
   buffer in `RCX` and `this` in `RDX`. The call site cast the pointer to
   `Il2CppString* (*)(Il2CppObject*)`, which sets up the first convention; the callee
   expected the second. The ISIL disassembly of the target shows exactly that:

   ```
   Method: EFT.MongoID get_TemplateId()
       push rbx
       sub  rsp,20h
       mov  r8,rdx          ; r8 = this
       mov  rbx,rcx         ; rbx = hidden result buffer
       mov  rdx,[rdx]       ; this->...   <- RDX was 0: the fault
   ```

   Nothing crashed at the call. The crash happened one instruction into the callee, when
   it dereferenced the `this` we never supplied.

## 2. The three shapes of the defect

| Shape | What the runtime answers | What it cannot answer |
|---|---|---|
| **ABI collision** | "a method called `get_TemplateId` exists here" | which of two same-named methods, and therefore which calling convention |
| **Wrong object** | "this object's class has that member" | whether the object is the type the container declares |
| **Build drift** | "it resolved" | whether it still has the same signature as when the cast was written |

All three are silent by default. A wrong-signature call usually does not fault at the
call site: the register shuffle misplaces arguments and the callee reads a plausible
wrong value. It only faults when the misplaced `this` is dereferenced early, which is
why this class of bug reads like "our code is fine, the game crashed".

## 3. How resolution works here

- `il2utils::resolve_method(klass, name, arg_count)` — looks in **one** class's method
  table (`il2cpp_class_get_method_from_name` does not walk parents). Memoised on
  success only; not thread-locked for the method cache (see `il2cpp/il2utils.h`).
- `hideout_cached_method(...)` in `TarkovAddons/module/hideout_reflection.h` — walks the
  **parent chain** explicitly, forces class init so `methods` is populated, memoises
  misses as well. The parent walk is deliberate: `IsCompleted`, `get_Result` etc. are
  declared on base types. It is also how a name on one type reaches a different member
  on another — the crash in §1.
- `MethodInfo` (`il2cpp/libil2cpp/il2cpp-class-internals.h`) carries everything needed to
  answer the type question **before** calling: `methodPointer`, `klass` (the *declaring*
  type), `return_type` (`Il2CppType*`, whose `type` is e.g. `IL2CPP_TYPE_STRING`),
  `parameters` / `parameters_count`. Reading those fields is free — they are metadata,
  process-lifetime.
- Prefer a **field read** when the value is a field. The requirement array itself is read
  directly for this reason: no managed call, no argument shuffle, no ABI. Field reads
  have their own bounds rules — see `docs/ARRAY_ACCESS.md`.

## 4. How to diagnose it

1. **Get the right log.** Copy `C:\Battlestate Games\BsgLauncher\tarkovaddons_log.txt`
   aside *before* relaunching (it is truncated by the next run), group by `pid=`, and
   read `crash probe:` / `FATAL` lines. The crash probe prints the build stamp; every
   later step depends on it.
2. **Symbolize our frames against that build.**
   `python tools\symbolize.py --build-stamp <stamp> --file <log>`. Rules: a frame is a
   return address only if the byte before it ends a `call`; an RVA resolved against a
   newer `.map` produces confident, invented names (see `docs/WORKFLOW.md`,
   "Diagnosing a crash").
3. **Symbolize the game-side address.** A `GameAssembly+0x…` offset is an RVA against
   preferred base `0x180000000` — add it, do not guess. Then:
   `llvm-symbolizer --obj=<GameAssembly.dll> --pdb=<GameAssembly.pdb> 0x1XXXXXXXX`.
   Cross-check the name in `TarkovAddons/ISIL-references/<build>/il2cpp-pdb/` and read
   the body in `IsilDump/`.
4. **Decide whether the fault is a misplaced argument.** At the callee's entry, a struct
   return is preceded by `mov rbx,rcx` / `mov <reg>,rdx` (buffer, this). A primitive
   return reads `this` from `RCX`. If the faulting instruction dereferences `RDX` near
   the entry and the caller passed something as `RCX`, the call site's cast is wrong.
5. **Read the real signature.** `DiffableCs/Assembly-CSharp/<namespace>/<Type>.cs` gives
   the managed declaration (`public string …` vs `public MongoID …`). The
   `IsilDump/...txt` gives the compiled body if the .cs is ambiguous.
6. **Find our call site.** Search the tree for the method name and for
   `static_cast<` near `->methodPointer`. The cast carries the assumption that failed.
7. **Ask which of §2's shapes it is.** Same name on another type → ABI collision. Object
   not the declared type → wrong object. Name resolved after a game update → build drift
   (check `../compatibility/REFRESH_RUNBOOK.md` and re-derive).

## 5. How to work with it

**A name-resolved method may only be called through a signature predicate.** The
predicate is the type question, asked before the call:

```cpp
inline const MethodInfo* hideout_string_getter(const MethodInfo* method) {
    if (!method || !method->methodPointer || !method->return_type) return nullptr;
    return method->return_type->type == IL2CPP_TYPE_STRING ? method : nullptr;
}
```

Named per ABI family, so a new call site reuses the question instead of re-spelling the
cast. A caller that needs `bool`, `int` or a pointer return gets its own predicate —
the enum compared against is the contract.

**A container's declared element type is the authority on what may be in it.** Gate the
element on identity before resolving any member:

```cpp
const Il2CppClass* requirement_class = hideout_requirement_class();   // once, memoised
...
if (requirement_class
    && !hideout_class_derives_from(requirement->klass, requirement_class))
{
    /* not a Requirement: drop it, do not touch its members */
}
```

`hideout_class_derives_from` is the type-handle form of `OfType<T>`: identity, not
capability. Capability ("it has a get_TemplateId") was already true for the object that
crashed. This gate costs a pointer walk over `parent` (bounded at 64 links because the
chain belongs to an object already known to be suspect) and one memoised type lookup.

**A declaring-class check is not a substitute for either.** `PistolGrip` really does
inherit `Item.get_TemplateId`, so `method->klass` being "a parent of the object" is
satisfied by the wrong method. The declaring class tells you *where* the method came
from; it cannot tell you that the *object* or the *signature* is the intended one.

**Degradation must be visible.** When the contract type does not resolve, the identity
gate is off — say so once (`req_class_unresolved`). When elements are dropped, say so
once with a sample class (`req_foreign`). A silent skip is how an array holding
`PistolGrip` went unnoticed until it faulted.

**Test the checker against mutated source.** `tools/tests/test_hideout_accessor_signature.py`
reads the shipped header with comments and string literals stripped and runs every check
against deliberately broken copies — unwrapped lookups, a guard spelled only in a
comment, a gate placed after the first call, a gate resolving the wrong class. A guard
test that passes against the fix's own comment is not a test (this repo has paid for
that one; see `tools/tests/test_profile_path.py`).

## 6. The generic form, and what is not generic yet

The general rule is mechanical: **every name-resolved `MethodInfo` that is invoked must
pass a signature predicate, and every element read from a managed container must pass an
identity check against the container's declared element type.** `MethodInfo` carries
`return_type`, `parameters`, `parameters_count` and `klass`, so a single generic helper
could answer all of it:

```cpp
bool method_matches(const MethodInfo* m, Il2CppTypeEnum ret,
                    const Il2CppTypeEnum* params, int count);
```

The **return-type half** of that helper now exists, in `hideout_reflection.h`:

```cpp
const MethodInfo* hideout_method_returns(const MethodInfo* method, Il2CppTypeEnum ret);
const MethodInfo* hideout_string_getter(const MethodInfo* method);  // the STRING special case
```

Both null-check `method`, `methodPointer` and `return_type`, then return the method only
when `return_type->type` equals the enum the call site's cast assumes. `hideout_string_getter`
is kept as a separate named function because its body is pinned by
`test_hideout_accessor_signature.py`; `hideout_method_returns` is the parameterised form.

It is applied to **every primitive and string name-resolved cast in `hideout_reflection.h`**,
not just the requirement label where the crash happened. Each gate's enum was checked
against the game's metadata (ISIL `130148558`, build `1.3.0.1.48558`), and the collisions
are real, not hypothetical:

| Name | Returns on the object we hold | But also returns elsewhere | Wrong-ABI symptom |
|---|---|---|---|
| `get_TimeLeft` | `int` (`EFT.Hideout.ConsumptionTimer`) | `float` / `double` (other timers) | `int(*)(obj)` reads EAX, not XMM0 |
| `get_Width` / `get_Height` | `int` (`EFT.InventoryLogic.Item`) | `float` (Unity/UI classes) | same EAX-vs-XMM0 garbage |
| `MoveNext` | `bool` (`IEnumerator` iterator) | `void` (`IAsyncStateMachine`) | branch on EAX after a void call |
| `get_Name` | `string` (boxed `System.Type`) | `XmlQualifiedName` / `BsonString` / `Name` | struct return leaves `this` (RDX) unset |

The gated sites: the `call_flag`/`call_double`/`call_int` property readers (BOOLEAN/R8/I4),
both enumerator `MoveNext` paths (BOOLEAN — including the `resolve_state_machine_movenext`
path, whose resolver does *not* filter by return type), `get_IsLoaded`, `get_IsCompleted`,
`get_IsFaulted`, `get_Succeed` (BOOLEAN), `get_GridWidth`/`get_GridHeight`/`get_Width`/
`get_Height` (I4), and the string getters `get_Name`, `get_Error`, `LocalizeAreaName`,
`get_ItemName`, `get_TemplateId` (STRING). `test_hideout_primitive_signature.py` audits the
whole file: every `bool`/`int`/`double`/`Il2CppString*` cast must tie back to a gate with the
matching enum, with negative controls for an unwrapped gate, a wrong enum, a comment
spelling the guard, a renamed variable, and a weakened predicate.

**Object-pointer casts are deliberately exempt.** A `Il2CppObject* (*)(Il2CppObject*)` cast
is ABI-safe for *any reference* return (class, string, array — all return in RAX); the
hidden-result-buffer crash needs a **value-type** return. Every name those casts resolve to
in this file (`get_Template`, `get_ResourceConsumer`, `get_Timer`, `get_Current`, `get_Result`,
`GetProductionRecipes`, `get_Grid`, `get_ContainedItem`, the Profile hideout accessor) returns
a reference type in the metadata, so there is no present collision to gate. The residual
risk — a future build making one of them return a struct — is exactly what a metadata
refresh (`compatibility/REFRESH_RUNBOOK.md`) re-checks.

What is **not** generic yet: the `params`/`count` half of `method_matches`. Param *count* is
already gated by the lookup (`hideout_cached_method` / `resolve_method` take a count), but
param *types* are not compared; a `TryGet...(string, out Class)` out-param marshalled as
`Il2CppObject**` is trusted against the metadata by hand (e.g. `PlayerModule.cpp`'s
`TryGetTraderInfo`, verified `bool (string, out Profile.TraderInfo)` — a distinctive name with
no return collision, so it carries no return gate). A tree-wide audit beyond this file still
needs each entry's signature claim taken from the metadata, not from the call site: an
allowlist written from the call sites is a list of assumptions.

## 7. A field's name is not its semantics: `actualSize` is a marker

The same discipline applies to Il2CppClass *fields*, not just method signatures.
`actualSize` reads like "the type's size in bytes"; on this runtime it is not.
Measured 2026-11-18 on build 1.3.0.2.48779: `EPerkRuntimeStatId` (a byte-backed
enum, callers pass it in DL) logged `actualSize=17` with `size_inited=1`, and
the size-init routine in GameAssembly.dll explains why — at RVA `0x5D4110`:

```asm
cmp dword ptr [klass+28h], 0   ; byval_arg's attrs/type word; bit 31 = valuetype
jge skip
mov edi, 11h                   ; 17
mov [klass+100h], edi          ; actualSize = 0x11
```

Every valuetype gets stamped `0x11` — a marker, not a width. The Seasonal
Perks install gate's `actualSize == 1` conjunct therefore refused **every**
install on this build, at startup and at the hideout-open retry alike; the
2026-11-13 VALUETYPE fix had replaced one never-true check with another. The
byte-width oracle that works is the enum's own `value__` field: its
`Il2CppType` IS the underlying type (`IL2CPP_TYPE_U1`). The gate now reads
that, and `test_seasonal_perks_contract.py` compiles both arms (byte-backed
accepted, int-backed refused) with the sentinel on both classes.

Two corollaries from the same diagnosis:

- **A reconstructed PDB's struct layout is an assumption, not a measurement.**
  `GameDump/<build>/GameAssembly.pdb`'s `Il2CppClass` record (and the
  Il2CppDumper `il2cpp.h` beside it) carries a *different* layout — no
  `stack_slot_size`, an extra `naturalAligment` byte, bitflags at `0x136/0x137`
  — than the binary actually uses. The vendored header's layout was confirmed
  against the binary two ways: the runtime's own `test byte ptr [klass+136h],4`
  (size_inited) matches it, and the mod's bitflag reads (`enumtype`,
  `size_inited` flipping on `class_init`) only make sense with it. When a
  struct layout and a runtime read disagree, disassemble the reader/writer in
  the binary; the PDB record loses.
- **"It was build-verified" is not "it was install-verified."** Both bad gates
  compiled and linked clean; only a live log could show the conjunct that
  never holds. The gate diagnostic that names each conjunct's runtime value is
  what turned two weeks of "fields or getters do not match" into one measured
  answer.

## 8. Files

| File | What it holds |
|---|---|
| `TarkovAddons/module/hideout_reflection.h` | `hideout_string_getter`, `hideout_method_returns`, `hideout_requirement_class`, `hideout_class_derives_from`, and the walks that use them |
| `tools/tests/test_hideout_accessor_signature.py` | the requirement-label audit, its seven signature controls and three identity controls |
| `tools/tests/test_hideout_primitive_signature.py` | the whole-file primitive/string cast audit and its negative controls |
| `tools/tests/test_seasonal_perks_contract.py` | the byte-id ABI and the value__ width gate, each compiled with its negative control (§7) |
| `docs/ARRAY_ACCESS.md` | reaching managed array elements; the other half of reading a container safely |
| `docs/WORKFLOW.md` § "Diagnosing a crash" | log handling, symbolization, map/build-stamp rules |
| `compatibility/REFRESH_RUNBOOK.md` | what a new game build invalidates, and how offsets are re-derived |
