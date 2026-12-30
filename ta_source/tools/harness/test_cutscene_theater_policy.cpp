#include <cstdio>

#include "../../TarkovAddons/module/cutscene_theater_policy.h"

static int g_pass = 0;
static int g_fail = 0;

static void check(bool ok, const char* what) {
    if (ok) {
        ++g_pass;
        std::printf("  [PASS] %s\n", what);
    } else {
        ++g_fail;
        std::printf("  [FAIL] %s\n", what);
    }
}

int main() {
    using cutscene_theater::should_auto_play_intro_entry;

    check(should_auto_play_intro_entry(false, false),
          "unbound non-ending bank entry plays in the automatic raid-start intro");
    check(!should_auto_play_intro_entry(true, false),
          "raid-ending bank entry never plays in the automatic raid-start intro");
    check(!should_auto_play_intro_entry(false, true),
          "scene-trigger-bound entry (Icebreaker_1) does NOT auto-play at raid start");
    check(!should_auto_play_intro_entry(true, true),
          "raid-ending + trigger-bound entry does NOT auto-play at raid start");

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
