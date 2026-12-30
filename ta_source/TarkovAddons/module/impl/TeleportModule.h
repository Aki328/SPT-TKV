#pragma once

#include <algorithm>
#include <cctype>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../Module.h"
#include "../ModuleCategory.h"
#include "../eft_api.h"
#include "../teleport_area.h"
#include "../../config/CheckboxValue.h"
#include "../game_state.h"
#include "../../il2cpp/Il2CppObjectInstance.h"
#include "../../il2cpp/il2utils.h"
#include "../../il2cpp/unity.h"

// In-raid destination browser.  Positions are read only from the currently
// loaded GameWorld; it never attempts a cross-map move or matchmaking request.
class TeleportModule : public Module
{
  public:
    // Keep the internal name stable: menu navigation uses it to detect the
    // Teleport sidebar. The display key controls only the visible card title.
    TeleportModule();


    void gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world,
        Il2CppObjectInstance main_player) override;

    void draw_menu_extra() override;

  private:
    struct destination
    {
        std::string name;
        unity::vector3 position{};
        int status = -1;         // ExfiltrationPoint.Status (a BYTE); -1 = n/a (transits)
        // Whether THIS PLAYER may leave by this extract. Added 2026-10-05 because
        // `status` is not eligibility: the same module's own comment above
        // (`ESP-parity active = Available(2) / Open(4,5)`) filtered the map selector on a
        // status byte, so an extract unusable because the player is Scav or a requirement is
        // unmet was offered as a live teleport destination. `unknown` falls back to the
        // status test, so a failed snapshot degrades to the old behaviour rather than to none.
        //
        // REVISED 2026-10-10: that comment's `Available(2) / Open(4,5)` table was itself wrong
        // -- 2 is `UncompleteRequirements`, not "Available". The status fallback is now
        // `RegularMode` (4) only, and the eligibility verdict already ANDs in the live status,
        // so both directions of the original misreport are closed. See eft_api.h
        // `exfil_status` and `exfil_eligibility_of`.
        eft_api::exfil_eligibility eligibility = eft_api::exfil_eligibility::unknown;
        // Everything the row has to say beyond the name: the required item and its
        // amount, the point's kind, and both time gates already resolved against the
        // raid clock (TimerRequirement and the Armored train's TravelState schedule).
        // Same struct the ESP labels draw from, so the two surfaces cannot disagree
        // about when an extract opens. `name` above stays the single display string
        // (transits have no label parts at all).
        eft_api::exfil_label_parts parts;
        // The trigger zone's world footprint, captured on the game thread so the
        // teleport can land on a random grounded point inside it instead of at the
        // raw trigger origin. `valid` stays false when the scan could not read a
        // collider, and then the legacy placement is used.
        teleport_area::area zone{};
        // Game-thread-only handle back to the live ExfiltrationPoint, kept so the
        // 1 Hz state refresh can re-read status/eligibility/countdown without
        // re-walking the controller arrays or touching the set fields. Never read
        // on the render thread (that side uses name/position/zone/parts only), and
        // never dereferenced without a liveness guard. Transits leave it null:
        // they carry no moving state.
        Il2CppObject* point = nullptr;
    };
    // ESP-parity "active" is decided by ELIGIBILITY when it is known -- and eligibility is
    // the conjunction of `EligiblePoints` membership AND a live status of RegularMode(4).
    // See the `eligibility` member and eft_api::exfil_eligibility_of.
    static bool exit_status_active(int status, eft_api::exfil_eligibility eligibility);
    // Shared with draw_menu_extra() on the render thread, so published as one
    // immutable snapshot rather than four separately-updated members.
    //
    // This used to be four plain members reassigned every gameworld_update with
    // std::move, while the render thread iterated them with no lock and no mutex
    // anywhere in this class. `destination` holds two std::strings, so a
    // concurrent move is a use-after-free on the string heap -- not a stale read.
    // See draw_menu_extra() for the reader side.
    struct destination_snapshot
    {
        std::string location_id;
        std::string transit_controller_name;
        std::vector<destination> exits;
        std::vector<destination> transits;
        Il2CppObject* main_player = nullptr;
    };
    std::mutex data_mutex_;
    std::shared_ptr<const destination_snapshot> snapshot_{
        std::make_shared<const destination_snapshot>() };

    // Game-thread-only cadence cache. `built_` is the mutable owner of the published
    // snapshot: the full rebuild (world change) allocates it fresh, and the steady
    // state re-publishes a FRESH COPY by pointer swap on each layer's own clock (see
    // gameworld_update), never by mutating the published object in place. The set
    // fields (names/positions/zones and every string) are never touched after publish,
    // so the render thread's copy keeps the same no-use-after-free guarantee the
    // immutable snapshot was introduced for.
    std::shared_ptr<destination_snapshot> built_;
    unsigned long long cached_world_epoch_ = 0;
    ULONGLONG exfil_state_ms_ = 0;   // moving exfil fields (status/eligibility/countdown)
    ULONGLONG transit_state_ms_ = 0; // late-appearing transit controller retry
    static constexpr ULONGLONG kExfilStateIntervalMs = 1000; // matches EspModule
    static constexpr ULONGLONG kTransitSetIntervalMs = 2000; // matches EspModule

    // Render-thread only. These are never touched by gameworld_update; the
    // clamping that used to happen there moved to draw_menu_extra(), which is
    // the only side that can observe a change.
    std::vector<destination> visible_exits_; // filtered view for the combo
    int selected_exit_ = -1;
    int selected_transit_ = -1;
    // Switch controlling whether the Extract combo lists only currently active
    // exits (ESP parity: Available/Open) or every exit on the map.
    CheckboxValue* active_extracts_only;

    void clear();

    // The location probe is NOT declared here any more: it is
    // eft_api::read_location_id, one definition shared with EspModule,
    // RaidDashboardModule, MapModule and AiLimitModule. See that function for
    // why the union of the old copies is the careful one.

    // `exfiltration_controller` is passed in rather than resolved here because
    // collect_exit_array is handed an ARRAY and has no controller of its own; the
    // refresh happens once per update in collect_exits (EligiblePoints() builds a
    // filtered array, so calling it per exit would be quadratic for no benefit).
    static void collect_exit_array(Il2CppArray* points, std::vector<destination>& out,
        size_t base_index, Il2CppObject* exfiltration_controller,
        const eft_api::exfil_raid_clock& raid_clock);

    // `main_player` supplies the Profile that `EligiblePoints(Profile)` requires; without
    // it exfil eligibility stays `unknown` and the map selector falls back to the status
    // test rather than hiding every exit.
    static void collect_exits(Il2CppObjectInstance& game_world, Il2CppObject* main_player,
        std::vector<destination>& out);

    static void collect_transits(Il2CppObjectInstance& game_world, std::vector<destination>& out);

    // Refresh ONLY the scalar moving fields (status, eligibility, timer/train
    // countdown) of an already-built snapshot, in place. The set fields (name,
    // position, zone, item, requirement_kinds) are left untouched, so the published
    // shape and the set part are unchanged. Game thread only.
    static void refresh_exfil_state(Il2CppObjectInstance& game_world, Il2CppObject* main_player,
        destination_snapshot& snap);

    static void draw_destination_combo(const char* label, const std::vector<destination>& entries, int& selected);

    // " (opens in 4:12, train departs in 2:00, pay 15000 Roubles)" -- the gate facts
    // the old card could not state, so a timer-gated exit or the paid car read as a
    // bare name next to "Not available". Empty when there is nothing to say.
    static std::string gate_suffix(const destination& entry);

    void teleport(const destination& entry, const destination_snapshot& snapshot) const;

    bool is_shoreline_pier_waterfront(const std::string& name, const std::string& location) const;

    static bool is_icebreaker_name(std::string name);

    bool is_shoreline_pier_boat(std::string name, const std::string& location) const;

    void clamp_selection();
};

