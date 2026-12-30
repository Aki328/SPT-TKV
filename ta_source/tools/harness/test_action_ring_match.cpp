// Pins exact-vs-proximity labelling on action_ring::format_match.
//
// WHY THIS CASE EXISTS. The match scan accepts any recorded pointer within
// kMatchDelta (4 KB) of the faulting victim, which is right for a field access
// on a recorded base -- but on 2026-12-16 pid 18500 the case-5 catch printed
// "victim=0x1D104A94D80 seen-as=0x1D104A94E40 tag=gch.release", a NEIGHBOURING
// object 0xC0 bytes past the freed class, and read like the mod had released
// the victim class itself. The label must separate match=exact from
// match=proximity (with the signed delta), or a neighbour release keeps being
// misread as a direct free.
//
// Negative control: forcing `exact = false` in format_match flips the exact
// check red by name; widening the window so the +0x1001 out-of-range victim
// matches flips the no-match check red.

#include <cstdio>
#include <cstring>

#include "../../TarkovAddons/module/action_ring.h"

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool ok, const char* what)
{
    if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
    else { ++g_fail; std::printf("  FAIL  %s\n", what); }
}

bool gate_on(const char*) { return true; }

void reset_ring()
{
    action_ring::g_seq.store(0, std::memory_order_relaxed);
    action_ring::g_enabled_fn = &gate_on;
}

} // namespace

int main()
{
    const uintptr_t victim = 0x1D104A94D80ull;
    const uintptr_t neighbour = victim + 0xC0;
    char line[256] = {};

    reset_ring();
    action_ring::record("gch.release", victim, 0);
    action_ring::format_match(&victim, 1, line, sizeof(line));
    check(std::strstr(line, "match=exact") != nullptr
        && std::strstr(line, "match=proximity") == nullptr
        && std::strstr(line, "tag=gch.release") != nullptr,
        "an exact recorded pointer formats as match=exact");

    reset_ring();
    action_ring::record("gch.release", neighbour, 0);
    action_ring::format_match(&victim, 1, line, sizeof(line));
    check(std::strstr(line, "match=proximity") != nullptr
        && std::strstr(line, "match=exact") == nullptr
        && std::strstr(line, "delta=+192") != nullptr
        && std::strstr(line, "tag=gch.release") != nullptr,
        "a +0xC0 neighbour release formats as match=proximity with delta=+192");

    reset_ring();
    const uintptr_t below = victim - 0x40;
    action_ring::record("set_field", below, 0x10);
    action_ring::format_match(&victim, 1, line, sizeof(line));
    check(std::strstr(line, "match=proximity") != nullptr
        && std::strstr(line, "delta=-64") != nullptr,
        "a neighbour below the victim reports a negative delta");

    reset_ring();
    const uintptr_t outside = victim + action_ring::kMatchDelta + 1;
    action_ring::record("gch.release", outside, 0);
    action_ring::format_match(&victim, 1, line, sizeof(line));
    check(std::strstr(line, "action-ring match: no match") != nullptr,
        "a pointer outside the 4 KB window is not matched");

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
