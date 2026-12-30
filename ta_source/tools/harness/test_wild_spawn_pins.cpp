// The roles eft_api pins by number, and the one that has regressed twice:
// Raider (9) vs. PMC bot (51/52).
//
// What went wrong, twice
// ----------------------
// `WildSpawnType.pmcBot` is role 9 and it IS the Raider type. The confusion is
// a string, not an id: the game's ScavRoleKey for roles 9, 51 and 52 is the
// same "ScavRole/PmcBot", and the Russian locale renders it "Рейдер". So both
// "the prefix says Raider" and "the prefix says PMC" have a plausible-looking
// source, and two commits in a row read the same evidence in opposite
// directions -- first pinning 9 as raider, then pinning it as PMC and leaving
// `is_raider_role_by_enum` returning false, which left `npc_kind::raider` with
// no producer at all (the TP Raider filter and the raider colour went dead).
//
// `WildSpawnTypeExtension.IsPmcBot` settles it, disassembled from the
// 1.3.0.0.48484 dump as `cmp ecx,33h; cmp ecx,34h` -- 51 and 52 only.
// Re-confirmed 2026-12-03 against GameDump/135148982 (build 1.3.5.1.48982):
// pmcBot=9, pmcBEAR=51, pmcUSEC=52 and every other pinned value below are
// unchanged.
//
// Why this can run offline
// ------------------------
// `pinned_wild_spawn_kind` is pure by construction, and `classify_wild_spawn_role`
// consults it before `is_infected_role` and before `wild_spawn_methods()`, so a
// pinned role returns without the game ever being asked. That ordering is part
// of what this case protects: move the pin below the predicate block and every
// assertion here dies in `wild_spawn_methods()` with no game to resolve.
//
// The negative control
// --------------------
// Flip the Raider entry to `npc_kind::pmc` and this fails by name; drop role 9
// from the table and it fails as "unpinned" AND the classifier check fails;
// widen the scav arm to include 50/53 and the boundary table catches it. Each
// non-pinned role is passed only to `pinned_wild_spawn_kind`, never to the
// classifier, because those DO reach the game.

#include <cstdio>
#include <string>

#include "../../TarkovAddons/module/eft_api.h"

// Link-time stubs, same shape as test_infected_kind.cpp: eft_api.h's inline
// globals reference symbols from the logger, safetyhook, unity and
// compatibility_profile (via il2cpp_offsets.h's inline `active_profile`), and
// the harness links none of them. Nothing below calls any of these -- the only
// functions exercised are pure.
//
// `linalg::mat4` is NOT stubbed here since a6704c0f0 stopped eft_api.h
// re-exporting eft_camera.h (the only path that pulled optics_lens_pipeline.h
// -> linalg.h into this TU), so the mat4 constructor is no longer referenced.
namespace logger {
    bool debug_enabled() { return false; }
    void debug(std::string) {}
    void warn(std::string) {}
} // namespace logger

namespace safetyhook {
    InlineHook::~InlineHook() {}
    Allocation::~Allocation() {}
} // namespace safetyhook

namespace unity {
    vector2::vector2() : x(0.f), y(0.f) {}
    vector3::vector3() : x(0.f), y(0.f), z(0.f) {}
    vector4::vector4() : x(0.f), y(0.f), z(0.f), w(0.f) {}
} // namespace unity

namespace compatibility_profile {
    const Symbol* Profile::find(std::string_view) const { return nullptr; }
} // namespace compatibility_profile

static int g_pass = 0;
static int g_fail = 0;

static void check(const bool condition, const char* what) {
    if (condition) ++g_pass;
    else {
        ++g_fail;
        std::fprintf(stderr, "  FAIL: %s\n", what);
        std::fflush(stderr);
    }
}

static const char* kind_name(const eft_api::npc_kind kind) {
    switch (kind) {
    case eft_api::npc_kind::infected: return "infected";
    case eft_api::npc_kind::pmc: return "pmc";
    case eft_api::npc_kind::scav: return "scav";
    case eft_api::npc_kind::boss: return "boss";
    case eft_api::npc_kind::guard: return "guard";
    case eft_api::npc_kind::cultist: return "cultist";
    case eft_api::npc_kind::raider: return "raider";
    case eft_api::npc_kind::rogue: return "rogue";
    case eft_api::npc_kind::defector: return "defector";
    case eft_api::npc_kind::civilian: return "civilian";
    case eft_api::npc_kind::black_division: return "black_division";
    case eft_api::npc_kind::btr: return "btr";
    default: return "other";
    }
}

