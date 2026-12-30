// Zombie classification: the wild-spawn roles the game's own
// WildSpawnTypeExtension.IsInfected() answers for, and the order that keeps an
// infected PMC from being read as a player and an infected Tagilla from being
// read as a boss.
//
// Where the role list comes from
// -------------------------------
// Not from the event's spawn table. `BotHalloweenWithZombies.GetProfilesOnStart`
// starts waves of 60/61/62/63 only, so a list built from it would miss 64
// (infectedTagilla) and 83 (infectedScreamer) -- both of which the game really
// spawns and both of which the live predicate accepts. The arm checked here is
// `IsInfected`'s own body, disassembled from the 1.3.0.0.48484 dump (the
// 60..64 range maps to infectedAssault..infectedTagilla in GameDump/135148982,
// build 1.3.5.1.48982 -- unchanged):
//
//     lea  eax, [rcx-0x3c] ; cmp eax, 3 ; ja .not ; mov al, 1 ; ret   ; 60..63
//     cmp  ecx, 0x40 ; sete al                                          ; 64
//
// 83 is NOT in that body, and is pinned by hand in `is_infected_role_by_enum`
// because an infected screamer is still a zombie to the person looking at it.
//
// Why this can run offline
// ------------------------
// `classify_wild_spawn_role` asks the game about every role it does not pin, so
// most inputs here would need a live process. The infected arm answers BEFORE
// any of those calls, which makes these six roles pure and this case possible.
// A role outside the set would fall through to `wild_spawn_methods()`, so no
// non-infected role is passed to it below -- the boundary is checked through
// the pure `is_infected_role_by_enum` instead.
//
// The negative control
// --------------------
// Deleting the infected arm from `classify_wild_spawn_role` makes every case
// below fall through to `wild_spawn_methods()` and fail loudly, and deleting a
// single role from `is_infected_role_by_enum` is caught by the per-role table.
// `wild_spawn_boss_scourge_event_lab` (84) and
// `wild_spawn_pmc_bot_black_div_season` (82) sit directly against the boundaries
// the table claims -- 84 is one past IsInfected's `cmp ecx,0x40` arm and 82 is
// one before the hand-pinned screamer -- so an off-by-one widens the set and
// fails here.

#include <cstdio>
#include <string>

#include "../../TarkovAddons/module/eft_api.h"

// Link-time stubs. `eft_api.h` declares inline globals that reference these
// out-of-line symbols, and the harness links no logger, no safetyhook and no
// compatibility_profile. Nothing below calls any of them: the infected arm
// returns before the game is consulted, so this is link-time scaffolding only.
// Same shape as `lenssize_stubs.cpp`, which does this for
// `optics_lens_pipeline.h`.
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
        // stderr, and flushed: a widened set makes `classify_wild_spawn_role`
        // reach `wild_spawn_methods()` and die in a process with no game to
        // ask, and a buffered FAIL line would be lost in the crash. The run
        // still fails either way; this is so it fails with a reason.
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
    case eft_api::npc_kind::black_division: return "black_division";
    case eft_api::npc_kind::btr: return "btr";
    default: return "other";
    }
}

int main() {
    // --- The set the game's IsInfected answers for -------------------------
    struct role_case {
        int role;
        const char* name;
    };
    static const role_case infected[] = {
        {eft_api::wild_spawn_infected_assault, "infectedAssault (60)"},
        {eft_api::wild_spawn_infected_pmc, "infectedPmc (61)"},
        {eft_api::wild_spawn_infected_civil, "infectedCivil (62)"},
        {eft_api::wild_spawn_infected_laborant, "infectedLaborant (63)"},
        {eft_api::wild_spawn_infected_tagilla, "infectedTagilla (64)"},
        {eft_api::wild_spawn_infected_screamer, "infectedScreamer (83)"},
    };
    for (const role_case& r : infected) {
        check(eft_api::is_infected_role_by_enum(r.role),
              ("is_infected_role_by_enum accepts " + std::string(r.name)).c_str());
    }

    // --- The boundary, from the pure predicate -----------------------------
    // 59 and 65 sit either side of IsInfected's `lea/cmp eax,3` arm; 82 is the
    // Black Division PMC bot one below the hand-pinned screamer; 84 is the
    // Scourge Event lab boss one past IsInfected's `cmp ecx,0x40`.
    struct not_infected_case {
        int role;
        const char* name;
    };
    static const not_infected_case not_infected[] = {
        {59, "one below infectedAssault"},
        {65, "one above infectedTagilla"},
        {eft_api::wild_spawn_pmc_bot_black_div_season, "pmcBotBlackDivSeason (82), one below the screamer"},
        {eft_api::wild_spawn_boss_scourge_event_lab, "bossScourgeEventLab (84), one above infectedTagilla"},
        {eft_api::wild_spawn_shooter_btr, "shooterBTR (46)"},
        {eft_api::wild_spawn_black_division, "blackDivision (68)"},
        {eft_api::wild_spawn_civilian, "civilian (74)"},
    };
    for (const not_infected_case& r : not_infected) {
        check(!eft_api::is_infected_role_by_enum(r.role),
              ("is_infected_role_by_enum rejects " + std::string(r.name)).c_str());
    }

    // A negative role is not a role at all, and must not land in the set by
    // accident of an unsigned comparison.
    check(!eft_api::is_infected_role_by_enum(-1), "is_infected_role_by_enum rejects -1");

    // --- The classifier, which is where the order matters ------------------
    // Last, and after a flush: for a role the table does not accept, this falls
    // through to the game, and in-process there is no game to ask.
    std::fflush(stdout);
    for (const role_case& r : infected) {
        const eft_api::npc_kind kind = eft_api::classify_wild_spawn_role(r.role);
        check(kind == eft_api::npc_kind::infected,
              ("classify_wild_spawn_role returns infected for " + std::string(r.name)
               + " -- got " + kind_name(kind)).c_str());
    }

    // --- The label ----------------------------------------------------------
    check(eft_api::kind_label_fallback_wide(eft_api::npc_kind::infected) == L"Zombie",
          "the infected kind falls back to the label \"Zombie\"");

    std::printf((g_fail ? "FAILED " : "ok "));
    std::printf("%d assertions, %d failed\n", g_pass + g_fail, g_fail);
    return g_fail ? 1 : 0;
}
