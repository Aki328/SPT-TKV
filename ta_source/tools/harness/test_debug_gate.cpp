#include <cstdio>
#include <string>

#include "../../TarkovAddons/util/debug_gate.h"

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
    using debug_gate_detail::diagnostic_enabled;
    using debug_gate_detail::truthy;

    check(truthy("1") && truthy("true") && truthy("TRUE"),
          "truthy accepts 1 / true case-insensitively");
    check(!truthy("") && !truthy("0") && !truthy("yes"),
          "truthy rejects empty / 0 / other strings");

    // Fresh install with NO tarkovaddons_debug.cfg: pure diagnostics stay OFF.
    check(!diagnostic_enabled(false, "", true),
          "unset enable + unset legacy (truthy-style) defaults OFF");
    check(!diagnostic_enabled(false, "", false),
          "unset enable + unset legacy (opt-out-style) defaults OFF");

    // New opt-in flag enables the diagnostic.
    check(diagnostic_enabled(true, "", true),
          "explicit =1 enables the diagnostic");
    check(diagnostic_enabled(true, "", false),
          "explicit =true enables the diagnostic");

    // Backward compatibility with existing debug.cfg files that explicitly set
    // the legacy flag.
    check(diagnostic_enabled(false, "1", true),
          "legacy opt-in =1 still enables the diagnostic");
    check(!diagnostic_enabled(false, "0", true),
          "legacy opt-in =0 disables the diagnostic");
    check(diagnostic_enabled(false, "0", false),
          "legacy opt-out flag explicitly =0 still enables the diagnostic (A/B cfg)");
    check(!diagnostic_enabled(false, "1", false),
          "legacy opt-out flag =1 disables the diagnostic");
    check(diagnostic_enabled(true, "1", false),
          "explicit new opt-in overrides a legacy opt-out flag");

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
