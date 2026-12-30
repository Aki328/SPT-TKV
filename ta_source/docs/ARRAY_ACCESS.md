# Reaching a managed array's elements

**This is a declaration, not a suggestion.** It says how code in this repository
reaches the elements of an IL2CPP array, why the obvious spelling is wrong, and
what to do when the obvious case does not fit. Read it before writing a line
that touches `Il2CppArray`.

---

## 1. The rule

**Never spell `arr->data`.** Use one of the two shared accessors, which live in
`TarkovAddons/module/eft_api.h` and are the only place in the tree that knows
what the member means.

```cpp
// ITERATE the elements. `T` is the ELEMENT type.
const auto elems = eft_api::il2cpp_array_range<Il2CppObject*>(arr);
for (size_t i = 0; i < elems.size(); ++i) {
    Il2CppObject* o = elems[i];          // null if the array is unusable
    if (!eft_api::is_il2cpp_object_likely_valid(o)) continue;
    ...
}

// TAKE a base pointer to the elements. `count` is how many the caller wants.
Il2CppObject** base = eft_api::il2cpp_array_elements<Il2CppObject*>(arr, count);
if (!base) return;                        // the array was not usable
```

`il2cpp_array_range<T>` yields `T`. `il2cpp_array_elements<T>` returns `T*`.
For an array of `Il2CppObject*`, that is `il2cpp_array_range<Il2CppObject*>`
and `il2cpp_array_elements<Il2CppObject*>` — the template argument is the
ELEMENT type, not the pointer type.

---

## 2. Why, and it is not a style preference

`Il2CppArray` has a trailing `void* data;` member that **upstream does not
have**. It was added locally, in
`TarkovAddons/il2cpp/libil2cpp/il2cpp-object-internals.h`, so that the ~70 call
sites that mean "the address of element 0" could write `&arr->data` instead of
`(char*)arr + sizeof(Il2CppArray)`.

The member is a **zero-real-size marker**. The header says, in capitals:

> 1. Every use takes its ADDRESS (`&arr->data`). Nothing ever reads or writes
>    through it, so no value stored there is ever consulted — only the fact that
>    the member sits immediately after the real header, which is exactly where
>    IL2CPP stores the elements.

**The value stored there is the game's own first eight bytes of element data.**
Read it as a pointer and you are using game data as an address.

That is not hypothetical. On 2026-10-19 at 23:07, `ballistics_game::g1_table()`
did exactly that, and the process died reading `0xFFFFFFFFFFFFFFFF`:

```
TarkovAddons.dll+0x180690   ballistics_game::g1_table()+0x250

0000000180180664: mov  rdx, qword ptr [rbx+20h]   ; rdx = array->data
0000000180180690: mov  eax, dword ptr [rdx+rcx*8]  ; FAULT
```

`rdx` held a GC poison fill, so the read was at `-1`. One character — the
missing `&` — and the faulting address is the top of the address space.

**The member's value is also not a stable thing to read even when it is
readable.** It is whatever the game's first element bytes happen to be, and for
a freed array that is poison.

---

## 3. What the accessors check, and why each check is there

| Check | The failure it catches |
|---|---|
| the array pointer is in user space | a collected array reads back as `0xFFFFFFFFFFFFFFFF`, which is **not zero**, so a null test is not a validity test |
| the header is readable | `max_length` lives in the header; if the header is not readable then the length is not a length |
| the array really has `count` elements | the LIST's count and the ARRAY's length are two objects that can disagree, and the array's is the harder bound |
| the element area starts somewhere mapped | the elements are contiguous, so the start being mapped and the length being real is what makes the range safe to read |

**The element RANGE is deliberately not probed whole.** The probe's region memo
is per page and its oracle is one region, so a range that crosses a page
boundary fails even when every byte of it is mapped. Two old call sites that
probed the whole range were therefore refusing perfectly good arrays, and what
they checked was the ADDRESS rather than the array.

---

## 4. The shapes, and which accessor each one takes

**Iterate.** Use the range, and leave the loop bound alone:

```cpp
for (size_t i = 0; i < limit; ++i) {
    Il2CppObject* o = elems[i];   // null past the end, and null if unusable
    if (!eft_api::is_il2cpp_object_likely_valid(o)) continue;
}
```

The range's `operator[]` is bounds-checked and returns a default-constructed
`T` — null, for every pointer element type. So an array that is not usable
makes every element read come back null, and the caller's existing per-element
check does the work it always did. **The failure is the same failure the code
already had for an empty array, which is the one it knows how to handle.** That
is why the range exists and not a validated pointer: with a pointer, each of a
hundred call sites would have to decide what an unusable array means, and a
hundred chances to get it wrong is a hundred chances to do it invisibly.

**Take a base pointer.** Use `il2cpp_array_elements<T>` and check it:

