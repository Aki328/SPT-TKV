#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>
#include <windows.h>
#include "../il2cpp/il2cpp_offsets.h"
#include "../il2cpp/class_init_ledger.h"
#include "../il2cpp/types_region_guard.h"
#include "../util/logger.h"
#include "../util/klass_clobber.h"
#include "../util/debug_gate.h"
#include "../../external/safetyhook/safetyhook.hpp"
#include "action_ring.h"
#include "hasparent_probe.h"

// types_inflation_guard.h -- bounds-check the materializer's RAW types[] index reads.
//
// Class::FromTypeDefinition (GlobalMetadata.cpp, unity6_body::type_info_materializer,
// RVA 0x5FD4D0) materializes an Il2CppClass from a TypeDefinitionIndex. Its body reads
//
//     s_Il2CppMetadataRegistration->types[parentIndex]
//     s_Il2CppMetadataRegistration->types[declaringTypeIndex]
//
// with ONLY a `cmp ...,-1` / `je` sentinel guard on each index (the legitimate -1 "absent"
// marker). A runtime-garbage TypeIndex -- e.g. 0x100062 or 0x6D007469 -- passes that guard
// (it is != -1) and the raw load computes types_base + garbage*8, which faults with a variable
// unmapped address (most recently READ of 0x00007FFE84DFB338). The crash-probe catch cases 8/9
// swallow that fault AFTER it has already fired, by jumping to the guard's own `je` rejoin --
// a losing whack-a-mole that still dies when the faulting address lands outside the pinned
// region gate. This guard stops the load BEFORE it faults: it MidHooks each load, validates the
// index against the real array length, and on an OOB index skips the load by jumping to the
// exact same `je` rejoin the crash-probe would have used (so rcx/stack/flag state is byte-for-byte
// consistent with "the index was the legitimate -1 sentinel").
//
// THE TWO LOAD SITES (disassembled from GameDump/135148982/GameAssembly_decrypted.dll, the
// .text section, entry 0x5FD4D0; for .text, RVA = file offset + 0xC00):
//
//   0x5FD845  mov rcx,[rdi+0x38]        ; rcx = types base (registration @ [rdi+0x38])
//   0x5FD849  mov dl,1
//   0x5FD84B  movsxd rax,ebp            ; rax = sign-extended parentIndex (ebp from `movd ebp,xmm2`)
//   0x5FD84E  mov rcx,[rcx+rax*8]       ; types[parentIndex]                <<< hook (parent)
//   0x5FD852  call Class::FromIl2CppType
//   0x5FD857  movups xmm1,[rsp+0x20]
//   0x5FD85C  mov rdi,[rip+...]         ; reload registration
//   0x5FD863  mov [rbx+0x58],rax        ; klass->parent
//   0x5FD867  psrldq xmm1,0xc           ; <<< parent rejoin (`je` target at 0x5FD843)
//   0x5FD86C  movd eax,xmm1             ; eax = declaringTypeIndex
//   0x5FD870  cmp eax,-1
//   0x5FD873  je 0x5FD891
//   0x5FD875  mov rcx,[rdi+0x38]        ; rcx = types base
//   0x5FD879  mov dl,1
//   0x5FD87B  cdqe                       ; rax = sign-extended declaringTypeIndex
//   0x5FD87D  mov rcx,[rcx+rax*8]       ; types[declaringTypeIndex]          <<< hook (declaring)
//   0x5FD881  call Class::FromIl2CppType
//   0x5FD886  mov rdi,[rip+...]         ; reload registration
//   0x5FD88D  mov [rbx+0x50],rax        ; klass->declaringType
//   0x5FD891  test byte ptr [rbx+0x135],4 ; <<< declaring rejoin (`je` target at 0x5FD873)
//
// At BOTH sites the registration pointer is live in `rdi` (loaded once at 0x5FD5E3 and reloaded
// only AFTER each FromIl2CppType call; rdi is callee-saved across the two internal calls). The
// guard reads the array length fresh from it: typesCount @ [rdi+0x30], genericInstsCount @
// [rdi+0x10] (the generic-type slots live past typesCount in the SAME types[] allocation), so
// fullCount = typesCount + genericInstsCount -- the same arithmetic the materializer probe
// (class_init_observe.h hk_type_clobber_probe) and types_region_guard already use.
//
// The rejoin is the guard's OWN `je` target, not "skip 4 bytes": jumping to 0x5FD867/0x5FD891
// skips the load, the FromIl2CppType call, the registration reload, and the klass->parent /
// klass->declaringType store in one jump, and reproduces exactly what the game does when the
// index is the legitimate -1 sentinel (klass->parent / klass->declaringType stay null). Skipping
// only the 4-byte load would hand the following call the stale rcx (the types base), which
// re-faults -- the same reason crash-probe cases 8/9 jump to the rejoin instead.
//
// Observe-only: on an OOB index it logs once per site and skips the load; on a valid index it
// returns untouched so the trampoline runs the load normally. It never modifies any register,
// memory, or game state except to redirect rip to the rejoin. The existing crash-probe cases
// 8/9/10 stay as the backstop (do NOT delete them) -- this guard is what should make them stop
// firing.
namespace types_inflation_guard {

    // 1.4.0.1.49629: the IL2CPP runtime block moved +0x1F0 from 1.4.0.0.49581.
    // Entry RVAs below are the 49629 values; all hook/rejoin offsets inside each
    // function are unchanged and were byte-verified against GameDump/49629.
    // Offsets from Class::FromTypeDefinition's entry (unity6_body::type_info_materializer =
    // 0x5FD4D0). The load instructions are `mov rcx,[rcx+rax*8]` (48 8B 0C C1, 4 bytes) at
    // 0x5FD84E (parent) and 0x5FD87D (declaringType); the rejoin RVAs match crash_probe.h's
    // kTypeClobberParentIdxReadRejoin / kTypeClobberDeclaringIdxReadRejoin.
    static constexpr uintptr_t kParentLoadOffset      = 0x37E; // 0x5FD84E mov rcx,[rcx+rax*8]
    static constexpr uintptr_t kParentRejoinOffset    = 0x397; // 0x5FD867 je target at 0x5FD843
    static constexpr uintptr_t kDeclaringLoadOffset   = 0x3AD; // 0x5FD87D mov rcx,[rcx+rax*8]
    static constexpr uintptr_t kDeclaringRejoinOffset = 0x3C1; // 0x5FD891 je target at 0x5FD873

    // Class::FromTypeDefinition's byval_arg load -- the FIRST raw types[] index read in the
    // materializer, BEFORE the parent (0x5FD84E) and declaringType (0x5FD87D) loads. It reads
    // the typeDef's byvalTypeIndex (TypeIndex @+0x08) and loads types[byvalTypeIndex]:
    //
    //   0x5FD627  movd   eax,xmm0         ; eax = byvalTypeIndex (typeDef + 0x08)
    //   0x5FD62F  cmp    eax,-1           ; only the legitimate -1 is skipped
    //   0x5FD632  jne    0x5FD639
    //   0x5FD634  mov    rax,rsi          ; -1 sentinel: rax = 0 (rsi == 0 here)
    //   0x5FD637  jmp    0x5FD644
    //   0x5FD639  movsxd rcx,eax          ; rcx = sign-extended byvalTypeIndex
    //   0x5FD63C  mov    rax,[rdi+0x38]   ; rax = types base
    //   0x5FD640  mov    rax,[rax+rcx*8]  ; rax = types[byvalTypeIndex]   <<< hook
    //   0x5FD644  movups xmm0,[rax]       ; copies [rax] into byval_arg (DISPLACED by the hook)
    //   0x5FD647  ...                      ; <<< rejoin (first instruction after the displaced region)
    //
    // The `cmp eax,-1` / `jne` at 0x5FD62F/0x5FD632 only skips the legitimate -1, so a garbage
    // index (a positive OOB like "Core" = 0x65726F43, or a sign-extended negative) reaches the
    // load: the address is types_base + index*8, a variable unmapped address.
    //
    // The MidHook at 0x5FD640 must displace 7 bytes: the 4-byte `mov rax,[rax+rcx*8]` at
    // 0x5FD640 plus the 3-byte `movups xmm0,[rax]` at 0x5FD644 (the E9 patch fills
    // 0x5FD640..0x5FD646). So the rejoin MUST be 0x5FD647 -- jumping to the old 0x5FD644
    // landed inside the patched bytes and faulted (crash-probe case 18). On the skip path the
    // handler emulates the displaced `movups xmm0,[rax]` itself (rax is still the types BASE,
    // a committed pointer) and jumps to 0x5FD647, so the class materializes with a
    // bogus-but-readable byval_arg instead of faulting. Zeroing rax, as the game's own -1
    // sentinel does (`mov rax,rsi` with rsi==0), would make the emulated load deref [0].
    static constexpr uintptr_t kByvalArgLoadOffset   = 0x170; // 0x5FD640 mov rax,[rax+rcx*8]
    static constexpr uintptr_t kByvalArgRejoinOffset = 0x177; // 0x5FD647 after the displaced load+movups
    static_assert(kByvalArgRejoinOffset == kByvalArgLoadOffset + 7,
                  "byval_arg MidHook displaces the 4-byte load plus the 3-byte movups");

    // ------------------------------------------------------------------
    // Class::Init parent has_references merge -- the SECOND string-consumption
    // choke point (same UTF-16 corruption family as the two types[] index reads,
    // but on klass->parent instead of a TypeIndex). The function entered at
    // 0x5D88D0 (in .text, RVA = file offset + 0xC00) reads klass->parent
    // (Il2CppClass offset 0x58) and merges the parent's `has_references` bit
    // (byte 0x135, bit 0x20) into the klass:
    //
    //   0x5D88F7  mov rbx,rcx             ; rbx = klass
    //   0x5D88FA  cmp qword [rcx+0x58],0  ; klass->parent == 0?
    //   0x5D88FF  je 0x5D8950             ; -> default flags (parent absent)
    //   0x5D8901  movzx edx,byte [rcx+0x135]  ; dl = klass->flags[0x135]
    //   0x5D8908  mov rax,qword [rcx+0x58]    ; rax = klass->parent
    //   0x5D890C  movzx ecx,byte [rax+0x135]  ; cl = parent->flags[0x135]  <<< hook
    //   ... merges bit 0x20 (has_references) into [rbx+0x135] ...
    //
    // A runtime-garbage parent -- the UTF-16 fragment 0x74003A00220064 ("d\":t")
    // -- passes the `cmp [rcx+0x58],0` guard (it is != 0) and the raw
    // `[rax+0x135]` read faults at a variable unmapped address. This guard reads
    // the parent pointer (rax) at the hook, validates it as a readable class
    // pointer, and on a garbage value jumps to the SAME `je` rejoin (0x5D8950)
    // the game uses for "parent absent" -- so klass->has_references stays
    // unmerged and the default-alignment path runs, byte-for-byte consistent.
    static constexpr uintptr_t kParentFlagEntryRva     = 0x5F3890;
    static constexpr uintptr_t kParentFlagLoadOffset   = 0x3C; // 0x5D890C movzx ecx,[rax+0x135]
    static constexpr uintptr_t kParentFlagRejoinOffset = 0x80; // 0x5D8950 je target at 0x5D88FF

