// asset_pool_state -- the TaskStatus mapping the asset-pool readiness gate rests on.
//
// Included as the REAL header (../../TarkovAddons/module/asset_pool_state.h),
// not a transcription, for the reason the file is pure: what was wrong was a
// comparison, and a comparison is exactly what a checker can hold.
//
// The bug this case exists to prevent: pool_loader::pool_ready() tested only
// that PoolsDictionary had an entry for the resource key. AddToken creates that
// entry (and its TaskCompletionSource) before any pool exists, so the gate said
// "ready" while the build was still running -- and a throw against an unbuilt
// pool is what produces an entity with no solid collider (ObjectsFactory's
// InstantiateWithoutPool path; see the header). The state that matters is the
// task's, and RanToCompletion is the only value that means "the pool is there".
//
// The constants are cross-checked against the .NET contract, because a constant
// nobody re-derives is an assertion wearing evidence's clothes: TaskStatus is
// declared Created=0 .. Faulted=7 in that order.

#include "../../TarkovAddons/module/asset_pool_state.h"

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
    using namespace asset_pool_state;

    // --- the values, which are the contract -------------------------------
    check(static_cast<int>(task_status::created) == 0, "TaskStatus.Created == 0");
    check(static_cast<int>(task_status::waiting_for_activation) == 1,
        "TaskStatus.WaitingForActivation == 1");
    check(static_cast<int>(task_status::waiting_to_run) == 2, "TaskStatus.WaitingToRun == 2");
    check(static_cast<int>(task_status::running) == 3, "TaskStatus.Running == 3");
    check(static_cast<int>(task_status::waiting_for_children_to_complete) == 4,
        "TaskStatus.WaitingForChildrenToComplete == 4");
    check(static_cast<int>(task_status::ran_to_completion) == 5,
        "TaskStatus.RanToCompletion == 5");
    check(static_cast<int>(task_status::canceled) == 6, "TaskStatus.Canceled == 6");
    check(static_cast<int>(task_status::faulted) == 7, "TaskStatus.Faulted == 7");
    check(kUnknown == -1, "an unreadable status is not a TaskStatus value");

    // --- the bug -----------------------------------------------------------
    // A TaskCompletionSource's task is WaitingForActivation until SetResult,
    // which is precisely the state AddToken leaves behind. It must NOT be ready.
    check(!is_ready(static_cast<int>(task_status::waiting_for_activation)),
        "WaitingForActivation is NOT ready (this was the bug)");
    check(!is_ready(static_cast<int>(task_status::created)), "Created is NOT ready");
    check(!is_ready(static_cast<int>(task_status::waiting_to_run)),
        "WaitingToRun is NOT ready");
    check(!is_ready(static_cast<int>(task_status::running)), "Running is NOT ready");
    check(!is_ready(static_cast<int>(task_status::waiting_for_children_to_complete)),
        "WaitingForChildrenToComplete is NOT ready");
    check(!is_ready(static_cast<int>(task_status::canceled)), "Canceled is NOT ready");
    check(!is_ready(static_cast<int>(task_status::faulted)), "Faulted is NOT ready");
    check(!is_ready(kUnknown), "an unknown status is NOT ready");
    check(is_ready(static_cast<int>(task_status::ran_to_completion)),
        "RanToCompletion IS ready");

    // --- failure is not "keep waiting" ------------------------------------
    check(is_failed(static_cast<int>(task_status::canceled)), "Canceled is failed");
    check(is_failed(static_cast<int>(task_status::faulted)), "Faulted is failed");
    check(!is_failed(static_cast<int>(task_status::running)), "Running is not failed");
    check(!is_failed(static_cast<int>(task_status::ran_to_completion)),
        "RanToCompletion is not failed");
    check(!is_failed(kUnknown), "an unknown status is not a reported failure");

    // --- the names the log lines use --------------------------------------
    check(std::string(name(static_cast<int>(task_status::ran_to_completion))) == "RanToCompletion",
        "the ready state is named RanToCompletion");
    check(std::string(name(static_cast<int>(task_status::running))) == "Running",
        "a build in flight is named Running");
    check(std::string(name(kUnknown)) == "Unknown", "an unreadable status is named Unknown");
    check(std::string(name(42)) == "NotATaskStatus",
        "a number outside the enum is not named as if it were one");

    // --- NEGATIVE CONTROL -------------------------------------------------
    //
    // The rule that WAS in the tree: "the dictionary has an entry, so the pool
    // is ready". Compiled here and asserted to GET THE BUG CASE WRONG, so the
    // checks above are shown to be able to fail.
    {
        const auto entry_means_ready = [](int32_t) { return true; };
        check(entry_means_ready(static_cast<int>(task_status::waiting_for_activation))
                != is_ready(static_cast<int>(task_status::waiting_for_activation)),
            "negative control: 'entry exists' disagrees with 'task completed' "
            "on WaitingForActivation");
    }

    if (g_failures)
    {
        std::printf("\n%d FAILED\n", g_failures);
        return 1;
    }
    std::printf("\nall asset_pool_state assertions passed\n");
    return 0;
}
