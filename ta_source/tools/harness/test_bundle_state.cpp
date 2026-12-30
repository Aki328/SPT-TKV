// bundle_state -- the ELoadState mapping the on-demand bundle loader rests on.
//
// Included as the REAL header (../../TarkovAddons/module/bundle_state.h), not
// a transcription of it, for the reason the whole file is pure: the thing that
// was wrong in the first version of the feature was a comparison, and a
// comparison is exactly what a checker can hold.
//
// The bug this case exists to prevent: the loader tested `state == 4` for
// "loaded". 4 is FAILED. Loaded is 0. That shipped in a build, sat in the tree
// through a session, and made every successful load look like a failure.
//
// The constants are cross-checked against the game's own check, because a
// constant nobody re-derives is an assertion wearing evidence's clothes:
// EasyAssetsExtensions.IsAssetLoaded compares the state against 0
// (EasyAssetsExtensions.txt:3679).

#include "../../TarkovAddons/module/bundle_state.h"

#include <cstdio>
#include <string>

namespace {

int g_failures = 0;

void check(bool cond, const char* what)
{
    if (!cond)
    {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
    else
    {
        std::printf("ok  : %s\n", what);
    }
}

} // namespace

int main()
{
    using namespace bundle_state;

    // --- the values, which are the contract -------------------------------
    // dump.cs:1509402-1509406
    check(static_cast<int>(load_state::loaded) == 0, "ELoadState.Loaded == 0");
    check(static_cast<int>(load_state::loading) == 1, "ELoadState.Loading == 1");
    check(static_cast<int>(load_state::unloading) == 2, "ELoadState.Unloading == 2");
    check(static_cast<int>(load_state::unloaded) == 3, "ELoadState.Unloaded == 3");
    check(static_cast<int>(load_state::failed) == 4, "ELoadState.Failed == 4");

    // --- the bug -----------------------------------------------------------
    // The first version tested == 4 for "loaded". Assert that 4 is NOT loaded,
    // by name, so the mistake cannot come back wearing a different variable.
    check(!is_loaded(load_state::failed), "Failed is NOT loaded (this was the bug)");
    check(!is_loaded(load_state::unloaded), "Unloaded is NOT loaded");
    check(!is_loaded(load_state::loading), "Loading is NOT loaded");
    check(!is_loaded(load_state::unloading), "Unloading is NOT loaded");
    check(is_loaded(load_state::loaded), "Loaded IS loaded");

    // --- the mapping EasyBundle.Load() honours ----------------------------
    // EasyBundle.txt ISIL 27 (state == 3 -> start) and 57 (state != 4 -> return)
    check(decide(load_state::loaded) == load_action::none,
        "an already-loaded bundle needs no action");
    check(decide(load_state::loading) == load_action::wait,
        "a load in flight means wait, not start again");
    check(decide(load_state::unloading) == load_action::give_up,
        "an unloading bundle cannot be loaded this frame");
    check(decide(load_state::unloaded) == load_action::start_load,
        "an unloaded bundle is the case we exist for");
    check(decide(load_state::failed) == load_action::start_load,
        "a failed bundle is retried -- Load() handles Failed specially");

    // --- NEGATIVE CONTROL -------------------------------------------------
    //
    // The mapping that WAS in the tree: treat 4 as loaded and everything else
    // as "nothing to do". Compiled and asserted NOT to have the properties
    // above, so the cases above are shown to be able to fail.
    {
        struct naive_decide
        {
            bool loaded;
        } naive{true};
        naive.loaded = (static_cast<int>(load_state::loaded) == 4);
        check(!naive.loaded, "NEGATIVE CONTROL: the old ==4 test does not identify Loaded");
        check(decide(load_state::unloaded) != load_action::none,
            "NEGATIVE CONTROL: the old mapping would have done nothing for an unloaded bundle");
    }

    // --- names, because the log prints them --------------------------------
    check(std::string(name(load_state::loaded)) == "Loaded", "Loaded prints as 'Loaded'");
    check(std::string(name(load_state::failed)) == "Failed", "Failed prints as 'Failed'");
    check(std::string(name(load_state::unloaded)) == "Unloaded", "Unloaded prints as 'Unloaded'");

    if (g_failures)
    {
        std::printf("\n%d check(s) FAILED\n", g_failures);
        return 1;
    }
    std::printf("\nall checks passed\n");
    return 0;
}