    // Class::Init fields[] type read (the THIRD string-consumption choke point in this
    // function -- the same UTF-16 corruption family, but on klass->fields instead of
    // klass->parent):
    //
    //   0x5D8990  movzx ecx,r14w           ; ecx = field index i
    //   0x5D8994  shl rcx,5                ; rcx = i * sizeof(FieldInfo) (0x20)
    //   0x5D8998  mov rax,[rbx+0x80]       ; rax = klass->fields (Il2CppClass offset 0x80)
    //   0x5D899F  mov rax,[rcx+rax+8]      ; rax = fields[i].type  <<< hook
    //   0x5D89A4  test byte [rax+8],0x10   ; fields[i].type->... flag probe
    //
    // The loop is guarded only by `cmp word [rbx+0x124],0; je 0x5d8dc1` (field_count==0),
    // which handles the legitimate "no fields" case. A null/garbage fields pointer with a
    // nonzero field_count passes that guard and the raw `[rcx+rax+8]` read faults at
    // fields + i*0x20 + 8 (0x8 for i=0, null fields). This guard validates the effective
    // address at the hook, and on a garbage value jumps to the SAME `je` rejoin
    // (0x5D8DC1) the game uses for "no fields" -- so ALL field processing (this loop and
    // the later 0x5D8C40/0x5D8CA0/0x5D8D10 loops that also dereference [rbx+0x80]) is
    // skipped, byte-for-byte consistent with field_count == 0.
    static constexpr uintptr_t kFieldsReadLoadOffset   = 0xCF;  // 0x5D899F mov rax,[rcx+rax+8]
    static constexpr uintptr_t kFieldsReadRejoinOffset = 0x4F1; // 0x5D8DC1 je target at 0x5D8969

    // HasParentUnsafe typeHierarchy load (inlined helper entered at 0x646C40,
    // called from Class::IsAssignableFrom's interface walker at 0x6466E1 and
    // 0x646BE6):
    //
    //   0x646C97  movzx ecx,al          ; rcx = parent->typeHierarchyDepth
    //   0x646C9A  mov rax,[r8+0xb0]     ; rax = klass->typeHierarchy   <<< hook
    //   0x646CA1  cmp [rax+rcx*8-8],rdx ; reads hierarchy[depth-1]
    //   0x646CA6  jne 0x646CE1          ; -> return false epilogue
    //
    // On a recycled klass (name=null, initialized bit cleared, typeHierarchy
    // overwritten by a length/UTF-16 payload), waiting for the AV at 0x646CA1
    // (crash-probe case 5) pays a first-chance exception on every check and
    // leaves the caller's stale entry in place (2026-12-16 pid 18536: 23 case-5
    // + 14 case-16 catches over 27 epochs). Validating at 0x646C9A jumps
    // straight to the function's own return-false epilogue (0x646CE1) before
    // any dereference faults; case 5 stays as the backstop.
    static constexpr uintptr_t kHasParentEntryRva      = 0x661C00;
    static constexpr uintptr_t kHasParentLoadOffset    = 0x5A; // 0x646C9A mov rax,[r8+0xb0]
    static constexpr uintptr_t kHasParentFalseOffset   = 0xA1; // 0x646CE1 return-false epilogue

    // SetupFields field-build loop load (the FIFTH choke point, in a DIFFERENT
    // function entered at 0x5D8EA0 -- the helper that MetadataCalloc's the
    // per-field array (field_count word [rcx+0x124] * 0x20, call at 0x5D8EF3)
    // and fills one 0x20-byte entry per field, looping back to 0x5D8F50):
    //
    //   0x5D8F9C  movsxd rcx,[r10+0x90] ; rcx = metadata offset (garbage when
    //                                   ; the registration block was recycled)
    //   0x5D8FA5  add rax,r11           ; rax = computed base + index
    //   0x5D8FA8  movsxd r12,[rcx+rax]  ; <<< hook (4 bytes)
    //
    // 2026-12-15 pid 17908: rcx=0x13B6674 garbage offset, fault READ exactly
    // rcx+rax at a variable unmapped address, reached the unhandled filter
    // (crash-probe case 12 now covers it as backstop). This guard validates the
    // effective address at the hook and on a garbage value jumps to the
    // function's own loop-exit restore block (0x5D9095) -- NOT the fields
    // rejoin above (0x5D8DC1 is in the other function's frame): the exit block
    // restores every callee-saved register from the entry stack slots and
    // returns the MetadataCalloc base in rax, entries past the current field
    // stay calloc-zeroed. klass is r14 (mov r14,rcx at 0x5D8EB6).
    static constexpr uintptr_t kFieldBuildEntryRva      = 0x5F3E60;
    static constexpr uintptr_t kFieldBuildLoadOffset    = 0x108; // 0x5D8FA8 movsxd r12,[rcx+rax]
    static constexpr uintptr_t kFieldBuildRejoinOffset  = 0x1F5; // 0x5D9095 loop-exit restores
    static constexpr uintptr_t kFieldBuildReturnAddrOffset = 0x108; // push r14 + sub rsp,0x100

    // Same helper, types-index load a few instructions later in the loop body:
    //
    //   0x5D9009  movsxd rcx,eax        ; rcx = sign-extended tagged dword
    //   0x5D900C  mov rax,[r9+0x38]     ; rax = types[] base (r9 = registration)
    //   0x5D9010  mov r8,[rax+rcx*8]    ; <<< hook (4 bytes)
    //   0x5D9014  movsxd rdx,[r10+0x24] ; <<< rejoin (the index==-1 arm's target)
    //
    // The game's own guard is `cmp eax,-1` (r13d) at 0x5D8FFF: only the
    // legitimate -1 takes the r8=0 path. A garbage index (2026-12-15 pid 25492:
    // rcx=0xFFFFFFFFBEAE88D2) faults at types_base + index*8. This guard
    // validates the sign-extended index against the registration fullCount and
    // on garbage reproduces the -1 arm exactly (r8=0, continue at 0x5D9014).
    static constexpr uintptr_t kFieldBuildTypesLoadOffset   = 0x170; // 0x5D9010 mov r8,[rax+rcx*8]
    static constexpr uintptr_t kFieldBuildTypesRejoinOffset = 0x174; // 0x5D9014 movsxd rdx,[r10+0x24]

    // Class-init family byval-type read (the FOURTH string-consumption choke point --
    // the same UTF-16 corruption family, but on the typeDef's byvalTypeIndex instead of
    // klass->parent / klass->fields). The function entered at 0x5D93F0 reads the
    // typeDef's byvalTypeIndex (Il2CppTypeDefinition offset 0x08, a TypeIndex) and loads
    // types[byvalTypeIndex] into rdi:
    //
    //   0x5D9648  movups xmm0,[rax]         ; typeDef[0..15] (nameIndex, namespaceIndex,
    //                                        ;  byvalTypeIndex, declaringTypeIndex)
    //   0x5D965B  movd   eax,xmm0           ; eax = nameIndex
    //   0x5D965F  psrldq xmm0,8             ; xmm0 low dword = typeDef+0x08 = byvalTypeIndex
    //   0x5D966E  movd   eax,xmm0           ; eax = byvalTypeIndex
    //   0x5D9672  cmp    eax,-1             ; only the legitimate -1 is skipped
    //   0x5D9675  jne    0x5D967C
    //   0x5D9677  mov    rdi,r14            ; -1 sentinel: rdi = 0 (r14 == 0)
    //   0x5D967A  jmp    0x5D968E
    //   0x5D967C  movsxd rdx,eax            ; rdx = sign-extended byvalTypeIndex
    //   0x5D967F  mov    rax,[rip+...]      ; rax = registration
    //   0x5D9686  mov    rcx,[rax+0x38]     ; rcx = types base
    //   0x5D968A  mov    rdi,[rcx+rdx*8]    ; rdi = types[byvalTypeIndex]  <<< hook
    //   0x5D968E  psrldq xmm1,8             ; (relocated into the hook trampoline)
    //   0x5D9693  mov    ecx,0x7fff         ; <<< rejoin (first byte after the patch)
    //   ...
    //   0x5D976A  mov    [rbx+8],rdi        ; klass->byval_arg = rdi
    //
    // The `cmp eax,-1` / `jne` at 0x5D9672/0x5D9675 only skips the legitimate -1, so a
    // garbage index (e.g. 0x1A07BC75, a positive OOB, or a negative "ectidl" UTF-16
    // fragment) reaches the load: the address is types_base + index*8, a variable
    // unmapped address. This guard validates the index and, on an OOB/negative index,
    // sets rdi = 0 (reproducing `mov rdi,r14`, since r14 == 0 here) and jumps to the
    // rejoin (0x5D9693) -- byte-for-byte the -1 sentinel, so [rbx+8] stores null.
    //
    // REJOIN IS 0x5D9693, NOT 0x5D968E. The load `mov rdi,[rcx+rdx*8]` is 4 bytes and the
    // following `psrldq xmm1,8` is 5, so this MidHook's inline hook relocates BOTH
    // (0x5D968A..0x5D9692, 9 bytes) to fit its 5-byte E9 jump -- overwriting 0x5D968E with
    // the jump's rel32 high byte. Jumping to 0x5D968E therefore decodes patched garbage and
    // faults (2026-12-06: READ of a garbage address at RIP GameAssembly+0x5D968E). 0x5D9693
    // is the first instruction after the patch, where the valid path (through the trampoline)
    // and the -1 sentinel path (after its own psrldq) both continue. Skipping the relocated
    // psrldq leaves r12 = typeDef[16..23] instead of typeDef[24..31] at 0x5D9698; benign here,
    // because that value only feeds a name/method index for a typeDef already proven corrupt,
    // while the null byval_arg store (0x5D976A) depends only on the zeroed rdi.
    //
    // NOTE: at this site the registration pointer is in RAX (loaded at 0x5D967F), NOT
    // rdi like the materializer sites -- rdi here is the metadata base loaded at
    // 0x5D9621, about to be overwritten by the byval type.
    static constexpr uintptr_t kByvalEntryRva     = 0x5F43B0;
    static constexpr uintptr_t kByvalLoadOffset   = 0x29A; // 0x5D968A mov rdi,[rcx+rdx*8]
    static constexpr uintptr_t kByvalRejoinOffset = 0x2A3; // 0x5D9693 mov ecx,0x7fff (post-patch)