// Locked doors are discovered from the loaded map's actual Door objects: every
// door the game says is locked behind a key, named by the key's own name.
//
// It used to be the other way round. The card carried two hard-coded MongoIDs
// and two hard-coded English room names beside them, so it went stale the
// moment the game renumbered its ids -- while the ESP's keypad overlay, reading
// the same doors live, kept working. Both surfaces now read module/locked_doors.h.
class LockedDoorsModule : public Module
{
  public:
    LockedDoorsModule();

    void application_update() override;

    void gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world,
        Il2CppObjectInstance main_player) override;

    void draw_menu_extra() override;

  private:
    struct entry
    {
        std::string name; // the key's own name; the door's own name when two doors want the same key
        unity::vector3 position{};
        // True once this door's lock status has moved off Locked(1) this gameworld
        // (unlocked/opened). A scalar flag so the draw side can tint/label the entry
        // distinctly without a string allocation in the snapshot. Set only by the
        // change-detection pass, never by the once-per-gameworld scan.
        bool unlocked = false;
    };
    // Same defect, same fix as TeleportModule above -- see the comment there.
    struct locked_doors_snapshot
    {
        std::string location_id;
        std::vector<entry> doors;
        Il2CppObject* main_player = nullptr;
    };
    std::mutex data_mutex_;
    std::shared_ptr<const locked_doors_snapshot> snapshot_{
        std::make_shared<const locked_doors_snapshot>() };

    int selected_ = -1;      // render thread only

    // Game-thread-only build/publish state. `built_` is the mutable owner; the door
    // list is built ONCE per gameworld (keyed on cached_world_epoch_), then a door's
    // moving lock status is change-detected on a low cadence and republished by
    // pointer swap only when something actually changed.
    std::shared_ptr<locked_doors_snapshot> built_;
    unsigned long long cached_world_epoch_ = 0;
    ULONGLONG door_state_ms_ = 0;               // change-detection cadence
    std::vector<Il2CppObject*> door_objects_;   // built_->doors[i]'s live Door component
    std::vector<uint8_t> door_states_;          // last-read _doorState per door

    // Change-detection cadence. There is no clean single setter to hook: the door
    // state write funnels through WorldInteractiveObject.set_DoorState (virtual, and
    // overridden by Door/KeycardDoor/LootableContainer) via a static SetDoorState
    // helper, so a base-class hook misses the subclass writes. A 1 Hz compare of the
    // once-built list's _doorState bytes is the reliable event.
    static constexpr ULONGLONG kDoorStateIntervalMs = 1000;
    // EDoorState (WorldInteractiveObject._doorState): byte [Flags]; see
    // eft_api::door_state in game_enums.h. "Unlocked" is any real state that is
    // not Locked.
    static constexpr uint8_t kDoorStateLocked = static_cast<uint8_t>(eft_api::door_state::locked);

    void clear();

    // This card had its own byte-identical copy of the location probe (as
    // MarkedRoomsModule, before the rename) and NEVER CALLED IT -- deleted
    // 2026-10-14 rather than forwarded. That was the one part of the
    // duplication that was pure dead weight.

    void scan_locked_doors(std::vector<entry>& out);

    void teleport(unity::vector3 destination, const locked_doors_snapshot& snapshot) const;
};
