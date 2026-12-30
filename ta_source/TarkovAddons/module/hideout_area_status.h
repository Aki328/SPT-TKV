#pragma once
// The hideout area's STATUS, and the one question about it that matters.
//
// WHY ITS OWN HEADER, and it is the same reason
// module/hideout_requirement_state.h and module/hideout_gate_label.h are
// theirs: the interesting part is a DECISION, and a decision that can only be
// reached by walking managed objects cannot be tested. This header depends
// only on game_enums.h (<cstdint>) -- no IL2CPP, no Windows headers -- so a
// harness case can compile it and ask the questions.
//
// The enum is transcribed from GameDump/.../Hideout/EAreaStatus.cs, and the
// values are stored raw rather than mapped to strings: nothing needs the name
// at runtime yet, and a stale name is worse than an honest number.

#include "game_enums.h"

namespace hideout_area {

    // area_status (EFT.Hideout.EAreaStatus) lives in module/game_enums.h with
    // its dump.cs provenance; it is a PLAIN FIELD on AreaData (ISIL
    // AreaData.get_Status(): `Return this._status (EFT.Hideout.EAreaStatus)`),
    // so reading it costs nothing and cannot itself fail the way a StageAt()
    // managed call can.

    // IS THIS AREA'S BUILD UNDERWAY? And the answer decides whether the area's
    // requirements are still OUTSTANDING.
    //
    // THE GAME DEDUCTS THE ITEMS WHEN THE BUILD STARTS, so an area that is
    // already constructing has been PAID FOR: the player handed the bolts over
    // when they pressed the button, and the requirement list the hideout
    // still carries for it is a record of what was spent, not of what is
    // missing.
    //
    // Reading those as outstanding is what made the hideout progress claim
    // the player was short of items they had already given -- and it put those
    // items in the hideout WISHLIST, so the teleporter's hideout filter
    // chased bolts the player had already delivered.
    //
    // THE STATES, from EAreaStatus:
    //
    //   Constructing (3)            the build is running
    //   ReadyToInstallConstruct (4) the build is done, waiting to be installed
    //   Upgrading (7)               the same, for a level upgrade
    //   ReadyToInstallUpgrade (8)   the same, for a level upgrade
    //   AutoUpgrading (10)          the build is running, and the hideout
    //                               started it rather than the player
    //
    // THE STATES THAT ARE NOT IN HERE, and why:
    //
    //   ReadyToConstruct (2) / ReadyToUpgrade (6) -- the items have NOT been
    //   handed over yet, so the requirements ARE outstanding. That is the case
    //   the wishlist is for.
    //   LockedToConstruct (1) / LockedToUpgrade (5) -- locked, so the player
    //   cannot build the area at all. Their requirements are still real, and
    //   dropping them would hide a genuine need; the time-gated areas are the
    //   same case.
    //
    // NOT SET (0) and the unreadable sentinel (-1) are NOT in here either: a
    // status we could not read must not be allowed to invent an answer, and
    // dropping a requirement on a guess is worse than showing one that is
    // already paid for.
    inline bool is_in_progress(const int status) {
        switch (status) {
        case static_cast<int>(area_status::constructing):
        case static_cast<int>(area_status::ready_to_install_construct):
        case static_cast<int>(area_status::upgrading):
        case static_cast<int>(area_status::ready_to_install_upgrade):
        case static_cast<int>(area_status::auto_upgrading):
            return true;
        default:
            return false;
        }
    }

    // Is the build done and only waiting for the player to press the button?
    //
    // It is a different state from "building" -- nothing is running -- but
    // the items are equally spent, so it is equally not outstanding, and the
    // card words it differently.
    inline bool is_ready_to_install(const int status) {
        return status == static_cast<int>(area_status::ready_to_install_construct)
            || status == static_cast<int>(area_status::ready_to_install_upgrade);
    }

} // namespace hideout_area