    // SetupFields' generic-class branch (helper entered at 0x5D90F0, shifted to
    // 0x5F3EC0 on 1.4.0.0.49581):
    //
    //   0x5F3F02  cmp qword ptr [rdi+0x60], 0     ; klass->generic_class <<< hook
    //   0x5F3F12  mov rax, [rdi+0x60]
    //   0x5F3F18  mov rcx, [rax]                  ; gclass->type
    //   0x5F3F24  mov rcx, [rcx]                  ; type->data.typeHandle
    //   0x5F3F27  call 0x617770                   ; handle -> TypeDefinitionIndex
    //   0x5F3F2E  call 0x6177B0                   ; types[index] -> Il2CppClass*
    //
    // On a stale/freed generic_class the pointer chain yields a garbage index and
    // the 0x5F3F2E call faults inside 0x6177DB.  The guard validates the chain
    // and, when invalid, zeros generic_class so the following original `cmp`
    // takes the game's own non-generic path (0x5F400D).  Observed 2026-12-28
    // raid-start crash: READ of 0x190E0255368 at 0x6177DB with index
    // 0xFFFFFFFFFBFC990B, stack 0x5F3F33 -> 0x5F3F2E.
    static constexpr uintptr_t kSetupFieldsEntryRva = 0x5F40B0;
    static constexpr uintptr_t kSetupFieldsGenericClassCheckOffset = 0x42;
    static constexpr uintptr_t kTypeIndexFromHandleRva = 0x617960; // leaf: typeHandle -> TypeDefinitionIndex

    // ---------------------------------------------------------------- gate ----

    // Default ON; only an explicit TA_CATCH_TYPES_INFLATION=0 at process start disables it (the
    // same "=0 disables" shape as TA_CATCH_SC_POSITION / TA_CATCH_FREED_TYPE /
    // TA_CATCH_TYPES_SLOT / TA_CATCH_KLASS_CLOBBER). Read once at install(), never on the hot path.
    inline bool compute_enabled() {
        const std::string v = config_get("TA_CATCH_TYPES_INFLATION");
        return v.empty() || v[0] != '0';
    }

    // ---------------------------------------------------------------- fault-safe read ---