```cpp
const auto* entries = eft_api::il2cpp_array_elements<const body_state_dict_entry>(
    body_state->m_p_entries, body_state->m_p_entries->max_length);
if (!entries) return false;
```

**An index that is not the loop variable** — a `bone_idx`, a name from a
parameter — is fine. The range's `operator[]` is bounds-checked.

**A stride walk is not an element read.** A MongoID is 24 bytes per entry, so
the code indexes a *byte* array, not an array of records. Use the element
accessor with `T = uint8_t` and do the stride arithmetic yourself, or keep the
raw access and say why in a comment.

**A write through element 0** is not a read. The accessors hand back a view of
the elements for reading. If you need to write, say so and do it through the
accessor's element pointer.

---

## 5. What to do when the accessors do not fit

**Say so, in a comment, at the site.** The reason is that the alternative is a
silent re-introduction of the bug, and the tree-wide guard only catches the
`->data` SPELLING — it cannot tell a deliberate raw access from a mistake, so
the honest thing is to make the decision visible.

**Do not add a second implementation.** Two copies of the bound would be two
answers to "what is user space", and the second one would be the one nobody
updated. `is_plausible_managed_pointer` lives in
`TarkovAddons/il2cpp/il2utils.h` for that reason: it needs no IL2CPP types and
every module that walks managed memory needs it, and `eft_api`'s copy is a thin
alias with a test asserting the delegation.

**Do not add a lock, and do not add a syscall to a per-frame path.** The
accessor's probe is the memoised one, and it is memoised because the raw probe
was measured at 146 us per call and 7.41% of wall clock.

---

## 6. The guard, and what it does and does not catch

`tools/tests/test_array_data_idiom.py` scans every first-party source for
`->data` and has two checks:

* **A value-read fails the build.** A site that reads the member's VALUE rather
  than its address is the bug that killed the process on 2026-10-19, and it is
  caught anywhere in the tree.
* **A ratchet on the remaining address-of sites.** The count may only go DOWN.
  It excludes the member's DECLARATION in `il2cpp/unity.h` and the accessor's
  own two uses, which are the one place in the tree allowed to spell the idiom
  because it *is* the idiom, and it excludes `->data` on a NON-array member
  (`Il2CppType::data` and its union), which is a different thing entirely.

**What the guard does not catch:** a raw access that is written some other way.
It is a spelling check, and it is only as good as the convention it enforces.

**And a second guard, which is the compiler's.** `il2cpp_array_range::operator[]`
is `[[nodiscard]]`, so an element read whose value is thrown away is **C4834**,
which is on at /W1 and /W3 — and this project builds with zero warnings.

That attribute exists because of a defect, not a rule. The array-accessor
migration on 2026-10-20 replaced every
`reinterpret_cast<Il2CppObject**>(&arr->data)[i]` with `elems[i]`, and at four
sites it kept the read and dropped the use:

```cpp
for (int i = 0; i < n; ++i)
    elems[i];                       // reads an element, uses nothing
```

It compiles clean, it is silent, and it broke three features that had worked the
day before: the loot teleporter's preview counters stayed at 0, the raid
dashboard's loose-loot count stayed at 0, and the chams restore wrote nothing
back and saved nothing. The spelling guard above passed, because the spelling
was correct — the *use* was missing.

**A base-pointer read is not covered.** `il2cpp_array_elements<T>` hands back a
`T*`, and `base[i];` as a statement is a discarded read the compiler cannot
diagnose. The range is the default for exactly this reason.

---

## 7. Writing a new one properly

1. **Reach for the accessor first.** If it does not fit, work out why before
   working around it.
2. **Prefer the range.** It needs no failure path at the call site, which is
   why it is the default.
3. **If you take a base pointer, check it.** A null check the site did not have
   is two lines and it is the difference between "the array was garbage" and a
   wild address.
4. **If you cannot use either, leave a comment saying why**, in the same style
   as the rest of this file. The next reader needs to know it was a decision.
5. **If you change the accessors, change the tests with them**, and run the
   negative control. A guard that has never been seen to fail is not a guard.

---

## 8. The negative-control rule, which is not optional

A checker that has never failed is not a checker, and this repository has been
bitten by that repeatedly. **When you add or change a guard, make it go red on
purpose** — mutate the thing it protects, confirm the guard names the right
defect, and put the mutation back. `tools/tests/test_crash_probe_ready_protocol.py`
and `tools/tests/test_array_data_idiom.py` are written that way, and the
`negctl_*.py` scripts that drive those mutations are in the agent's temp
directory rather than the repo, because they are a tool for one author, not a
thing the tree needs to carry.

The same applies to this document. If a rule here is wrong, the fix is to change
the rule and say what changed it — not to leave the prose and let the code
drift away from it.
