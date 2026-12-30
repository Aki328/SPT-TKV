// The freed-type fault classifier's case 10: the SetupFields entry-point
// size_inited probe. Pins the widening made after the 2026-12-14 SPT crash
// (pid 15184), whose dispatch was already measured end to end:
//
//   AV READ 0x8860600038F at GameAssembly+0x5D90F7
//   `test byte ptr [rcx+0x136],1`   (SetupFieldsLocked entry, 7 bytes)
//   rcx = 0x88606000259             (garbage klass: freed block recycled
//                                    by backend-URL bytes, the family in
//                                    docs/UAF_REUSE_STATUS.md)
//
// Case 10 was gated on fault == -1 (klass holding the 0xFF...FEC9 sentinel,
// which wraps [klass+0x136] to -1). The 2026-12-14 garbage value is neither
// -1 nor small, so the gate missed and the fault reached the unhandled
// filter -- the probe printed the crash instead of swallowing it. The
// sibling probe on klass->parent (case 7, 0x5D9121) was already widened to
// RVA-pinned-alone for exactly this reason: the instruction's ONLY operand
// is [reg+0x136], so a fault there can only mean the class pointer is
// garbage, whatever value it currently holds. Case 10 now reads the same
// way, and its continuation (skip the 7-byte test, clear ZF, take the
// already-size_inited `jne`) is value-independent.
//
// Negatives that keep the pin honest:
//   * one byte past the test (0x5D90FE, the next instruction) with the same
//     garbage fault must NOT classify -- a region-wide match would swallow
//     unrelated faults in SetupFieldsLocked's body;
//   * a WRITE at the pinned RVA must NOT classify (READ arms only);
//   * a non-AV code at the pinned RVA must NOT classify.
// The -1 sentinel arm stays as the regression control: it classified before
// the widening and must still classify after, so the widening can only be
// seen to have ADDED the variable-garbage arms, not replaced the old one.
//
// ALSO PINNED HERE: case 12's second site, the SetupFields field-build loop
// load at GameAssembly+0x5D8FA8 (`movsxd r12,[rcx+rax]`, function entered at
// 0x5D8EA0) -- the 2026-12-15 raid-load fatal (pid 17908: READ fault
// 0x2CDCCA77BB4 = rcx+rax with rcx a garbage offset from [r10+0x90]) that
// reached the unhandled filter while its siblings (cases 11/12/18) were
// being caught around it. It folds into case 12 (same garbage-fields family)
// but its continuation rejoin differs: the field-build function's own
// loop-exit restore block (0x5D9095), NOT case 12's 0x5D8DC1, which lives in
// a different frame. The following lea DOES classify -- via the loop-range
// catch below, not the exact pin. WRITE arms must not classify, the range
// edges are pinned, and the original fields site (0x5D899F) must stay
// case 12.
//
// ALSO PINNED: the loop-range catch and the third exact site inside the
// loop, the types-index load at 0x5D9010 (`mov r8,[rax+rcx*8]`) -- the
// 2026-12-15 pid 25492 fatal, reached only because the 0x5D8FA8 garbage
// read happened to land in mapped memory that run. Any READ fault with RIP
// inside the loop body [0x5D8F50, 0x5D9095) is case 12 with the loop-exit
// rejoin (the loop only walks garbage metadata; entry stack slots are
// intact at any loop-body fault), except the exact 0x5D9010 pin, whose
// continuation reproduces the game's own index==-1 arm (r8=0, next
// instruction). Range edges and WRITE must not classify.
//
// ALSO PINNED: case 19, the downstream null-entry deref at
// GameAssembly+0x667D8B (`mov edx,[rbx+8]`, helper entered at 0x667D60) --
// the 2026-12-15 pid 6524 fatal (READ 0x8, rbx=0), reached because the
// field-build loop-exit return left calloc-zeroed trailing field entries
// whose null type pointer the SetupFields caller passes on. Same instruction
// shape as case 16 (`mov rax,[rbx+8]`): the ONLY operand is [rbx+8], so any
// fault there means the table entry is null/garbage. Its continuation
// returns null via the helper's own return block (0x667DA2). Neighbour
// (0x667D8E xor) and WRITE must not classify.

#include "../../TarkovAddons/util/crash_probe.h"

#include <cstdio>
#include <cstring>
#include <windows.h>

