// The launcher's build gate: does the running game match the profile it is
// about to be patched from, and when it does not, does the message say so?
//
// WHY THIS CASE EXISTS. Before it, a game update showed up in the launcher log
// as one `... rejected by byte check against the live module` warning per patch
// target -- three warnings for an update that had invalidated all three, none
// of them mentioning that the game had changed. The failure was silent in the
// only sense that matters: the reader could not tell it apart from a single
// stale pattern.
//
// The gate fixes that by comparing two things the manifest declares per module
// (SizeOfImage and the PE TimeDateStamp) against the live image's own headers.
// Both halves are needed: GameAssembly's size moved between 1.2.5 and 1.3.0
// while UnityPlayer's did NOT, so a gate keyed on one field alone would either
// miss the update or refuse a module that had not changed.
//
// WHAT IS HELD HERE, and why each one is not decoration:
//
//   1. equal identities -> no mismatch and an EMPTY detail. Without this arm a
//      gate that answered "mismatch" every time would pass every other
//      assertion in this file, and the launcher would refuse to patch anything.
//   2. size-only and timestamp-only mismatches both fire. This is the pair
//      that catches a comparison of one field against itself; each arm differs
//      from the match arm in exactly one field.
//   3. the message names BOTH sides, the profile id, the game version and the
//      consequence -- asserted with two different profiles, so a hardcoded
//      string cannot satisfy it. A mismatch that does not say which build it
//      wanted is the message this gate replaced.
//
// THE NEGATIVE CONTROL is the second half of test 3: the same call with the
// same live identity and a DIFFERENT declared one must produce a different
// message. If both rendered the same text, the detail would not be derived
// from its inputs and every "names both sides" assertion above would be
// checking a constant.
//
// What this file does NOT cover: reading a live module's headers. That is
// ReadProcessMemory against a real process (compat_profile.cpp's
// read_live_identity) and needs a target that can be mapped; the decision it
// feeds is what can be wrong in the way that matters, so that is what is
// compiled here -- the REAL header, not a transcription of it.

#include "../../TarkovLauncherBypass/util/compat_profile.h"

#include <cstdio>
#include <string>

namespace {

int g_failures = 0;

void check(const bool condition, const char* what) {
    if (!condition) {
        std::printf("  [FAIL] %s\n", what);
        ++g_failures;
    } else {
        std::printf("  [PASS] %s\n", what);
    }
}

bool contains(const std::string& haystack, const char* needle) {
    return haystack.find(needle) != std::string::npos;
}

// The 1.3.0.0.48484 GameAssembly, as the shipped manifest declares it.
compat_profile::ModuleIdentity game_assembly_130() {
    return {108625920, 0x6AE26BBEu};
}

} // namespace

int main() {
    using compat_profile::compare_identity;
    using compat_profile::ModuleIdentity;

    std::printf("build_gate: does the running game match the profile?\n");

    const ModuleIdentity expected = game_assembly_130();
    const std::string profile_id = "eft-1.3.0.0.48484";
    const std::string game_version = "1.3.0.0.48484";
    const char* consequence = "the BattlEye patches";

    // --- 1. the match arm ----------------------------------------------------
    // If this arm is ever green for the wrong reason -- a gate that never
    // reports a match -- the launcher stops patching every game it is run on,
    // so it is asserted first and in both halves.
    {
        const auto verdict = compare_identity(
            profile_id, game_version, "GameAssembly.dll", expected, expected, consequence);
        check(!verdict.mismatch, "an identical identity is not a mismatch");
        check(verdict.detail.empty(), "a match produces no message at all");
    }

    // --- 2. each half fires on its own --------------------------------------
    // Both arms differ from `expected` in exactly ONE field, so a comparison
    // that dropped either field leaves one of them green.
    {
        ModuleIdentity size_only = expected;
        size_only.size += 0x1000;
        const auto verdict = compare_identity(
            profile_id, game_version, "GameAssembly.dll", expected, size_only, consequence);
        check(verdict.mismatch, "a SizeOfImage that moved alone is a mismatch");

        ModuleIdentity timestamp_only = expected;
        timestamp_only.pe_timestamp += 1;
        const auto verdict_ts = compare_identity(
            profile_id, game_version, "GameAssembly.dll", expected, timestamp_only, consequence);
        check(verdict_ts.mismatch, "a PE timestamp that moved alone is a mismatch");
    }

    // --- 3. the message says what happened, on both sides -------------------
    {
        ModuleIdentity live = expected;
        live.size = 127320064; // the 1.2.5.0.48146 GameAssembly SizeOfImage
        live.pe_timestamp = 0x6ACFE9ABu;
        const auto verdict = compare_identity(
            profile_id, game_version, "GameAssembly.dll", expected, live, consequence);

        check(verdict.mismatch, "a different build is a mismatch");
        check(contains(verdict.detail, "GAME BUILD MISMATCH"),
              "the message leads with GAME BUILD MISMATCH, not with a symbol name");
        check(contains(verdict.detail, profile_id.c_str()),
              "the message names the compatibility profile it used");
        check(contains(verdict.detail, game_version.c_str()),
              "the message names the game build the profile targets");
        check(contains(verdict.detail, "GameAssembly.dll"),
              "the message names the module that did not match");
        check(contains(verdict.detail, "127320064") && contains(verdict.detail, "108625920"),
              "the message quotes the live size AND the declared size");
        check(contains(verdict.detail, "0x6ACFE9AB") && contains(verdict.detail, "0x6AE26BBE"),
              "the message quotes the live timestamp AND the declared one in hex");
        check(contains(verdict.detail, "the game has probably updated"),
              "the message says what a mismatch MEANS, which is the whole point");
        check(contains(verdict.detail, consequence),
              "the message says what was skipped");
        check(contains(verdict.detail, "REFRESH_RUNBOOK.md"),
              "the message points at the procedure that fixes it");

        // The negative control: same live image, a different profile. The text
        // must change, or the assertions above are reading a constant.
        const auto other = compare_identity(
            "eft-1.2.5.0.48146", "1.2.5.0.48146", "GameAssembly.dll", expected, live, consequence);
        check(other.detail != verdict.detail,
              "a different profile renders a different message (the text is derived, not fixed)");
        check(contains(other.detail, "eft-1.2.5.0.48146") && !contains(other.detail, profile_id.c_str()),
              "the other profile's id replaces this one, rather than being appended to it");
    }

    // --- 4. the consequence is the caller's, not a guess -------------------
    // disabler and spoofer skip different things, so the same mismatch has to
    // be able to say two different sentences.
    {
        ModuleIdentity live = expected;
        live.size += 1;
        const auto patched = compare_identity(
            profile_id, game_version, "GameAssembly.dll", expected, live, "the BattlEye patches");
        const auto spoofed = compare_identity(
            profile_id, game_version, "GameAssembly.dll", expected, live, "the in-game HWID check");
        check(patched.detail != spoofed.detail,
              "the same mismatch names different consequences for different callers");
        check(contains(spoofed.detail, "the in-game HWID check"),
              "the spoofer's skip is what its message names");
    }

    if (g_failures != 0) {
        std::printf("build_gate: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("build_gate: all checks passed\n");
    return 0;
}