int main() {
    struct pin_case {
        int role;
        eft_api::npc_kind expected;
        const char* name;
    };
    static const pin_case pins[] = {
        {eft_api::wild_spawn_pmc_bot, eft_api::npc_kind::raider, "pmcBot (9) is a Raider"},
        {eft_api::wild_spawn_pmc_bear, eft_api::npc_kind::pmc, "pmcBEAR (51) is a PMC bot"},
        {eft_api::wild_spawn_pmc_usec, eft_api::npc_kind::pmc, "pmcUSEC (52) is a PMC bot"},
        {eft_api::wild_spawn_ex_usec, eft_api::npc_kind::rogue, "exUsec (24) is a Rogue"},
        {eft_api::wild_spawn_ex_usec_free, eft_api::npc_kind::rogue, "exUsecFree (75) is a Rogue"},
        {eft_api::wild_spawn_assault, eft_api::npc_kind::scav, "assault (1) is a Scav"},
        {eft_api::wild_spawn_marksman, eft_api::npc_kind::scav, "marksman (0) is a Scav"},
        {eft_api::wild_spawn_cursed_assault, eft_api::npc_kind::scav, "cursedAssault (10) is a Scav"},
        {eft_api::wild_spawn_assault_group, eft_api::npc_kind::scav, "assaultGroup (19) is a Scav"},
    };

    // --- The table, pure ---------------------------------------------------
    for (const pin_case& p : pins) {
        eft_api::npc_kind got = eft_api::npc_kind::scav;
        const bool pinned = eft_api::pinned_wild_spawn_kind(p.role, got);
        check(pinned, (std::string("pinned_wild_spawn_kind claims ") + p.name).c_str());
        check(pinned && got == p.expected,
              (std::string(p.name) + " -- got " + kind_name(got)).c_str());
    }

    // --- The boundary, from the same pure predicate ------------------------
    // The neighbours on either side of each arm, plus the two kinds that are
    // resolved elsewhere and must NOT be claimed here.
    struct not_pinned_case {
        int role;
        const char* name;
    };
    static const not_pinned_case not_pinned[] = {
        {8, "one below pmcBot"},
        {6, "bossKilla (6)"},
        {22, "bossTagilla (22)"},
        {23, "one below exUsec"},
        {25, "one above exUsec (gifter)"},
        {eft_api::wild_spawn_shooter_btr, "shooterBTR (46)"},
        {50, "one below pmcBEAR"},
        {eft_api::wild_spawn_infected_assault, "infectedAssault (60)"},
        {eft_api::wild_spawn_black_division, "blackDivision (68)"},
        {eft_api::wild_spawn_infected_screamer, "infectedScreamer (83)"},
        {76, "one above exUsecFree"},
    };
    for (const not_pinned_case& p : not_pinned) {
        eft_api::npc_kind got = eft_api::npc_kind::scav;
        check(!eft_api::pinned_wild_spawn_kind(p.role, got),
              (std::string("pinned_wild_spawn_kind rejects ") + p.name).c_str());
    }

    // A negative role is not a role at all.
    {
        eft_api::npc_kind got = eft_api::npc_kind::scav;
        check(!eft_api::pinned_wild_spawn_kind(-1, got),
              "pinned_wild_spawn_kind rejects -1");
    }

    // --- The classifier, which is the actual consumer ----------------------
    // This is the regression stated as a behaviour: all three of these used to
    // answer `pmc` at 106865780, and role 9 has to answer raider without the
    // game being consulted. The stub set above links no il2cpp, so reaching
    // wild_spawn_methods() here is a crash, not a wrong answer -- which is the
    // ordering guarantee doing its job.
    std::fflush(stdout);
    for (const pin_case& p : pins) {
        const eft_api::npc_kind kind = eft_api::classify_wild_spawn_role(p.role);
        check(kind == p.expected,
              ("classify_wild_spawn_role returns " + std::string(kind_name(p.expected))
               + " for " + std::string(p.name) + " -- got " + kind_name(kind)).c_str());
    }

    // --- The enum predicate the table is built on --------------------------
    check(eft_api::is_raider_role_by_enum(eft_api::wild_spawn_pmc_bot),
          "is_raider_role_by_enum accepts pmcBot (9)");
    check(!eft_api::is_raider_role_by_enum(eft_api::wild_spawn_pmc_bear),
          "is_raider_role_by_enum rejects pmcBEAR (51)");
    check(!eft_api::is_raider_role_by_enum(eft_api::wild_spawn_pmc_usec),
          "is_raider_role_by_enum rejects pmcUSEC (52)");
    check(!eft_api::is_raider_role_by_enum(eft_api::wild_spawn_ex_usec),
          "is_raider_role_by_enum rejects exUsec (24)");

    // --- The label ---------------------------------------------------------
    check(eft_api::kind_label_fallback_wide(eft_api::npc_kind::raider) == L"Raider",
          "the raider kind falls back to the label \"Raider\"");
    check(eft_api::kind_label_fallback_wide(eft_api::npc_kind::pmc) == L"PMC",
          "the pmc kind falls back to the label \"PMC\"");

    std::printf((g_fail ? "FAILED " : "ok "));
    std::printf("%d assertions, %d failed\n", g_pass + g_fail, g_fail);
    return g_fail ? 1 : 0;
}