static int g_failures = 0;
static void check(bool cond, const char* what) {
    std::printf(cond ? "  [PASS] %s\n" : "  [FAIL] %s\n", what);
    if (!cond) ++g_failures;
}

// A fake GameAssembly base. classify_freed_type_fault derives the RVA from
// the lock-free module table, so the table gets one entry with the name the
// classifier looks for -- the same shape refresh_module_table publishes.
static constexpr uintptr_t kFakeGaBase = 0x7FFA00000000ull;

static int classify_at(uintptr_t rva, uintptr_t fault, ULONG_PTR op = 0,
                       DWORD code = EXCEPTION_ACCESS_VIOLATION) {
    EXCEPTION_RECORD rec{};
    rec.ExceptionCode = code;
    rec.NumberParameters = 2;
    rec.ExceptionInformation[0] = op;
    rec.ExceptionInformation[1] = fault;
    CONTEXT ctx{};
    ctx.Rip = kFakeGaBase + rva;
    return crash_probe::classify_freed_type_fault(&rec, &ctx);
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("freed-type classifier: case 10 (SetupFields entry probe)\n");

    crash_probe::module_rec& ga = crash_probe::g_modules[0];
    ga.base = kFakeGaBase;
    ga.size = 0x7E96000;
    std::snprintf(ga.name, sizeof(ga.name), "%s", "GameAssembly.dll");
    crash_probe::g_module_count.store(1, std::memory_order_release);

    // The pinned instruction: SetupFieldsLocked's entry test at 0x5D90F7.
    constexpr uintptr_t kProbe = 0x5D90F7;

    std::printf("  the widening: variable garbage klass values classify as case 10\n");
    check(classify_at(kProbe, 0x8860600038Full) == 10,
          "2026-12-14 shape: fault 0x8860600038F (rcx=0x88606000259) is case 10");
    check(classify_at(kProbe, 0x137ull) == 10,
          "small-token klass (rcx=0x1) is case 10");
    check(classify_at(kProbe, 0xFFFFFFFFFFFFFFFFull) == 10,
          "regression: the -1 sentinel fault is still case 10");
    check(std::strcmp(crash_probe::caught_fault_label(10), "?") != 0,
          "caught_fault_label(10) names the case");

    std::printf("  the pin stays exact: neighbours and other shapes do not classify\n");
    check(classify_at(kProbe + 7, 0x8860600038Full) == 0,
          "one instruction past the test (0x5D90FE) does NOT classify");
    check(classify_at(kProbe, 0x8860600038Full, /*op=*/1) == 0,
          "a WRITE at the pinned RVA does NOT classify");
    check(classify_at(kProbe, 0x8860600038Full, 0, 0xE06D7363u) == 0,
          "a C++ throw at the pinned RVA does NOT classify");

    std::printf("  the sibling probe is unchanged\n");
    check(classify_at(0x5D9121ull, 0x8860600038Full) == 7,
          "case 7 (parent probe, 0x5D9121) still classifies on variable garbage");

    std::printf("  case 1: freed-type header copy at 0x5FD6B3..0x5FD6E1\n");
    check(classify_at(0x5FD6B3ull, 0xC008DE4Full) == 1,
          "2026-12-17 shape: fault 0xC008DE4F at [r15] (0x5FD6B3) is case 1");
    check(classify_at(0x5FD6B3ull, 0x2001840Dull) == 1,
          "regression: known 1840D sentinel at 0x5FD6B3 still case 1");
    check(classify_at(0x5FD6C0ull, 0x1234ull) == 1,
          "second load (0x5FD6C0) classifies on variable fault");
    check(classify_at(0x5FD6C9ull, 0x1234ull) == 1,
          "third load (0x5FD6C9) classifies on variable fault");
    check(classify_at(0x5FD6D3ull, 0x1234ull) == 1,
          "fourth load (0x5FD6D3) classifies on variable fault");
    check(classify_at(0x5FD6DDull, 0x1234ull) == 1,
          "fifth load (0x5FD6DD) classifies on variable fault");
    check(classify_at(0x5FD6B3ull, 0xC008DE4Full, /*op=*/1) == 0,
          "a WRITE in the copy sequence does NOT classify");
    check(classify_at(0x5FD6E7ull, 0xC008DE4Full) == 0,
          "rejoin instruction (0x5FD6E7) does NOT classify");

    std::printf("  case 12 second site: SetupFields field-build loop load\n");
    check(classify_at(0x5D8FA8ull, 0x2CDCCA77BB4ull) == 12,
          "2026-12-15 shape: fault rcx+rax garbage (0x2CDCCA77BB4) is case 12");
    check(classify_at(0x5D8FA8ull, 0x8860600038Full) == 12,
          "any fault address at the field-build load is case 12");
    check(classify_at(0x5D899Full, 0x8ull) == 12,
          "regression: original fields-type site (0x5D899F) still case 12");
    check(classify_at(0x5D8FACull, 0x2CDCCA77BB4ull) == 12,
          "loop-range: the lea after the pinned load (0x5D8FAC) is case 12 via the loop catch");
    check(classify_at(0x5D8FA8ull, 0x2CDCCA77BB4ull, /*op=*/1) == 0,
          "a WRITE at the field-build load does NOT classify");

    std::printf("  case 12 third site + loop range: types index load and loop body\n");
    check(classify_at(0x5D9010ull, 0x7FFD21945680ull) == 12,
          "2026-12-15 shape: types[garbage] fault 0x7FFD21945680 is case 12");
    check(classify_at(0x5D9010ull, 0x8860600038Full) == 12,
          "any fault address at the field-build types load is case 12");
    check(classify_at(0x5D8FBBull, 0x1234ull) == 12,
          "loop-range interior (0x5D8FBB tagged dword read) is case 12");
    check(classify_at(0x5D905Full, 0x1234ull) == 12,
          "loop-range interior (0x5D905F indexed read) is case 12");
    check(classify_at(0x5D8F50ull, 0x1234ull) == 12,
          "loop top (0x5D8F50) is inside the loop catch");
    check(classify_at(0x5D9010ull, 0x7FFD21945680ull, /*op=*/1) == 0,
          "a WRITE at the field-build types load does NOT classify");
    check(classify_at(0x5D9095ull, 0x1234ull) == 0,
          "loop-exit block (0x5D9095) does NOT classify");
    check(classify_at(0x5D8F47ull, 0x1234ull) == 0,
          "before the loop (0x5D8F47) does NOT classify");

    std::printf("  case 19: downstream null-entry deref (0x667D8B)\n");
    check(classify_at(0x667D8Bull, 0x8ull) == 19,
          "2026-12-15 shape: READ 0x8 at [rbx+8] with rbx=0 is case 19");
    check(classify_at(0x667D8Bull, 0x1234ull) == 19,
          "any fault address at the hash-entry load is case 19");
    check(std::strcmp(crash_probe::caught_fault_label(19), "?") != 0,
          "caught_fault_label(19) names the case");
    check(classify_at(0x667D8Bull, 0x8ull, /*op=*/1) == 0,
          "a WRITE at the hash-entry load does NOT classify");
    check(classify_at(0x667D8Eull, 0x8ull) == 0,
          "next instruction (xor, 0x667D8E) does NOT classify");

    std::printf("  case 20: field-build metadata unpack helper (0x5DFF40) called from loop\n");
    {
        // Fake helper frame: rbp+0x58 = saved return address (caller 0x5D8F68),
        // rbp+0x60 = caller rsp / arg0 home.
        alignas(16) unsigned char frame[0x80] = {};
        const uintptr_t rbp = reinterpret_cast<uintptr_t>(frame);
        *reinterpret_cast<uintptr_t*>(frame + 0x58) = kFakeGaBase + 0x5D8F68ull;
        auto classify_unpack = [&](uintptr_t rva, uintptr_t fault, uintptr_t use_rbp,
                                   ULONG_PTR op = 0) {
            EXCEPTION_RECORD rec{};
            rec.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
            rec.NumberParameters = 2;
            rec.ExceptionInformation[0] = op;
            rec.ExceptionInformation[1] = fault;
            CONTEXT ctx{};
            ctx.Rip = kFakeGaBase + rva;
            ctx.Rbp = use_rbp;
            return crash_probe::classify_freed_type_fault(&rec, &ctx);
        };
        check(classify_unpack(0x5E0062ull, 0xFFFFFFFFFFFFFFFFull, rbp) == 20,
              "2026-12-17 shape: non-canonical (reported -1) read at 0x5E0062 is case 20");
        check(classify_unpack(0x5DFF76ull, 0x1234ull, rbp) == 20,
              "helper body read (0x5DFF76) classifies with the loop return address");
        check(classify_unpack(0x5E0062ull, 0xFFFFFFFFFFFFFFFFull, 0) == 0,
              "helper fault with no frame (rbp=0) does NOT classify");
        unsigned char other[0x80] = {};
        *reinterpret_cast<uintptr_t*>(other + 0x58) = kFakeGaBase + 0x5D8F69ull;
        check(classify_unpack(0x5E0062ull, 0xFFFFFFFFFFFFFFFFull,
                              reinterpret_cast<uintptr_t>(other)) == 0,
              "helper fault called from another site (ret 0x5D8F69) does NOT classify");
        check(classify_unpack(0x5E0062ull, 0xFFFFFFFFFFFFFFFFull, rbp, /*op=*/1) == 0,
              "a WRITE in the unpack helper does NOT classify");
        check(classify_unpack(0x5E03DEull, 0x1234ull, rbp) == 0,
              "next function (0x5E03DE) does NOT classify");
        check(std::strcmp(crash_probe::caught_fault_label(20), "?") != 0,
              "caught_fault_label(20) names the case");
        // Unwind test: distinct saved callee-saved regs, a fake klass whose
        // field_count (klass+0x124) must be zeroed, and the caller rsp slot.
        alignas(16) unsigned char klass[0x140] = {};
        *reinterpret_cast<unsigned short*>(klass + 0x124) = 0x1234;
        *reinterpret_cast<uintptr_t*>(frame + 0x18) = 0x1111000011110015ull; // r15
        *reinterpret_cast<uintptr_t*>(frame + 0x20) = reinterpret_cast<uintptr_t>(klass); // r14
        *reinterpret_cast<uintptr_t*>(frame + 0x28) = 0x3333000033330013ull; // r13
        *reinterpret_cast<uintptr_t*>(frame + 0x30) = 0x4444000044440012ull; // r12
        *reinterpret_cast<uintptr_t*>(frame + 0x38) = 0x5555000055550011ull; // rdi
        *reinterpret_cast<uintptr_t*>(frame + 0x40) = 0x6666000066660010ull; // rsi
        *reinterpret_cast<uintptr_t*>(frame + 0x48) = 0x7777000077770017ull; // rbx
        *reinterpret_cast<uintptr_t*>(frame + 0x50) = 0x8888000088880018ull; // rbp
        CONTEXT cx{};
        cx.Rip = kFakeGaBase + 0x5E0062ull;
        cx.Rbp = rbp;
        cx.Rsp = rbp - 0x100;
        const bool ok = crash_probe::apply_caught_fault_continue(20, &cx);
        check(ok && cx.Rip == kFakeGaBase + 0x5D9095ull && cx.Rsp == rbp + 0x60,
              "case 20 continuation: caller loop-exit rejoin with caller rsp");
        check(cx.R15 == 0x1111000011110015ull && cx.R14 == reinterpret_cast<uintptr_t>(klass)
                  && cx.R13 == 0x3333000033330013ull && cx.R12 == 0x4444000044440012ull
                  && cx.Rdi == 0x5555000055550011ull && cx.Rsi == 0x6666000066660010ull
                  && cx.Rbx == 0x7777000077770017ull && cx.Rbp == 0x8888000088880018ull,
              "case 20 continuation: helper frame callee-saved regs unwound");
        check(*reinterpret_cast<unsigned short*>(klass + 0x124) == 0,
              "case 20 continuation: klass field_count zeroed");
        CONTEXT cx2{};
        cx2.Rip = kFakeGaBase + 0x5E0062ull;
        cx2.Rbp = 0;
        check(!crash_probe::apply_caught_fault_continue(20, &cx2),
              "case 20 continuation refuses without a valid frame");
    }

    std::printf("  case 21: 0x646C40 klass flag read + inlined HasParent (copy A)\n");
    check(classify_at(0x646C6Aull, 0xFFFFFFFFFFFFFFFFull) == 21,
          "2026-12-17 transit shape: non-canonical (reported -1) read at 0x646C6A is case 21");
    check(classify_at(0x646C77ull, 0x1234ull) == 21,
          "later function read (0x646C77) classifies");
    check(classify_at(0x646C9Aull, 0x1234ull) == 21,
          "typeHierarchy load (0x646C9A) classifies as case 21");
    check(classify_at(0x646CA1ull, 0x1234ull) == 5,
          "the pinned cmp (0x646CA1) is still case 5");
    check(classify_at(0x646C40ull, 0x1234ull) == 0,
          "prologue (0x646C40) does NOT classify");
    check(classify_at(0x646CA8ull, 0x1234ull) == 0,
          "after the HasParent block (0x646CA8) does NOT classify");
    check(classify_at(0x646C6Aull, 0xFFFFFFFFFFFFFFFFull, /*op=*/1) == 0,
          "a WRITE at 0x646C6A does NOT classify");
    check(std::strcmp(crash_probe::caught_fault_label(21), "?") != 0,
          "caught_fault_label(21) names the case");
    {
        CONTEXT cx{};
        cx.Rip = kFakeGaBase + 0x646C6Aull;
        cx.Rax = 0x1024508278290ull;
        const bool ok = crash_probe::apply_caught_fault_continue(21, &cx);
        check(ok && cx.Rip == kFakeGaBase + 0x646CE1ull && cx.Rax == 0,
              "case 21 continuation: false-return block (0x646CE1) with rax=0");
    }

    std::printf("  case 22: 0x646750 walk loop reads before inlined HasParent (copy B)\n");
    check(classify_at(0x646790ull, 0x1234ull) == 22,
          "loop read (0x646790) classifies as case 22");
    check(classify_at(0x6467A3ull, 0x1234ull) == 22,
          "typeHierarchy load (0x6467A3) classifies as case 22");
    check(classify_at(0x6467AAull, 0x1234ull) == 5,
          "the pinned cmp (0x6467AA) is still case 5");
    check(classify_at(0x646780ull, 0x1234ull) == 22,
          "loop top read (0x646780) classifies as case 22");
    check(classify_at(0x6467BCull, 0x1234ull) == 0,
          "skip rejoin (0x6467BC) does NOT classify");
    check(classify_at(0x646790ull, 0x1234ull, /*op=*/1) == 0,
          "a WRITE at 0x646790 does NOT classify");
    {
        CONTEXT cx{};
        cx.Rip = kFakeGaBase + 0x646790ull;
        const bool ok = crash_probe::apply_caught_fault_continue(22, &cx);
        check(ok && cx.Rip == kFakeGaBase + 0x6467BCull,
              "case 22 continuation: skip this entry at 0x6467BC");
    }

    std::printf("  case 23: 0x646AA0 interface/parent-walk body reads\n");
    check(classify_at(0x646AB9ull, 0x1234ull) == 23,
          "walker body class load (0x646AB9) classifies as case 23");
    check(classify_at(0x646ACFull, 0x1234ull) == 23,
          "walker body flags read (0x646ACF) classifies as case 23");
    check(classify_at(0x646B2Aull, 0x1234ull) == 23,
          "walker field read (0x646B2A) classifies as case 23");
    check(classify_at(0x646BE0ull, 0x1234ull) == 23,
          "walker helper-call slot load (0x646BE0) classifies as case 23");
    check(classify_at(0x646C1Aull, 0x1234ull) == 0,
          "walker epilogue (0x646C1A) does NOT classify");
    check(classify_at(0x646AB5ull, 0x1234ull) == 0,
          "walker prologue (0x646AB5) does NOT classify");
    check(classify_at(0x646AB9ull, 0x1234ull, /*op=*/1) == 0,
          "a WRITE in the walker body does NOT classify");
    check(std::strcmp(crash_probe::caught_fault_label(23), "?") != 0,
          "caught_fault_label(23) names the case");
    {
        CONTEXT cx{};
        cx.Rip = kFakeGaBase + 0x646AB9ull;
        const bool ok = crash_probe::apply_caught_fault_continue(23, &cx);
        check(ok && cx.Rip == kFakeGaBase + 0x646C1Aull,
              "case 23 continuation: walker epilogue (0x646C1A)");
    }

    std::printf("  fault_in_this_module: the unhandled filter's no-chain predicate\n");
    crash_probe::g_base = reinterpret_cast<const std::byte*>(kFakeGaBase);
    crash_probe::g_size = 0x1000000;
    check(crash_probe::fault_in_this_module(kFakeGaBase + 0xD1A0Aull),
          "our-module fault address is in-module (no-chain applies)");
    check(!crash_probe::fault_in_this_module(kFakeGaBase + 0x2000000ull),
          "past the extent is not in-module (chain preserved)");
    check(!crash_probe::fault_in_this_module(0x635083ull),
          "a bare RVA as absolute address is not in-module");

    std::printf(g_failures == 0 ? "  ALL PASS\n" : "  %d FAILURE(S)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