    // Fault-safe 4-byte read of a registration field (typesCount @+0x30, genericInstsCount
    // @+0x10). The registration pointer (rdi) is valid in the normal flow -- it is the static
    // s_Il2CppMetadataRegistration, and the materializer probe already reads [rdi+0x38] at the
    // adjacent site -- but a corrupt registration must never turn this guard itself into a new
    // fault source, so the read is VirtualQuery-gated then __try-guarded (the same two-stage shape
    // as crash_probe.h's safe_read and class_init_observe.h's mailbox read). __try is only legal
    // in a frame that needs no object destruction, so the guarded dereference is isolated in this
    // no-destructor helper (MEMORY_BASIC_INFORMATION is a POD).
    inline bool safe_read_u32(uintptr_t addr, uint32_t* out) {
        if (!addr || !out) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
        __try {
            *out = *reinterpret_cast<const uint32_t*>(addr);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // Fault-safe 16-bit write, the write twin of safe_read_u32 (same
    // VirtualQuery + __try shape). Used by hk_field_build_load to zero a
    // klass field_count word on the loop-exit path.
    inline bool safe_write_u16(uintptr_t addr, uint16_t v) {
        if (!addr) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
        __try {
            *reinterpret_cast<volatile uint16_t*>(addr) = v;
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // Fault-safe 8-byte write, the write twin of safe_read_u64.
    inline bool safe_write_u64(uintptr_t addr, uint64_t v) {
        if (!addr) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
        __try {
            *reinterpret_cast<volatile uint64_t*>(addr) = v;
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // Fault-safe 8-byte read, the same VirtualQuery + __try shape as safe_read_u32.
    inline bool safe_read_u64(uintptr_t addr, uint64_t* out) {
        if (!addr || !out) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
        __try {
            *out = *reinterpret_cast<const uint64_t*>(addr);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // Name the materializer/init caller as "GameAssembly+0x<RVA>", falling back to
    // raw hex when the module base is not yet resolved. The return address is always
    // a GameAssembly code site (the materializer and Class::Init are both GameAssembly
    // functions), and by the time a real corruption skip fires il2cpp_offsets::init()
    // has long set module_base/module_size.
    inline std::string format_return_address(uint64_t ret) {
        const uintptr_t base = reinterpret_cast<uintptr_t>(il2cpp_offsets::module_base);
        const uintptr_t size = static_cast<uintptr_t>(il2cpp_offsets::module_size);
        if (base && size && ret >= base && ret < base + size)
            return std::format("GameAssembly+0x{:X}", ret - base);
        return std::format("0x{:X}", ret);
    }

    // Decode a garbage types[] index as the freed/recycled bytes it actually is: a
    // recycled UTF-16LE string/pointer fragment (e.g. declaringType 0x6D007469 = "it"+"m",
    // byval 0xE5F33F60 = "ectidl"). The index is a uint32_t, so the bounded 8-byte decode
    // zero-extends it and only the low 4 bytes are non-zero. Two views of the same raw
    // bytes, each allocation-free (the caller's two stack buffers are filled):
    //   * ascii -- each byte (little-endian order) as a printable ASCII char (0x20..0x7E)
    //     or '.', 8 chars;
    //   * utf16 -- each 2-byte little-endian unit as a printable ASCII char or '.', 4 chars.
    // `ascii_out` needs >= 9 bytes, `utf16_out` needs >= 5 bytes.
    inline void format_index_bytes(uint32_t index, char* ascii_out, size_t ascii_cap,
                                   char* utf16_out, size_t utf16_cap) {
        const uint64_t raw = static_cast<uint64_t>(index);
        size_t i = 0;
        for (; i < 8 && i + 1 < ascii_cap; ++i) {
            const uint8_t b = static_cast<uint8_t>((raw >> (i * 8)) & 0xFFu);
            ascii_out[i] = (b >= 0x20u && b <= 0x7Eu) ? static_cast<char>(b) : '.';
        }
        ascii_out[i] = '\0';
        size_t j = 0;
        for (; j < 4 && j + 1 < utf16_cap; ++j) {
            const uint16_t u = static_cast<uint16_t>((raw >> (j * 16)) & 0xFFFFu);
            utf16_out[j] = (u >= 0x20u && u <= 0x7Eu) ? static_cast<char>(u) : '.';
        }
        utf16_out[j] = '\0';
    }

    // ---------------------------------------------------------------- classification ---

    // GameAssembly's mapped extent, read ONCE and cached: base (GetModuleHandleW) plus
    // SizeOfImage read straight off the mapped PE header -- the same loader-independent
    // read the boot gates already use (GetModuleHandleW works for the manual-mapped image,
    // and a disk-image module always carries its DOS/NT headers). This is the classifier's
    // bound: a STATIC Il2CppClass lives inside GameAssembly's own .data/.rdata (static
    // metadata), while an INFLATED generic class's Il2CppClass is allocated on the Boehm GC
    // heap -- OUTSIDE the module -- and is exactly the freed/recycled candidate whose parent
    // index reads back as garbage. Cached once (function-local static), so the skip path
    // reads two cached values: no loader API and no allocation on the hot path.
    struct klass_region_extent {
        uintptr_t base = 0;
        uintptr_t end  = 0;
    };
    inline const klass_region_extent& klass_region_extent_cached() {
        static const klass_region_extent ext = [] {
            klass_region_extent e;
            const HMODULE ga = GetModuleHandleW(L"GameAssembly.dll");
            if (!ga) return e;
            e.base = reinterpret_cast<uintptr_t>(ga);
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(e.base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE) return e;
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(e.base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE || !nt->OptionalHeader.SizeOfImage) return e;
            e.end = e.base + nt->OptionalHeader.SizeOfImage;
            return e;
        }();
        return ext;
    }

    // Classify WHERE the Il2CppClass* lives. Inside GameAssembly's mapped image it is a
    // static metadata class (the runtime's fixed .data/.rdata class table); outside it the
    // class struct is Boehm-GC-heap memory -- an inflated generic, now freed/recycled. That
    // is the exact question the "types-inflation: skipped parent index" family leaves open:
    // a static class's slot was overwritten (write side), or a heap class was collected and
    // its parent/klassIndex read back as a recycled index (read side). Returns a stable,
    // greppable label, never null.
    inline const char* classify_klass_region(uintptr_t klass) {
        const klass_region_extent& ext = klass_region_extent_cached();
        if (ext.base && ext.end && klass >= ext.base && klass < ext.end)
            return "static-metadata";
        return "boehm-heap";
    }

    // Emit the freed-slot match lines for a skip victim class, gated on the class
    // living on the Boehm GC heap (a static-metadata class is fixed in GameAssembly,
    // not freed, so a match against it answers a different question). Three lines:
    //   * "action-ring match" -- did WE touch the freed object (module/action_ring.h);
    //   * "boehm-alloc match" -- when was this klass allocated and by WHOM
    //     (il2cpp/class_init_ledger.h's MetadataCalloc ring: EVERY metadata alloc,
    //     not just CreateClass, keyed by addr + size + seq + caller);
    //   * "create-ring match" -- was this klass one of the GenericClass::CreateClass
    //     births we watched being inflated (exact base preferred; the victim klass
    //     is by construction a CreateClass birth when it is an inflated generic,
    //     so this line answers even when the MetadataCalloc ring evicted it).
    // Observe-only: scans all three rings, emits through logger::warn, never
    // touches the hook context.
    inline void emit_action_ring_match_if_boehm(uintptr_t klass) {
        if (std::strcmp(classify_klass_region(klass), "boehm-heap") != 0) return;
        const uintptr_t victims[1] = { klass };
        char line[192];
        action_ring::format_match(victims, 1, line, sizeof(line));
        logger::warn(line);
        il2cpp::boehm_alloc_ring_format_match(
            victims, 1, reinterpret_cast<uintptr_t>(il2cpp_offsets::module_base),
            line, sizeof(line));
        logger::warn(line);
        il2cpp::create_class_ring_format_match(victims, 1, line, sizeof(line));
        logger::warn(line);
    }

    // Is the byte at `addr` readable (committed, not GUARD/NOACCESS)? Used to decide
    // whether the parent pointer (rax) at the 0x5D890C load is a live class pointer or
    // a garbage value (a UTF-16 fragment) whose [rax+0x135] read would fault.
    inline bool is_readable_byte(uintptr_t addr) {
        if (!addr) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
        return true;
    }

    // Fault-safe bounded C-string copy of klass->name (Il2CppClass offset 0x10).
    // The parent-flag hook runs on a game thread inside Class::Init, where klass is
    // normally live -- but the class whose parent is already corrupt can have a
    // stale name, so the copy is VirtualQuery-gated then __try-guarded, the same
    // two-stage shape as the other reads here. On any failure `out` is left as "".
    inline void read_klass_name(uintptr_t klass, char* out, size_t cap) {
        if (out) out[0] = '\0';
        if (!klass || !out || cap < 2) return;
        uint64_t name_ptr = 0;
        if (!safe_read_u64(klass + 0x10, &name_ptr) || !name_ptr) return;
        const uintptr_t addr = static_cast<uintptr_t>(name_ptr);
        if (!is_readable_byte(addr)) return;
        __try {
            size_t n = 0;
            const char* p = reinterpret_cast<const char*>(addr);
            for (; n + 1 < cap && p[n]; ++n) out[n] = p[n];
            out[n] = '\0';
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            out[0] = '\0';
        }
    }

    // Fault-safe read of the class's RAW Il2CppImage* (Il2CppClass offset 0x00). A freed /
    // recycled class's header is stale, so the read is VirtualQuery-gated then __try-guarded
    // (safe_read_u64, the same two-stage shape as every other read here); a failed read
    // yields 0 and false, never a fault.
    inline bool read_klass_image(uintptr_t klass, uint64_t* out) {
        if (!out) return false;
        *out = 0;
        if (!klass) return false;
        return safe_read_u64(klass + 0x00, out);
    }

    // Fault-safe bounded copy of the class's assembly (image) name: resolve klass->image
    // (offset 0x00) then image->name (Il2CppImage offset 0x00), the same two-stage shape as
    // crash_probe::read_klass_image_name. A half-built or freed class whose own name (offset
    // 0x10) is null can still be attributed to an assembly. On any failure `out` is left "".
    inline void read_klass_image_name(uintptr_t klass, char* out, size_t cap) {
        if (out) out[0] = '\0';
        if (!klass || !out || cap < 2) return;
        uint64_t image = 0;
        if (!read_klass_image(klass, &image) || !image) return;
        uint64_t name_ptr = 0;
        if (!safe_read_u64(static_cast<uintptr_t>(image) + 0x00, &name_ptr) || !name_ptr) return;
        const uintptr_t addr = static_cast<uintptr_t>(name_ptr);
        if (!is_readable_byte(addr)) return;
        __try {
            size_t n = 0;
            const char* p = reinterpret_cast<const char*>(addr);
            for (; n + 1 < cap && p[n]; ++n) out[n] = p[n];
            out[n] = '\0';
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            out[0] = '\0';
        }
    }

    // The materializer (Class::FromTypeDefinition, 0x5FD4D0) prologue is three pushes
    // (r12/r14/r15) + `sub rsp,0x120`, so its caller's return address sits at
    // [rsp + 0x138] at every point after the prologue -- including the two types[] load
    // sites this guard hooks. The MidHook context carries the original rsp, so the
    // return address is read straight off it. The Class::Init parent-merge function
    // (0x5D88D0) has five pushes + `sub rsp,0x190`, so ITS return address is 0x1B8 up.
    static constexpr uintptr_t kMaterializerReturnAddrOffset = 0x138;
    static constexpr uintptr_t kParentFlagReturnAddrOffset   = 0x1B8;
    // The class-init family byval body (0x5D93F0) spills `this` to [rsp+8] (no push),
    // then three pushes (rbp/rbx/r15) + `sub rsp,0x1e0`, so its caller's return address
    // is 0x18 + 0x1E0 = 0x1F8 above the post-prologue rsp.
    static constexpr uintptr_t kByvalReturnAddrOffset        = 0x1F8;

    // ---------------------------------------------------------------- state ---

    // Live MidHook objects, the resolved rejoin targets, the install flag, and the per-site
    // skip counters. Namespace-level so the hook objects stay alive for the process (their
    // destructors reset the hooks). The rejoin targets are captured at install time so the
    // handlers never re-derive them. The counters are atomics because the materializer can
    // run on more than one game thread. Logging is throttled (1st skip + every
    // kSkipLogStride-th, with the running total appended) so the skip COUNT -- the A/B
    // metric -- is measurable, which the old once-per-site latch made impossible.
    inline SafetyHookMid g_hook_parent;
    inline SafetyHookMid g_hook_declaring;
    inline uintptr_t g_parent_rejoin = 0;
    inline uintptr_t g_declaring_rejoin = 0;
    inline bool g_installed = false;
    inline std::atomic<uint64_t> g_parent_skips{0};
    inline std::atomic<uint64_t> g_declaring_skips{0};
    inline SafetyHookMid g_hook_parent_flag;
    inline uintptr_t g_parent_flag_rejoin = 0;
    inline std::atomic<uint64_t> g_parent_flag_skips{0};
    inline SafetyHookMid g_hook_fields;
    inline uintptr_t g_fields_rejoin = 0;
    inline std::atomic<uint64_t> g_fields_skips{0};
    inline SafetyHookMid g_hook_field_build;
    inline uintptr_t g_field_build_rejoin = 0;
    inline std::atomic<uint64_t> g_field_build_skips{0};
    inline SafetyHookMid g_hook_field_build_types;
    inline uintptr_t g_field_build_types_rejoin = 0;
    inline std::atomic<uint64_t> g_field_build_types_skips{0};
    inline SafetyHookMid g_hook_byval;
    inline uintptr_t g_byval_rejoin = 0;
    inline std::atomic<uint64_t> g_byval_skips{0};
    inline SafetyHookMid g_hook_byval_arg;
    inline uintptr_t g_byval_arg_rejoin = 0;
    inline std::atomic<uint64_t> g_byval_arg_skips{0};
    inline SafetyHookMid g_hook_hasparent;
    inline uintptr_t g_hasparent_false_rejoin = 0;
    inline std::atomic<uint64_t> g_hasparent_skips{0};
    inline SafetyHookMid g_hook_setup_generic_class;
    inline uintptr_t g_type_index_from_handle = 0;
    inline std::atomic<uint64_t> g_setup_generic_skips{0};

    constexpr uint64_t kSkipLogStride = 1000; // log skip #1 and every 1000th after

    inline bool skip_should_log(uint64_t total) {
        return total == 1 || (total % kSkipLogStride) == 0;
    }

    // SetupFields generic-class branch guard (site: 0x5F3F02 on 1.4.0.0.49581).
    // A stale/freed Il2CppGenericClass makes [klass+0x60] point at recycled
    // bytes; following gclass->type -> type->data through 0x617770 produces a
    // garbage TypeDefinitionIndex and 0x6177B0 then reads types[index] out of
    // bounds (the 2026-12-28 raid-start fatal: index=0xFFFFFFFFFBFC990B,
    // RIP 0x6177DB).  Validate the chain and zero generic_class when invalid so
    // the original `cmp [rdi+0x60],0` falls through to the game's own
    // non-generic SetupFields path.
    inline void hk_setup_fields_generic_class(safetyhook::Context& ctx) {
        const uintptr_t klass = ctx.rdi;
        uint64_t gclass = 0;
        if (!safe_read_u64(klass + 0x60, &gclass) || !gclass)
            return; // no generic class: original code takes 0x5F400D

        bool valid = true;
        uint64_t type = 0;
        uint64_t data = 0;
        if (!safe_read_u64(static_cast<uintptr_t>(gclass), &type) || !type) {
            valid = false;
        } else if (!safe_read_u64(static_cast<uintptr_t>(type), &data) || !data) {
            valid = false;
        } else {
            const uintptr_t type_addr = static_cast<uintptr_t>(type);
            if (!is_readable_byte(type_addr + 0xA)) {
                valid = false;
            } else {
                const uint8_t type_enum =
                    *reinterpret_cast<const uint8_t*>(type_addr + 0xA);
                // Il2CppGenericClass::type is the generic type DEFINITION: a
                // class or value type. Anything else is a recycled pointer.
                if (type_enum != 0x12 && type_enum != 0x11)
                    valid = false;
            }
            if (valid && !is_readable_byte(static_cast<uintptr_t>(data)))
                valid = false;
            if (valid && g_type_index_from_handle) {
                using type_index_fn = int (*)(void*);
                const auto to_index =
                    reinterpret_cast<type_index_fn>(g_type_index_from_handle);
                const int index = to_index(reinterpret_cast<void*>(static_cast<uintptr_t>(data)));
                // Type definitions live well below this bound in the current
                // image; negative or huge indices are recycled fragments.
                if (index < 0 || index >= 0x1000000)
                    valid = false;
            }
        }
        if (valid)
            return;

        (void)safe_write_u64(klass + 0x60, 0);
        // The non-generic field-builder (0x5F3C70) reaches 0x5FAD10 whenever
        // field_count is non-zero; on a recycled generic class that metadata
        // is not a valid TypeDefinition and faults at 0x5FAE32.  Make the
        // class look field-less as well: the builder's own first check
        // (field_count == 0 at +0x124) then returns null without touching that
        // metadata.  This mirrors hk_field_build_load's partial-materialisation
        // fallback.
        (void)safe_write_u16(klass + 0x124, 0);
        const uint64_t skip_total =
            g_setup_generic_skips.fetch_add(1, std::memory_order_relaxed) + 1;
        if (skip_should_log(skip_total)) {
            char name[96] = {};
            read_klass_name(klass, name, sizeof(name));
            logger::warn(std::format(
                "types-inflation: skipped invalid SetupFields generic_class "
                "(klass=0x{:X} name=\"{}\" gclass=0x{:X}); zeroed generic_class "
                "and field_count, continuing on the game's non-generic path; "
                "skip_total={}",
                klass, name, gclass, skip_total));
        }
    }

    // Read the array length fresh from a registration pointer (the same fields
    // hk_type_clobber_probe reads): typesCount @ [reg+0x30], genericInstsCount @ [reg+0x10].
    // fullCount = typesCount + genericInstsCount (the generic slots live past typesCount in the
    // same types[] allocation). Returns false -- and the caller returns untouched -- when the
    // registration is null/unreadable or typesCount reads back 0 (an invalid registration must
    // never produce a false positive against an unknown count).
    inline bool read_full_count_from(uintptr_t registration, uint64_t& out) {
        if (!registration) return false;
        uint32_t typesCount = 0;
        uint32_t genericInstsCount = 0;
        if (!safe_read_u32(registration + il2cpp::types_region_guard::kTypesCountOffset, &typesCount))
            return false;
        if (typesCount == 0) return false;
        safe_read_u32(registration + il2cpp::types_region_guard::kGenericInstsCountOffset,
                      &genericInstsCount);
        out = static_cast<uint64_t>(typesCount) + static_cast<uint64_t>(genericInstsCount);
        return true;
    }

    // Materializer wrapper: the registration pointer is live in rdi at the two types[]
    // load sites (0x5FD84E / 0x5FD87D).
    inline bool read_full_count(safetyhook::Context& ctx, uint64_t& out) {
        return read_full_count_from(ctx.rdi, out);
    }

    // The MidHook destination at the parent load (types[parentIndex], 0x5FD84E). The index is in
    // ebp (low 32 bits of rbp, from `movd ebp,xmm2` at 0x5FD838; `movsxd rax,ebp` at 0x5FD84B only
    // sign-extends a copy). On (uint32_t)index >= fullCount -- a garbage positive index, or a
    // garbage negative whose unsigned value is huge -- the handler redirects rip to the parent
    // rejoin (0x5FD867), skipping the load, the FromIl2CppType call, and the klass->parent store
    // in one jump, exactly as if the index were the legitimate -1 sentinel. Logging is
    // throttled (1st skip + every 1000th, with the running total), but the skip runs on
    // every OOB index.
    inline void hk_parent_load(safetyhook::Context& ctx) {
        uint64_t fullCount = 0;
        if (!read_full_count(ctx, fullCount)) return;
        const uint32_t index = static_cast<uint32_t>(ctx.rbp); // ebp = parentIndex
        if (index < fullCount) return;                          // valid: run the load
        const uint64_t skip_total = g_parent_skips.fetch_add(1, std::memory_order_relaxed) + 1;
        if (skip_should_log(skip_total)) {
            uint64_t ret = 0;
            (void)safe_read_u64(ctx.rsp + kMaterializerReturnAddrOffset, &ret);
            char name[96] = {};
            read_klass_name(ctx.rbx, name, sizeof(name));
            uint64_t image = 0;
            (void)read_klass_image(ctx.rbx, &image);
            char image_name[96] = {};
            read_klass_image_name(ctx.rbx, image_name, sizeof(image_name));
            char idx_ascii[16] = {};
            char idx_utf16[16] = {};
            format_index_bytes(index, idx_ascii, sizeof(idx_ascii), idx_utf16, sizeof(idx_utf16));
            logger::warn(std::format(
                "types-inflation: skipped parent index {} (0x{:X}; ascii=\"{}\"; utf16=\"{}\") "
                ">= fullCount {} "
                "ret={} klass=0x{:X} name=\"{}\" image=0x{:X} image_name=\"{}\" "
                "class_region={} rcx=0x{:X} rdi=0x{:X} rax=0x{:X} "
                "rbp=0x{:X} rsp=0x{:X} skip_total={}",
                index, index, idx_ascii, idx_utf16, fullCount,
                format_return_address(ret), ctx.rbx, name,
                image, image_name, classify_klass_region(ctx.rbx),
                ctx.rcx, ctx.rdi, ctx.rax, ctx.rbp, ctx.rsp, skip_total));
            emit_action_ring_match_if_boehm(ctx.rbx);
        }
        ctx.rip = g_parent_rejoin;
    }

    // The MidHook destination at the declaring-type load (types[declaringTypeIndex], 0x5FD87D).
    // The index is in eax (low 32 bits of rax, from `movd eax,xmm1` at 0x5FD86C; `cdqe` at
    // 0x5FD87B sign-extends it into the full rax used by the load). Same OOB test and same rejoin
    // semantics as the parent hook, targeting 0x5FD891 (klass->declaringType stays null).
    //
    // (The EAGER klass-clobber arm used to live here, but this site sits BEFORE the materializer's
    // FINAL parent store -- `mov [rbx+0x58],rax` at 0x5FD8CB, trap RIP 0x5FD8CF -- so arming DR0
    // here trapped that legitimate store on every class: 800+ WATCHPOINT HIT smoke lines. The
    // eager arm now lives on Class::Init's parent-flag hook at 0x5D890C, where the parent is
    // already final; see hk_parent_flag_load.)
    inline void hk_declaring_load(safetyhook::Context& ctx) {
        uint64_t fullCount = 0;
        if (!read_full_count(ctx, fullCount)) return;
        const uint32_t index = static_cast<uint32_t>(ctx.rax); // eax = declaringTypeIndex
        if (index < fullCount) return;                          // valid: run the load
        const uint64_t skip_total = g_declaring_skips.fetch_add(1, std::memory_order_relaxed) + 1;
        if (skip_should_log(skip_total)) {
            uint64_t ret = 0;
            (void)safe_read_u64(ctx.rsp + kMaterializerReturnAddrOffset, &ret);
            char name[96] = {};
            read_klass_name(ctx.rbx, name, sizeof(name));
            uint64_t image = 0;
            (void)read_klass_image(ctx.rbx, &image);
            char image_name[96] = {};
            read_klass_image_name(ctx.rbx, image_name, sizeof(image_name));
            char idx_ascii[16] = {};
            char idx_utf16[16] = {};
            format_index_bytes(index, idx_ascii, sizeof(idx_ascii), idx_utf16, sizeof(idx_utf16));
            logger::warn(std::format(
                "types-inflation: skipped declaringType index {} (0x{:X}; ascii=\"{}\"; utf16=\"{}\") "
                ">= fullCount {} "
                "ret={} klass=0x{:X} name=\"{}\" image=0x{:X} image_name=\"{}\" "
                "class_region={} rcx=0x{:X} rdi=0x{:X} rax=0x{:X} "
                "rbp=0x{:X} rsp=0x{:X} skip_total={}",
                index, index, idx_ascii, idx_utf16, fullCount,
                format_return_address(ret), ctx.rbx, name,
                image, image_name, classify_klass_region(ctx.rbx),
                ctx.rcx, ctx.rdi, ctx.rax, ctx.rbp, ctx.rsp, skip_total));
            emit_action_ring_match_if_boehm(ctx.rbx);
        }
        ctx.rip = g_declaring_rejoin;
    }

    // The MidHook destination at the Class::Init parent-flag read (0x5D890C,
    // `movzx ecx,byte [rax+0x135]`). rax = klass->parent (loaded at 0x5D8908 from
    // [rcx+0x58]); the load reads parent->flags[0x135] (has_references bit 0x20). A
    // garbage parent (a UTF-16 fragment like 0x74003A00220064 "d\":t") makes
    // [rax+0x135] fault. On an unreadable [rax+0x135] the handler redirects rip to the
    // parent==null rejoin (0x5D8950), treating the parent as absent -- the
    // has_references merge and the parent size reads are skipped, exactly as the
    // `je 0x5d8950` at 0x5D88FF does for a null parent.
    //
    // The CANONICAL branch (valid parent) is also the EAGER klass-clobber arm point:
    // here the materializer's own parent stores (0x5FD863 / 0x5FD8CB) have both
    // completed, so arming DR0..DR3 on rbx+0x58 does not trap them -- the next write
    // into this class's parent is the wild store, caught with its writer RIP. The
    // non-canonical branch keeps the reactive publish_victim (the parent is already
    // corrupt there; on_frame arms it for the NEXT write).
    inline void hk_parent_flag_load(safetyhook::Context& ctx) {
        const uintptr_t klass  = ctx.rbx; // == ctx.rcx at the hook (mov rbx,rcx @ 0x5D88F7)
        const uintptr_t parent = ctx.rax; // klass->parent (loaded at 0x5D8908)
        if (is_readable_byte(parent + 0x135)) {
            // Canonical branch: parent is a valid, finalized class pointer. Arm the
            // hardware write-watchpoint on klass+0x58 now (on the current Class::Init
            // thread) so the NEXT write into this parent -- the wild store -- faults
            // with its writer RIP. Observe-only and orthogonal to the flag merge.
            klass_clobber::arm_eager(klass);
            return; // valid parent: run the load
        }

        // Publish the victim class BEFORE the (throttled) log: klass_clobber must arm
        // DR0..DR3 on this class even if the log line has already been written once
        // for an earlier class. Observe-only (records the pointer, never Class::Init).
        klass_clobber::publish_victim(klass);

        const uint64_t skip_total = g_parent_flag_skips.fetch_add(1, std::memory_order_relaxed) + 1;
        if (skip_should_log(skip_total)) {
            uint64_t ret = 0;
            (void)safe_read_u64(ctx.rsp + kParentFlagReturnAddrOffset, &ret);
            char name[96] = {};
            read_klass_name(klass, name, sizeof(name));
            uint64_t image = 0;
            (void)read_klass_image(klass, &image);
            char image_name[96] = {};
            read_klass_image_name(klass, image_name, sizeof(image_name));
            logger::warn(std::format(
                "types-inflation: skipped parent has_references read (garbage parent "
                "0x{:X}) at 0x5D890C; klass=0x{:X} name=\"{}\" image=0x{:X} "
                "image_name=\"{}\" class_region={} ret={} rcx=0x{:X} "
                "rdi=0x{:X} rsp=0x{:X}; victim published to klass-clobber skip_total={}",
                parent, klass, name, image, image_name, classify_klass_region(klass),
                format_return_address(ret), ctx.rcx, ctx.rdi, ctx.rsp, skip_total));
            emit_action_ring_match_if_boehm(klass);
        }
        ctx.rip = g_parent_flag_rejoin;
    }

    // The MidHook destination at the Class::Init fields[] type read (0x5D899F,
    // `mov rax,[rcx+rax+8]`). rax = klass->fields (loaded at 0x5D8998 from [rbx+0x80]),
    // rcx = i*0x20 (field index * sizeof(FieldInfo)). The load reads fields[i].type
    // (FieldInfo.type @+8). A null/garbage fields pointer makes [rcx+rax+8] fault at
    // fields + i*0x20 + 8 (0x8 for i=0). On an unreadable effective address the handler
    // redirects rip to the field_count==0 rejoin (0x5D8DC1), treating the class as having
    // no fields -- ALL field processing (this loop and the later 0x5D8C40/0x5D8CA0/0x5D8D10
    // loops) is skipped, exactly as the `je 0x5d8dc1` at 0x5D8969 does for a zero
    // field_count. The class is published to klass_clobber so its parent stays under a
    // hardware write-watchpoint (the same wild store that nulled fields can also target
    // parent).
    inline void hk_fields_load(safetyhook::Context& ctx) {
        const uintptr_t klass = ctx.rbx;                 // == ctx.rcx at entry (mov rbx,rcx @ 0x5D88F7)
        const uintptr_t ea    = ctx.rcx + ctx.rax + 8;   // fields[i].type address
        if (is_readable_byte(ea)) return;                // valid fields pointer: run the load

        // Publish the victim class BEFORE the (throttled) log: klass_clobber must arm
        // DR0..DR3 on this class even if the log line has already been written once
        // for an earlier class. Observe-only (records the pointer, never Class::Init).
        klass_clobber::publish_victim(klass);

        const uint64_t skip_total = g_fields_skips.fetch_add(1, std::memory_order_relaxed) + 1;
        if (skip_should_log(skip_total)) {
            uint64_t ret = 0;
            (void)safe_read_u64(ctx.rsp + kParentFlagReturnAddrOffset, &ret);
            char name[96] = {};
            read_klass_name(klass, name, sizeof(name));
            uint64_t image = 0;
            (void)read_klass_image(klass, &image);
            char image_name[96] = {};
            read_klass_image_name(klass, image_name, sizeof(image_name));
            logger::warn(std::format(
                "types-inflation: skipped fields[] type read (garbage fields pointer "
                "0x{:X} at index*0x20=0x{:X}) at 0x5D899F; klass=0x{:X} name=\"{}\" "
                "image=0x{:X} image_name=\"{}\" class_region={} ret={} rcx=0x{:X} "
                "rdi=0x{:X} rsp=0x{:X}; victim published to klass-clobber skip_total={}",
                ctx.rax, ctx.rcx, klass, name, image, image_name,
                classify_klass_region(klass), format_return_address(ret),
                ctx.rcx, ctx.rdi, ctx.rsp, skip_total));
            emit_action_ring_match_if_boehm(klass);
        }
        ctx.rip = g_fields_rejoin;
    }

    // The MidHook destination at the SetupFields field-build loop load
    // (0x5D8FA8, `movsxd r12,[rcx+rax]`, helper entered at 0x5D8EA0). rcx =
    // movsxd [r10+0x90] (a metadata offset; garbage when the registration
    // block was recycled by backend-URL bytes), rax = r11 + computed index.
    // The load reads a dword at rcx+rax; a garbage offset faults there at a
    // variable unmapped address (2026-12-15 pid 17908: fault = rcx+rax
    // exactly). On an unreadable effective address the handler redirects rip
    // to the loop-exit restore block (0x5D9095): callee-saved registers come
    // back from the entry stack slots and the function returns the
    // MetadataCalloc'd array base, trailing entries calloc-zeroed -- the
    // class materializes with a partial/zero field table instead of dying.
    // klass is r14 (saved from rcx at 0x5D8EB6).
    inline void hk_field_build_load(safetyhook::Context& ctx) {
        const uintptr_t klass = ctx.r14;
        const uintptr_t ea    = ctx.rcx + ctx.rax; // dword load address
        if (is_readable_byte(ea) && is_readable_byte(ea + 3)) return; // valid: run the load

        // Publish the victim class BEFORE the (throttled) log, like the sibling sites.
        klass_clobber::publish_victim(klass);

        const uint64_t skip_total = g_field_build_skips.fetch_add(1, std::memory_order_relaxed) + 1;
        if (skip_should_log(skip_total)) {
            uint64_t ret = 0;
            (void)safe_read_u64(ctx.rsp + kFieldBuildReturnAddrOffset, &ret);
            char name[96] = {};
            read_klass_name(klass, name, sizeof(name));
            uint64_t image = 0;
            (void)read_klass_image(klass, &image);
            char image_name[96] = {};
            read_klass_image_name(klass, image_name, sizeof(image_name));
            logger::warn(std::format(
                "types-inflation: skipped field-build offset load (garbage rcx=0x{:X} "
                "rax=0x{:X} ea=0x{:X}) at 0x5D8FA8; klass=0x{:X} name=\"{}\" "
                "image=0x{:X} image_name=\"{}\" class_region={} ret={} rcx=0x{:X} "
                "rax=0x{:X} rsp=0x{:X}; victim published to klass-clobber skip_total={}",
                ctx.rcx, ctx.rax, ea, klass, name, image, image_name,
                classify_klass_region(klass), format_return_address(ret),
                ctx.rcx, ctx.rax, ctx.rsp, skip_total));
            emit_action_ring_match_if_boehm(klass);
        }
        // Zero field_count ([klass+0x124]) so downstream field walks see "no
        // fields" and skip the calloc-zeroed trailing entries this loop-exit
        // return leaves behind (their null type pointers faulted downstream
        // at crash-probe case 19's site, pid 6524). Fault-safe write.
        (void)safe_write_u16(klass + 0x124, 0);
        ctx.rip = g_field_build_rejoin;
    }

    // The MidHook destination at the field-build types-index load (0x5D9010,
    // `mov r8,[rax+rcx*8]`, same helper as hk_field_build_load). rax =
    // [r9+0x38] (types[] base; r9 = the registration), rcx = movsxd of the
    // tagged dword read from [rdx+4]. The game's own guard is only
    // `cmp eax,-1` (the legitimate sentinel), so a garbage index reaches the
    // load and faults at types_base + index*8 (2026-12-15 pid 25492:
    // rcx=0xFFFFFFFFBEAE88D2). On an out-of-range index the handler sets
    // r8 = 0 -- the game's index==-1 arm (`xor r8d,r8d` at 0x5D9004) verbatim --
    // and continues at 0x5D9014. klass is r14.
    inline void hk_field_build_types_load(safetyhook::Context& ctx) {
        uint64_t fullCount = 0;
        if (!read_full_count_from(ctx.r9, fullCount)) return; // fail-open, like siblings
        const int64_t index = static_cast<int64_t>(ctx.rcx);
        if (index >= 0 && static_cast<uint64_t>(index) < fullCount) return; // valid: run the load

        const uintptr_t klass = ctx.r14;
        klass_clobber::publish_victim(klass);

        const uint64_t skip_total = g_field_build_types_skips.fetch_add(1, std::memory_order_relaxed) + 1;
        if (skip_should_log(skip_total)) {
            uint64_t ret = 0;
            (void)safe_read_u64(ctx.rsp + kFieldBuildReturnAddrOffset, &ret);
            char name[96] = {};
            read_klass_name(klass, name, sizeof(name));
            uint64_t image = 0;
            (void)read_klass_image(klass, &image);
            char image_name[96] = {};
            read_klass_image_name(klass, image_name, sizeof(image_name));
            logger::warn(std::format(
                "types-inflation: skipped field-build types index {} (0x{:X}) "
                ">= fullCount {} at 0x5D9010; klass=0x{:X} name=\"{}\" "
                "image=0x{:X} image_name=\"{}\" class_region={} ret={} rcx=0x{:X} "
                "rax=0x{:X} rsp=0x{:X}; victim published to klass-clobber skip_total={}",
                index, static_cast<uint64_t>(index), fullCount,
                klass, name, image, image_name,
                classify_klass_region(klass), format_return_address(ret),
                ctx.rcx, ctx.rax, ctx.rsp, skip_total));
            emit_action_ring_match_if_boehm(klass);
        }
        ctx.r8 = 0; // the game's index==-1 arm: xor r8d,r8d (0x5D9004)
        ctx.rip = g_field_build_types_rejoin;
    }

    // The MidHook destination at the class-init family byval-type load (0x5D968A,
    // `mov rdi,[rcx+rdx*8]`). rdx = sign-extended byvalTypeIndex (the typeDef's TypeIndex
    // at offset 0x08, from `movsxd rdx,eax` at 0x5D967C), rcx = types base (loaded at
    // 0x5D9686 from [rax+0x38]), and rax = the registration pointer (loaded at 0x5D967F).
    // The materializer's own `cmp eax,-1` / `jne` at 0x5D9672/0x5D9675 only skips the
    // legitimate -1, so a garbage index (a positive OOB like 0x1A07BC75, or a negative
    // "ectidl" fragment like 0xE5F33F60) reaches the load: the address is
    // types_base + index*8, a variable unmapped address. On a negative index OR an index
    // >= fullCount, the handler zeroes rdi (reproducing `mov rdi,r14` at 0x5D9677 --
    // r14 == 0 here, so this is the -1 sentinel's "absent" value) and redirects rip to
    // the rejoin (0x5D9693, the first instruction after this hook's 9-byte patch of the
    // load + `psrldq xmm1,8`), so the downstream `mov [rbx+8],rdi` (0x5D976A) stores
    // null byval_arg -- byte-for-byte the -1 case. r15 is the Il2CppClass*
    // (`mov r15,rcx` at 0x5D9413) and is published to klass_clobber so the class stays
    // under a hardware write-watchpoint.
    inline void hk_byval_load(safetyhook::Context& ctx) {
        uint64_t fullCount = 0;
        if (!read_full_count_from(ctx.rax, fullCount)) return;
        const int32_t  index = static_cast<int32_t>(static_cast<uint32_t>(ctx.rdx));
        const uint32_t uindex = static_cast<uint32_t>(index);
        // Valid: a non-negative TypeIndex strictly below fullCount. Reject both a
        // sign-extended negative (uindex is huge, so the unsigned arm alone would also
        // catch it -- the explicit negative arm is here to make the "sign bit set" case
        // unambiguous, per the crash 0xE5F33F60) and a garbage positive >= fullCount.
        if (index >= 0 && uindex < fullCount) return;

        // Publish the victim class BEFORE the (throttled) log: klass_clobber must arm
        // DR0..DR3 on this class even if the log line has already been written once for
        // an earlier class. Observe-only (records the pointer, never Class::Init).
        klass_clobber::publish_victim(ctx.r15);

        const uint64_t skip_total = g_byval_skips.fetch_add(1, std::memory_order_relaxed) + 1;
        if (skip_should_log(skip_total)) {
            uint64_t ret = 0;
            (void)safe_read_u64(ctx.rsp + kByvalReturnAddrOffset, &ret);
            char name[96] = {};
            read_klass_name(ctx.r15, name, sizeof(name));
            uint64_t image = 0;
            (void)read_klass_image(ctx.r15, &image);
            char image_name[96] = {};
            read_klass_image_name(ctx.r15, image_name, sizeof(image_name));
            char idx_ascii[16] = {};
            char idx_utf16[16] = {};
            format_index_bytes(uindex, idx_ascii, sizeof(idx_ascii), idx_utf16, sizeof(idx_utf16));
            logger::warn(std::format(
                "types-inflation: skipped byvalType index {} ({}) (0x{:X}; ascii=\"{}\"; utf16=\"{}\") "
                ">= fullCount {} "
                "at 0x5D968A; klass=0x{:X} name=\"{}\" image=0x{:X} image_name=\"{}\" "
                "class_region={} ret={} rcx=0x{:X} rdi=0x{:X} "
                "rax=0x{:X} rdx=0x{:X} rsp=0x{:X}; victim published to klass-clobber skip_total={}",
                index, uindex, uindex, idx_ascii, idx_utf16, fullCount,
                ctx.r15, name, image, image_name,
                classify_klass_region(ctx.r15), format_return_address(ret),
                ctx.rcx, ctx.rdi, ctx.rax, ctx.rdx, ctx.rsp, skip_total));
            emit_action_ring_match_if_boehm(ctx.r15);
        }
        ctx.rdi = 0; // reproduce `mov rdi, r14` (r14 == 0): null byval_arg
        ctx.rip = g_byval_rejoin;
    }

    // The MidHook destination at the materializer's byval_arg load (0x5FD640,
    // `mov rax,[rax+rcx*8]`). rcx = sign-extended byvalTypeIndex (the typeDef's TypeIndex at
    // offset 0x08, from `movd eax,xmm0` at 0x5FD627 + `movsxd rcx,eax` at 0x5FD639), rax =
    // types base (loaded at 0x5FD63C from [rdi+0x38]), rdi = registration, rbx = klass. The
    // materializer's own `cmp eax,-1` / `jne` at 0x5FD62F/0x5FD632 only skips the legitimate
    // -1, so a garbage index (a positive OOB like "Core" = 0x65726F43, or a sign-extended
    // negative) reaches the load: the address is types_base + index*8, a variable unmapped
    // address.
    //
    // The loaded result here is DEREFERENCED at the rejoin (0x5FD644) to copy the 16-byte
    // Il2CppType into klass->byval_arg (0x20) / klass->this_arg (0x30), so -- UNLIKE
    // hk_byval_load -- rax must NOT be zeroed: the game's own -1 sentinel (`mov rax,rsi` with
    // rsi==0) would make 0x5FD644 deref [0] and re-fault. Leaving rax as the types base makes
    // the rejoin read types[0..1] (a committed range), so the class materializes with a
    // bogus-but-readable byval_arg instead of faulting. The class (rbx) is published to
    // klass_clobber so its parent stays under a hardware write-watchpoint (the same wild store
    // that clobbered the typeDef can also target parent).
    inline void hk_byval_arg_load(safetyhook::Context& ctx) {
        uint64_t fullCount = 0;
        if (!read_full_count(ctx, fullCount)) return;
        const int32_t  index  = static_cast<int32_t>(static_cast<uint32_t>(ctx.rcx));
        const uint32_t uindex = static_cast<uint32_t>(index);
        // Valid: a non-negative TypeIndex strictly below fullCount. Reject both a
        // sign-extended negative (uindex is huge, so the unsigned arm alone would also catch
        // it) and a garbage positive >= fullCount ("Core" = 0x65726F43 is one of the latter).
        if (index >= 0 && uindex < fullCount) return;

        // Publish the victim class BEFORE the (throttled) log: klass_clobber must arm DR0..DR3
        // on this class even if the log line has already been written once for an earlier
        // class. Observe-only (records the pointer, never Class::Init).
        klass_clobber::publish_victim(ctx.rbx);

        const uint64_t skip_total = g_byval_arg_skips.fetch_add(1, std::memory_order_relaxed) + 1;
        if (skip_should_log(skip_total)) {
            uint64_t ret = 0;
            (void)safe_read_u64(ctx.rsp + kMaterializerReturnAddrOffset, &ret);
            char name[96] = {};
            read_klass_name(ctx.rbx, name, sizeof(name));
            uint64_t image = 0;
            (void)read_klass_image(ctx.rbx, &image);
            char image_name[96] = {};
            read_klass_image_name(ctx.rbx, image_name, sizeof(image_name));
            char idx_ascii[16] = {};
            char idx_utf16[16] = {};
            format_index_bytes(uindex, idx_ascii, sizeof(idx_ascii), idx_utf16, sizeof(idx_utf16));
            logger::warn(std::format(
                "types-inflation: skipped byval_arg index {} ({}) (0x{:X}; ascii=\"{}\"; utf16=\"{}\") "
                ">= fullCount {} "
                "at 0x5FD640; klass=0x{:X} name=\"{}\" image=0x{:X} image_name=\"{}\" "
                "class_region={} ret={} rcx=0x{:X} rdi=0x{:X} "
                "rax=0x{:X} rsp=0x{:X}; victim published to klass-clobber skip_total={}",
                index, uindex, uindex, idx_ascii, idx_utf16, fullCount,
                ctx.rbx, name, image, image_name,
                classify_klass_region(ctx.rbx), format_return_address(ret),
                ctx.rcx, ctx.rdi, ctx.rax, ctx.rsp, skip_total));
            emit_action_ring_match_if_boehm(ctx.rbx);
        }
        // Emulate the displaced `movups xmm0,[rax]` at 0x5FD644. rax is still the types base
        // here; the load cannot fault (unlike types[byvalTypeIndex]) because types[0..1] is a
        // committed range. If either read fails, zero both lanes so the bypass is
        // deterministic rather than carrying stale register state into byval_arg.
        uint64_t lo = 0, hi = 0;
        const bool lo_ok = safe_read_u64(ctx.rax, &lo);
        const bool hi_ok = safe_read_u64(ctx.rax + 8, &hi);
        if (!lo_ok || !hi_ok) {
            lo = 0;
            hi = 0;
        }
        ctx.xmm0.u64[0] = lo;
        ctx.xmm0.u64[1] = hi;
        ctx.rip = g_byval_arg_rejoin;
    }

    // The MidHook destination at HasParentUnsafe's `mov rax,[r8+0xb0]` (0x646C9A).
    // r8 = [type] & ~1 (masked by 0x646C7E), rcx = parent->typeHierarchyDepth
    // (movzx ecx,al at 0x646C97), rdx = parent. When the hierarchy slot the cmp at
    // 0x646CA1 reads is readable, return untouched so the trampoline runs the
    // displaced mov. When it is not (a recycled/freed class whose typeHierarchy is
    // garbage or null), jump to the 0x646CE1 return-false epilogue so the cmp never
    // faults.
    inline void hk_hasparent_load(safetyhook::Context& ctx) {
        const uintptr_t klass  = ctx.r8;
        const uint64_t  depth  = ctx.rcx;
        const uintptr_t parent = ctx.rdx;

        uint64_t hierarchy = 0;
        if (hasparent_hierarchy_slot_readable(klass, depth, &hierarchy))
            return; // canonical: run the displaced mov rax,[r8+0xb0]

        klass_clobber::publish_victim(klass);

        const uint64_t skip_total = g_hasparent_skips.fetch_add(1, std::memory_order_relaxed) + 1;
        if (skip_should_log(skip_total)) {
            uint64_t ret = 0;
            (void)safe_read_u64(ctx.rsp + 0x28, &ret);
            char name[96] = {};
            read_klass_name(klass, name, sizeof(name));
            if (!hierarchy) (void)safe_read_u64(klass + 0xb0, &hierarchy);
            logger::warn(std::format(
                "types-inflation: skipped stale HasParentUnsafe class 0x{:X} "
                "(name=\"{}\", depth={}, hierarchy=0x{:X}, parent=0x{:X}, "
                "class_region={} ret={}); returning false skip_total={}",
                klass, name, depth, hierarchy, parent,
                classify_klass_region(klass), format_return_address(ret), skip_total));
            emit_action_ring_match_if_boehm(klass);
        }
        ctx.rip = g_hasparent_false_rejoin;
    }

    // Install once, idempotently, at boot. As of the 2026-12 reorder it runs BEFORE
    // wait_for_domain_assemblies()/il2cpp_offsets::init() (see dllmain.cpp), so it covers the
    // materializer from the moment the metadata registration s_Il2CppMetadataRegistration->types[]
    // is first filled -- not only after init() returns. A MidHook (not an InlineHook) because each
    // target is mid-function: it needs the raw register context at the load, not a call-shaped
    // trampoline. StartDisabled so the trampoline is captured before any caller can reach the
    // handler, matching sc_position_guard.h / motion_nan_guard.h. The body is in GameAssembly's
    // encrypted executable sections (the materializer is in .text), ciphertext until the
    // whole-image decrypt, so install() waits on the decrypt-ready signal before resolving
    // module base + RVA (see il2cpp_offsets::code_body_rva_pre_init); a miss here is a real
    // miss, with the crash-probe cases 8/9/10 as the unchanged backstop.
    inline void install() {
        if (g_installed)
            return;

        if (!compute_enabled()) {
            logger::info("types-inflation guard DISABLED (TA_CATCH_TYPES_INFLATION=0); "
                "Class::FromTypeDefinition types[] index reads run unfiltered");
            return;
        }

        // Resolved PRE-INIT: install() now runs before il2cpp_offsets::init(), so
        // module_base/module_size are not set and the compatibility profile is not
        // loaded. The materializer RVA is a compile-time constant
        // (unity6_body::type_info_materializer = 0x618490) and -- unlike the
        // il2cpp_class_* cluster -- has no profile-override entry in the manifest,
        // so the fallback constant is exactly what unity6_body::addr() would have
        // resolved post-init. code_body_rva_pre_init() waits for the decrypt-ready
        // signal first (the body is .text, ciphertext until the whole-image
        // decrypt), then resolves module base + RVA straight off the mapped
        // GameAssembly module. Same fail-closed contract: a 0 body means the
        // module/decrypt never became available in time and the guard does not
        // install, leaving crash-probe cases 8/9/10 as the backstop.
        const uintptr_t body = il2cpp_offsets::code_body_rva_pre_init(
            il2cpp_offsets::unity6_body::type_info_materializer);
        if (!body) {
            logger::warn("types-inflation guard FAILED (no Class::FromTypeDefinition body)");
            return;
        }

        auto parent_created = safetyhook::MidHook::create(
            reinterpret_cast<void*>(body + kParentLoadOffset),
            &hk_parent_load,
            safetyhook::MidHook::StartDisabled);
        if (!parent_created) {
            logger::warn("types-inflation guard FAILED (parent mid hook)");
            return;
        }
        g_hook_parent = std::move(*parent_created);
        g_parent_rejoin = body + kParentRejoinOffset;
        if (!g_hook_parent.enable()) {
            logger::warn("types-inflation guard FAILED (parent enable)");
            return;
        }

        auto declaring_created = safetyhook::MidHook::create(
            reinterpret_cast<void*>(body + kDeclaringLoadOffset),
            &hk_declaring_load,
            safetyhook::MidHook::StartDisabled);
        if (!declaring_created) {
            logger::warn("types-inflation guard FAILED (declaring mid hook)");
            return;
        }
        g_hook_declaring = std::move(*declaring_created);
        g_declaring_rejoin = body + kDeclaringRejoinOffset;
        if (!g_hook_declaring.enable()) {
            logger::warn("types-inflation guard FAILED (declaring enable)");
            return;
        }

        // The materializer's byval_arg load (0x5FD640) -- the FIRST raw types[] index read,
        // before the parent and declaringType loads, guarded above. Same fail-closed contract:
        // a failed hook leaves crash-probe case 14 as the backstop, and fails the whole guard
        // (it is a primary types[] index read, not a secondary Class::Init read like the ones
        // below).
        auto byval_arg_created = safetyhook::MidHook::create(
            reinterpret_cast<void*>(body + kByvalArgLoadOffset),
            &hk_byval_arg_load,
            safetyhook::MidHook::StartDisabled);
        if (!byval_arg_created) {
            logger::warn("types-inflation guard FAILED (byval-arg mid hook)");
            return;
        }
        g_hook_byval_arg = std::move(*byval_arg_created);
        g_byval_arg_rejoin = body + kByvalArgRejoinOffset;
        if (!g_hook_byval_arg.enable()) {
            logger::warn("types-inflation guard FAILED (byval-arg enable)");
            return;
        }

        // Class::Init parent has_references merge (the second string-consumption choke
        // point). Same fail-closed contract: a 0 body / failed hook leaves the
        // crash-probe case 11 as the backstop, and never fails the whole guard (the
        // materializer hooks above are the primary types[] index guard).
        const uintptr_t parent_flag_body = il2cpp_offsets::code_body_rva_pre_init(
            kParentFlagEntryRva);
        if (parent_flag_body) {
            auto parent_flag_created = safetyhook::MidHook::create(
                reinterpret_cast<void*>(parent_flag_body + kParentFlagLoadOffset),
                &hk_parent_flag_load,
                safetyhook::MidHook::StartDisabled);
            if (parent_flag_created) {
                g_hook_parent_flag = std::move(*parent_flag_created);
                g_parent_flag_rejoin = parent_flag_body + kParentFlagRejoinOffset;
                if (!g_hook_parent_flag.enable()) {
                    logger::warn("types-inflation guard FAILED (parent-flag enable); "
                                 "crash-probe case 11 stays as the backstop");
                }
            } else {
                logger::warn("types-inflation guard FAILED (parent-flag mid hook); "
                             "crash-probe case 11 stays as the backstop");
            }

            // Class::Init fields[] type read (the third string-consumption choke point in
            // this function). Same fail-closed contract: a failed hook leaves crash-probe
            // case 12 as the backstop, and never fails the whole guard.
            auto fields_created = safetyhook::MidHook::create(
                reinterpret_cast<void*>(parent_flag_body + kFieldsReadLoadOffset),
                &hk_fields_load,
                safetyhook::MidHook::StartDisabled);
            if (fields_created) {
                g_hook_fields = std::move(*fields_created);
                g_fields_rejoin = parent_flag_body + kFieldsReadRejoinOffset;
                if (!g_hook_fields.enable()) {
                    logger::warn("types-inflation guard FAILED (fields enable); "
                                 "crash-probe case 12 stays as the backstop");
                }
            } else {
                logger::warn("types-inflation guard FAILED (fields mid hook); "
                             "crash-probe case 12 stays as the backstop");
            }
        } else {
            logger::warn(std::format(
                "types-inflation guard: no Class::Init parent-flag body "
                "(0x{:X}); crash-probe case 11 stays as the backstop",
                kParentFlagEntryRva));
        }

        // Class-init family byval-type read (the fourth string-consumption choke point,
        // in a DIFFERENT function from Class::Init's parent-flag/fields reads -- entered
        // at 0x5D93F0). Same fail-closed contract: a 0 body / failed hook leaves
        // crash-probe case 13 as the backstop, and never fails the whole guard.
        const uintptr_t byval_body = il2cpp_offsets::code_body_rva_pre_init(kByvalEntryRva);
        if (byval_body) {
            auto byval_created = safetyhook::MidHook::create(
                reinterpret_cast<void*>(byval_body + kByvalLoadOffset),
                &hk_byval_load,
                safetyhook::MidHook::StartDisabled);
            if (byval_created) {
                g_hook_byval = std::move(*byval_created);
                g_byval_rejoin = byval_body + kByvalRejoinOffset;
                if (!g_hook_byval.enable()) {
                    logger::warn("types-inflation guard FAILED (byval enable); "
                                 "crash-probe case 13 stays as the backstop");
                }
            } else {
                logger::warn("types-inflation guard FAILED (byval mid hook); "
                             "crash-probe case 13 stays as the backstop");
            }
        } else {
            logger::warn(std::format(
                "types-inflation guard: no byval-type body (0x{:X}); "
                "crash-probe case 13 stays as the backstop",
                kByvalEntryRva));
        }

        // SetupFields field-build loop load (the fifth choke point, in the helper
        // entered at 0x5D8EA0). Same fail-closed contract: a 0 body / failed hook
        // leaves crash-probe case 12 (second site) as the backstop, and never
        // fails the whole guard.
        const uintptr_t field_build_body = il2cpp_offsets::code_body_rva_pre_init(kFieldBuildEntryRva);
        if (field_build_body) {
            auto field_build_created = safetyhook::MidHook::create(
                reinterpret_cast<void*>(field_build_body + kFieldBuildLoadOffset),
                &hk_field_build_load,
                safetyhook::MidHook::StartDisabled);
            if (field_build_created) {
                g_hook_field_build = std::move(*field_build_created);
                g_field_build_rejoin = field_build_body + kFieldBuildRejoinOffset;
                if (!g_hook_field_build.enable()) {
                    logger::warn("types-inflation guard FAILED (field-build enable); "
                                 "crash-probe case 12 stays as the backstop");
                }
            } else {
                logger::warn("types-inflation guard FAILED (field-build mid hook); "
                             "crash-probe case 12 stays as the backstop");
            }

            // Same helper, types-index load at 0x5D9010 (pid 25492 fatal).
            // Same fail-closed contract: case 12 (third site) stays as backstop.
            auto field_build_types_created = safetyhook::MidHook::create(
                reinterpret_cast<void*>(field_build_body + kFieldBuildTypesLoadOffset),
                &hk_field_build_types_load,
                safetyhook::MidHook::StartDisabled);
            if (field_build_types_created) {
                g_hook_field_build_types = std::move(*field_build_types_created);
                g_field_build_types_rejoin = field_build_body + kFieldBuildTypesRejoinOffset;
                if (!g_hook_field_build_types.enable()) {
                    logger::warn("types-inflation guard FAILED (field-build-types enable); "
                                 "crash-probe case 12 stays as the backstop");
                }
            } else {
                logger::warn("types-inflation guard FAILED (field-build-types mid hook); "
                             "crash-probe case 12 stays as the backstop");
            }
        } else {
            logger::warn(std::format(
                "types-inflation guard: no field-build body (0x{:X}); "
                "crash-probe case 12 stays as the backstop",
                kFieldBuildEntryRva));
        }

        // Proactive HasParentUnsafe guard (0x646C9A): validate the class's
        // hierarchy before the load instead of paying a first-chance AV per check.
        const uintptr_t hasparent_body = il2cpp_offsets::code_body_rva_pre_init(
            kHasParentEntryRva);
        if (hasparent_body) {
            auto hp_created = safetyhook::MidHook::create(
                reinterpret_cast<void*>(hasparent_body + kHasParentLoadOffset),
                &hk_hasparent_load,
                safetyhook::MidHook::StartDisabled);
            if (hp_created) {
                g_hook_hasparent = std::move(*hp_created);
                g_hasparent_false_rejoin = hasparent_body + kHasParentFalseOffset;
                if (!g_hook_hasparent.enable()) {
                    logger::warn("types-inflation guard FAILED (hasparent enable); "
                                 "crash-probe case 5 stays as the backstop");
                } else {
                    logger::info("types-inflation guard: proactive HasParentUnsafe guard "
                                 "installed @ GameAssembly+0x646C9A");
                }
            } else {
                logger::warn("types-inflation guard FAILED (hasparent mid hook); "
                             "crash-probe case 5 stays as the backstop");
            }
        } else {
            logger::warn("types-inflation guard: no HasParentUnsafe body; "
                         "crash-probe case 5 stays as the backstop");
        }

        // SetupFields generic-class branch: validate klass->generic_class at
        // 0x5F3F02 before the game follows gclass->type -> types[index].  The
        // current 0x617770 helper converts a typeHandle to a TypeDefinitionIndex;
        // an invalid chain is neutralised by zeroing generic_class (the game then
        // takes its own non-generic path).
        const uintptr_t setup_fields_body =
            il2cpp_offsets::code_body_rva_pre_init(kSetupFieldsEntryRva);
        if (setup_fields_body) {
            const uintptr_t module_base = setup_fields_body - kSetupFieldsEntryRva;
            g_type_index_from_handle = module_base + kTypeIndexFromHandleRva;
            auto generic_created = safetyhook::MidHook::create(
                reinterpret_cast<void*>(
                    setup_fields_body + kSetupFieldsGenericClassCheckOffset),
                &hk_setup_fields_generic_class,
                safetyhook::MidHook::StartDisabled);
            if (generic_created) {
                g_hook_setup_generic_class = std::move(*generic_created);
                if (!g_hook_setup_generic_class.enable()) {
                    logger::warn("types-inflation guard FAILED (setup-generic enable); "
                                 "stale SetupFields generic_class stays unguarded");
                } else {
                    logger::info(std::format(
                        "types-inflation guard: SetupFields generic_class guard "
                        "installed @ GameAssembly+0x{:X}",
                        kSetupFieldsEntryRva + kSetupFieldsGenericClassCheckOffset));
                }
            } else {
                logger::warn("types-inflation guard FAILED (setup-generic mid hook)");
            }
        } else {
            logger::warn(std::format(
                "types-inflation guard: no SetupFields body (0x{:X}); "
                "stale generic_class stays unguarded",
                kSetupFieldsEntryRva));
        }

        g_installed = true;
        logger::info(std::format(
            "types-inflation guard installed on Class::FromTypeDefinition types[] index reads "
            "(byval_arg body+0x{:X} @ 0x618600, parent body+0x{:X} @ 0x61880E, "
            "declaringType body+0x{:X} @ 0x61883D, byvalType body+0x{:X} @ 0x5F464A)",
            kByvalArgLoadOffset, kParentLoadOffset, kDeclaringLoadOffset, kByvalLoadOffset));
    }

} // namespace types_inflation_guard
