#include "common.h"
#include "TeleportModule.h"
#include "../locked_doors.h"
#include "../teleport_area_game.h"

#include <unordered_map>

// Keep the internal name stable: menu navigation uses it to detect the
// Teleport sidebar. The display key controls only the visible card title.
TeleportModule::TeleportModule() : Module("Map Selector", Teleport, "map_selector_mod"),
                                   active_extracts_only(conf(new CheckboxValue(false, "active_extracts_only_cb"))) {}




void TeleportModule::gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world,
    Il2CppObjectInstance main_player) {
    if (!game_state::is_in_raid)
    {
        clear();
        return;
    }

    // Cache key: the stable world identity (world_epoch) ONLY. world_epoch moves on
    // every scene-replacing boundary (raid start/end, transit, hideout->raid), and the
    // location id is constant inside one raid, so it contributes nothing to the rebuild
    // decision. The raw GameWorld pointer is deliberately NOT the key either: it is
    // unstable between frames around a hideout->raid load (see game_state.h), so keying
    // on it would rebuild every tick -- the leak the ESP already measured.
    const unsigned long long world_epoch = game_state::game_world_identity();

    if (world_epoch != cached_world_epoch_)
    {
        // FULL REBUILD -- the rare tick, once per gameworld. Positions, names, kinds and
        // trigger zones are all captured here; they are fixed for the raid, so the
        // steady state below never pays for them again.
        auto next = std::make_shared<destination_snapshot>();
        next->main_player = main_player.get_instance();
        next->location_id = eft_api::read_location_id(game_world_class, game_world);
        Il2CppObject* transit_controller = game_world.get_field<Il2CppObject*>("<TransitController>k__BackingField");
        next->transit_controller_name =
            (transit_controller && transit_controller->klass && transit_controller->klass->name)
            ? transit_controller->klass->name
            : "Not available";
        collect_exits(game_world, main_player.get_instance(), next->exits);
        collect_transits(game_world, next->transits);

        cached_world_epoch_ = world_epoch;
        exfil_state_ms_ = 0;
        transit_state_ms_ = 0;

        // One pointer swap under the lock. The render thread keeps whatever snapshot
        // it already holds alive until it is finished drawing with it.
        std::lock_guard<std::mutex> lock(data_mutex_);
        built_ = next;
        snapshot_ = next;
        return;
    }

    // STEADY STATE. The set part is fixed; refresh only what moves, on its own clock,
    // and re-publish the cached shared_ptr by pointer swap. A FRESH copy is made and
    // mutated rather than the published object, so the render thread never races an
    // in-place scalar write against its copy of the vector.
    if (!built_) return;

    const ULONGLONG now = GetTickCount64();

    // Exfil moving state (status/eligibility/countdown) plus the player pointer and a
    // late-populating location id.
    if (exfil_state_ms_ == 0 || now - exfil_state_ms_ >= kExfilStateIntervalMs)
    {
        exfil_state_ms_ = now;
        auto next = std::make_shared<destination_snapshot>(*built_);
        next->main_player = main_player.get_instance();
        // The location id can read empty on the first frames of a load; fill it once it
        // resolves (read_location_id memoises only non-empty ids, so this is one cheap
        // managed read until then, then a memo hit).
        if (next->location_id.empty())
            next->location_id = eft_api::read_location_id(game_world_class, game_world);
        refresh_exfil_state(game_world, main_player.get_instance(), *next);
        std::lock_guard<std::mutex> lock(data_mutex_);
        built_ = next;
        snapshot_ = next;
    }

    // Transit "state": the controller can appear a tick or two after the world is
    // first built, so re-check it on the transit clock. A change here is rare
    // (once per raid at most); it rebuilds the transit half into a fresh snapshot
    // and copies the exits set, rather than rebuilding the whole world.
    if (transit_state_ms_ == 0 || now - transit_state_ms_ >= kTransitSetIntervalMs)
    {
        transit_state_ms_ = now;
        Il2CppObject* transit_controller = game_world.get_field<Il2CppObject*>("<TransitController>k__BackingField");
        const std::string controller_name =
            (transit_controller && transit_controller->klass && transit_controller->klass->name)
            ? transit_controller->klass->name
            : "Not available";
        const bool controller_changed = controller_name != built_->transit_controller_name;
        const bool retry_empty = built_->transits.empty() && controller_name != "Not available";
        if (controller_changed || retry_empty)
        {
            auto next = std::make_shared<destination_snapshot>(*built_);
            next->transit_controller_name = controller_name;
            next->transits.clear(); // collect_transits appends; a copied set must not duplicate
            collect_transits(game_world, next->transits);
            std::lock_guard<std::mutex> lock(data_mutex_);
            built_ = next;
            snapshot_ = next;
        }
    }
}

void TeleportModule::draw_menu_extra() {
    // One shared_ptr copy pins the whole snapshot -- exits, transits, strings and
    // the player pointer -- for the rest of this draw, with no lock held.
    std::shared_ptr<const destination_snapshot> snapshot;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        snapshot = snapshot_;
    }
    const destination_snapshot& snap = *snapshot;
    const bool ready = game_state::is_in_raid && snap.main_player != nullptr;

    // Rebuild the filtered view on menu draw (statuses refresh with the
    // gameworld cadence; the filter mirrors what the ESP extracts overlay
    // reports as currently usable).
    visible_exits_.clear();
    if (active_extracts_only->get_value())
    {
        for (const auto& e : snap.exits)
            // Eligibility decides, not the status byte: this filter is what makes an
            // extract TELEPORTABLE, so a wrong word here is a wrong destination rather
            // than a cosmetic label. `unknown` falls back to the status test.
            if (exit_status_active(e.status, e.eligibility))
                visible_exits_.push_back(e);
    }
    else
        visible_exits_ = snap.exits;
    // Clamping lived in gameworld_update() and raced the selection index from
    // this thread. It belongs here, where the filtered view is actually built.
    if (selected_exit_ >= static_cast<int>(visible_exits_.size()))
        selected_exit_ = visible_exits_.empty() ? -1 : 0;
    if (snap.exits.empty())
        selected_exit_ = -1;
    else if (selected_exit_ < 0)
        selected_exit_ = 0;
    if (snap.transits.empty())
        selected_transit_ = -1;
    else if (selected_transit_ < 0 || static_cast<size_t>(selected_transit_) >= snap.transits.size())
        selected_transit_ = 0;
    // DISAMBIGUATE COLLIDING NAMES, before the gate suffix goes on. Event maps can
    // field two exits whose names truncate to the same combo string --
    // laboratory_event has two "Garage" rows: one disabled by the event, one
    // secret and car-key gated. Identical rows are unselectable on purpose, so
    // every row in a colliding group gets a short note built from the fields that
    // DIFFER within the group (secret / required item / eligibility / status).
    // The note goes ahead of the gate suffix so the combo cannot truncate it away.
    for (size_t i = 0; i < visible_exits_.size(); ++i)
    {
        destination& e = visible_exits_[i];
        bool diff_secret = false, diff_item = false, diff_elig = false, diff_status = false;
        size_t group_size = 0, group_pos = 0;
        for (size_t j = 0; j < visible_exits_.size(); ++j)
        {
            const destination& o = visible_exits_[j];
            if (o.name != e.name) continue;
            ++group_size;
            if (j < i) ++group_pos;
            if (j == i) continue;
            diff_secret |= o.parts.secret != e.parts.secret;
            diff_item   |= o.parts.item != e.parts.item;
            diff_elig   |= o.eligibility != e.eligibility;
            diff_status |= o.status != e.status;
        }
        if (group_size < 2) continue;
        std::string joined;
        const auto add_note = [&joined](const std::string& n) {
            if (!joined.empty()) joined += ", ";
            joined += n;
        };
        if (diff_secret && e.parts.secret) add_note("secret");
        if (diff_item && !e.parts.item.empty()) add_note("needs " + e.parts.item);
        if (diff_elig)
            add_note(e.eligibility == eft_api::exfil_eligibility::eligible ? "eligible"
                : e.eligibility == eft_api::exfil_eligibility::not_eligible ? "blocked" : "unknown");
        if (diff_status) add_note("status " + std::to_string(e.status));
        if (joined.empty())
            joined = "#" + std::to_string(group_pos + 1); // indistinguishable rows: number them
        e.name += " (" + joined + ")";
    }
    // The row has to carry the gate facts the combo cannot otherwise show. A bare
    // name next to a filtered-out extract was the 2026-11-04 report in the ESP's
    // words: the Armored train had no ETA and the paid car extract just vanished
    // behind "Not available" with no hint that money opens it.
    for (auto& e : visible_exits_)
        e.name += gate_suffix(e);
    ImGui::TextColored(menu::palette::muted, "%s", i18n::tr("tp_current_map").c_str());
    ImGui::TextColored(menu::palette::accent2, "%s", ready && !snap.location_id.empty() ? snap.location_id.c_str() : i18n::tr("tp_enter_raid_to_select_map").c_str());
    ImGui::TextColored(menu::palette::muted, i18n::tr("tp_transit_controller_fmt").c_str(),
        ready ? snap.transit_controller_name.c_str() : i18n::tr("tp_not_available").c_str());
    if (ready && snap.transit_controller_name == "NetworkTransitController")
        ImGui::TextColored(menu::palette::accent, "%s", i18n::tr("tp_network_transit_active").c_str());
    ImGui::Dummy(ImVec2(0, 6.f * menu::get_scale_factor()));

    draw_destination_combo(i18n::tr("tp_extract").c_str(), visible_exits_, selected_exit_);
    if (ImGui::Button(i18n::tr("tp_teleport_extract").c_str(), ImVec2(-1.f, 0.f)) && ready && selected_exit_ >= 0
        && static_cast<size_t>(selected_exit_) < visible_exits_.size())
        teleport(visible_exits_[static_cast<size_t>(selected_exit_)], snap);

    ImGui::Dummy(ImVec2(0, 6.f * menu::get_scale_factor()));
    draw_destination_combo(i18n::tr("tp_transit").c_str(), snap.transits, selected_transit_);
    if (ImGui::Button(i18n::tr("tp_teleport_transit").c_str(), ImVec2(-1.f, 0.f)) && ready && selected_transit_ >= 0
        && static_cast<size_t>(selected_transit_) < snap.transits.size())
        teleport(snap.transits[static_cast<size_t>(selected_transit_)], snap);

    if (!ready)
        ImGui::TextColored(menu::palette::muted, "%s", i18n::tr("tp_destinations_appear").c_str());
}

bool TeleportModule::exit_status_active(int status, eft_api::exfil_eligibility eligibility) {
    // The game already answers "can this player leave by it right now" --
    // ExfiltrationController.EligiblePoints() -- and an extract can sit at status 2
    // "UncompleteRequirements" while being absent from it (Scav, unmet requirement,
    // entry-point gated). Filtering on the status byte therefore offered unusable
    // extracts as destinations.
    //
    // AND THE CONVERSE, which is why this is a conjunction rather than an either/or:
    // `EligiblePoints` does not read `_status` at all (it filters on `Settings.Chance > 0`,
    // `Settings.Name`, `EligibleEntryPoints.Contains(entryPoint)`), so membership alone
    // happily reports an extract that is at `UncompleteRequirements` or `Awaiting
    // activation`. `exfil_eligibility_of` is therefore the conjunction of the two, and this
    // function just interviews its result.
    if (eligibility == eft_api::exfil_eligibility::eligible) return true;
    if (eligibility == eft_api::exfil_eligibility::not_eligible) return false;
    // unknown: the snapshot could not be taken, so keep the previous behaviour rather
    // than hiding every exit.
    //
    // `RegularMode` only. The old test was `status == 2 || 4 || 5`, and 2 is
    // `UncompleteRequirements` -- a point whose requirements are NOT met, i.e. exactly
    // the state this checkbox exists to exclude. See the enum table in eft_api.h.
    return status == static_cast<int>(eft_api::exfil_status::regular_mode);
}

void TeleportModule::clear() {
    selected_exit_ = selected_transit_ = -1;
    visible_exits_.clear();
    built_.reset();
    cached_world_epoch_ = 0;
    exfil_state_ms_ = 0;
    transit_state_ms_ = 0;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        snapshot_ = std::make_shared<const destination_snapshot>();
    }
}

// The location probe that used to be defined here -- twice in this file,
// byte-identically, once for TeleportModule and once for LockedDoorsModule --
// is now eft_api::read_location_id, which is the union of what all the copies
// did. Both were inlined by LTCG (only EspModule's survives as a symbol in the
// .map), so merging them saved nothing measurable. One definition is the point.

void TeleportModule::collect_exit_array(Il2CppArray* points, std::vector<destination>& out,
    size_t base_index, Il2CppObject* exfiltration_controller,
    const eft_api::exfil_raid_clock& raid_clock) {
    const auto point_elems = eft_api::il2cpp_array_range<Il2CppObject*>(points);
    for (il2cpp_array_size_t i = 0; i < points->max_length; ++i)
    {
        auto* point = point_elems[i];
        if (!eft_api::is_il2cpp_object_likely_valid(point)) continue;
        // Feeds the staleness watchdog in refresh_exfil_eligibility; see the note at
        // the same call in EspModule's exfil loop.
        eft_api::note_live_exfil_point(point);
        auto* go = unity::component_get_game_object(point);
        auto* transform = go ? unity::gameobject_get_transform(go) : nullptr;
        if (!transform) continue;
        // ONE pass over the point for everything the row needs: name, required item
        // with amount, kind, and both time gates resolved against the raid clock.
        // The ESP scan reads the same function, which is what keeps the card and the
        // world labels from disagreeing about when an extract opens.
        eft_api::exfil_label_parts parts =
            eft_api::try_get_exfil_label_parts(point, raid_clock);
        destination dest;
        dest.name = parts.name.empty()
            ? "Extract " + std::to_string(base_index + i + 1)
            : std::move(parts.name);
        dest.position = unity::transform_get_pos(transform);
        // Same status source the ESP extracts drawing uses (EExfiltrationStatus:
        // 1=NotPresent, 2=UncompleteRequirements, 3=Countdown, 4=RegularMode,
        // 5=Pending, 6=AwaitsManualActivation, 7=Hidden).
        // Status is a BYTE (ISIL ExfiltrationPoint.txt:95 -- movzx eax,byte ptr
        // [rcx+58h]) and it is not eligibility. Read through the game's own getter, and
        // take the eligibility verdict from `EligiblePoints()`; see
        // eft_api::exfil_eligibility_of for why inferring this from a status byte is wrong.
        dest.status = eft_api::get_exfil_status(point);
        dest.eligibility = eft_api::exfil_eligibility_of(point);
        dest.parts = std::move(parts);
        teleport_area::area zone{};
        teleport_area::capture_trigger_area(go, zone);
        dest.zone = zone;
        dest.point = point;
        out.push_back(std::move(dest));
    }
}

std::string TeleportModule::gate_suffix(const destination& entry) {
    const eft_api::exfil_label_parts& p = entry.parts;
    std::vector<std::string> notes;

    if (p.timer_gated && p.open_in_s > 0)
    {
        notes.push_back(std::format("opens in {}:{:02}{}", p.open_in_s / 60, p.open_in_s % 60,
            p.opens_after_raid ? ", raid ends first" : ""));
    }
    else if (p.train_gated && p.train_in_s > 0)
    {
        notes.push_back(std::format("train {} in {}:{:02}{}", p.train_departs ? "departs" : "arrives",
            p.train_in_s / 60, p.train_in_s % 60, p.train_after_raid ? ", raid ends first" : ""));
    }
    else if (p.train_gated && p.train_in_s == 0)
        notes.push_back(p.train_departs ? "train departing" : "train arrived");

    if (!p.item.empty())
    {
        if (p.item_transfer)
            // "give", not "pay": the item is handed over to activate the exit
            // (car extracts, secret exits) -- it is not a purchase. User wording,
            // 2026-11-05.
            notes.push_back(p.item_count > 0
                ? std::format("give {} {}", p.item_count, p.item)
                : std::format("give {}", p.item));
        else
            notes.push_back("need Item " + p.item);
    }
    else if (p.manual_activation)
        notes.push_back("awaiting activation");

    // A Scav-cooperation exit is "active" long before it is usable alone: the missing
    // ingredient is another player, not a status phase. Reported 2026-11-04.
    if (p.scav_coop)
        notes.push_back("needs co-op partner");

    if (notes.empty()) return {};
    std::string suffix = " (";
    for (size_t i = 0; i < notes.size(); ++i)
    {
        if (i) suffix += ", ";
        suffix += notes[i];
    }
    suffix += ")";
    return suffix;
}

void TeleportModule::collect_exits(Il2CppObjectInstance& game_world,
    Il2CppObject* main_player, std::vector<destination>& out) {
    Il2CppObject* controller = game_world.get_field<Il2CppObject*>(
        "<ExfiltrationController>k__BackingField");
    if (!eft_api::is_il2cpp_object_likely_valid(controller)) return;
    const uintptr_t controller_base = reinterpret_cast<uintptr_t>(controller);

    // ONE raid-clock reading for both arrays, taken here for the same reason the
    // eligibility refresh is: the two gates are resolved against the same instant,
    // so a point cannot report "opens in 10" and its sibling "opens in 9" from two
    // separate samples. Main/game thread only, like the rest of this function.
    const eft_api::exfil_raid_clock raid_clock = eft_api::exfil_raid_clock_now();

    // ONCE per update, ABOVE both branches -- it used to sit inside the regular-points
    // `if`, so when that field failed to resolve, SecretEligiblePoints was never read either
    // and the entire snapshot went stale. Placed next to the controller check, where neither
    // branch can skip it.
    //
    // EligiblePoints(Profile) needs a Profile, so `main_player` is threaded in from
    // gameworld_update. Without it the regular list is not taken and eligibility stays
    // `unknown`; the map selector then falls back to the status test rather than hiding
    // every exit.
    eft_api::refresh_exfil_eligibility(controller, main_player);

    // Regular points...
    // resolve_field_trusted, not resolve_field: the controller instance has just been
    // liveness-validated above. The trusted variant still observes `initialized` and
    // never forces Class::Init (so it cannot drive the 0x5D9121 freed-parent fault), but
    // it is NOT memoised -- this slow clock re-reads the field VALUE every pass anyway.
    if (FieldInfo* points_field = il2utils::resolve_field_trusted(
            controller->klass, "<ExfiltrationPoints>k__BackingField");
        points_field && points_field->offset > 0)
    {
        auto* points = *reinterpret_cast<Il2CppArray**>(controller_base + points_field->offset);
        if (points) collect_exit_array(points, out, out.size(), controller, raid_clock);
    }

    // ...and SECRET (hidden) points — a separate array the game never feeds
    // into EligiblePoints. Item-gated secret extracts carry the same
    // Requirements structure, so the "need Item X" labeling applies.
    if (FieldInfo* secret_field = il2utils::resolve_field_trusted(
            controller->klass, "<SecretExfiltrationPoints>k__BackingField");
        secret_field && secret_field->offset > 0)
    {
        auto* secrets = *reinterpret_cast<Il2CppArray**>(controller_base + secret_field->offset);
        if (secrets) collect_exit_array(secrets, out, out.size(), controller, raid_clock);
    }
}

void TeleportModule::collect_transits(Il2CppObjectInstance& game_world, std::vector<destination>& out) {
    Il2CppObject* controller = game_world.get_field<Il2CppObject*>("<TransitController>k__BackingField");
    if (!eft_api::is_il2cpp_object_likely_valid(controller)) return;
    // Same trusted resolve as the exfil arrays: the controller instance is liveness-
    // validated above, and the trusted variant observes `initialized` (never forces
    // Class::Init) while skipping the memo table.
    unity::dict<int, Il2CppObject*>* points = nullptr;
    if (const FieldInfo* bid = il2utils::resolve_field_trusted(controller->klass, "pointsById"))
        points = *reinterpret_cast<unity::dict<int, Il2CppObject*>**>(
            reinterpret_cast<uintptr_t>(controller) + bid->offset);
    if (!points || points->m_i_count <= 0) return;
    out.reserve(points->m_i_count);
    for (int i = 0; i < points->m_i_count; ++i)
    {
        auto* point = points->get_value_by_index(i);
        if (!eft_api::is_il2cpp_object_likely_valid(point)) continue;
        auto* go = unity::component_get_game_object(point);
        auto* transform = go ? unity::gameobject_get_transform(go) : nullptr;
        if (!transform) continue;
        std::string name = eft_api::try_get_transit_display_name(point);
        if (name.empty()) name = "Transit " + std::to_string(i + 1);
        destination dest;
        dest.name = std::move(name);
        dest.position = unity::transform_get_pos(transform);
        teleport_area::area zone{};
        teleport_area::capture_trigger_area(go, zone);
        dest.zone = zone;
        out.push_back(std::move(dest));
    }
}

void TeleportModule::refresh_exfil_state(Il2CppObjectInstance& game_world,
    Il2CppObject* main_player, destination_snapshot& snap) {
    Il2CppObject* controller = game_world.get_field<Il2CppObject*>(
        "<ExfiltrationController>k__BackingField");
    if (!eft_api::is_il2cpp_object_likely_valid(controller)) return;

    // ONE refresh + ONE raid clock per pass, exactly as collect_exits did: the
    // eligible set is a per-controller snapshot and the countdown is measured
    // against one instant, so two points opening at the same StartTime cannot
    // disagree by a frame.
    eft_api::refresh_exfil_eligibility(controller, main_player);
    const eft_api::exfil_raid_clock raid_clock = eft_api::exfil_raid_clock_now();

    for (destination& e : snap.exits)
    {
        if (!eft_api::is_il2cpp_object_likely_valid(e.point)) continue;
        // Feeds the staleness watchdog in refresh_exfil_eligibility, same as the
        // full rebuild's collect_exit_array does.
        eft_api::note_live_exfil_point(e.point);

        // Moving fields only. try_get_exfil_label_parts rebuilds name/item/kind
        // strings too, but only the SCALAR countdown fields are copied back, so the
        // set part captured on the full rebuild is never overwritten -- and no
        // string is assigned here, which is what keeps this safe against the
        // render thread's concurrent read of the same snapshot.
        const eft_api::exfil_label_parts fresh =
            eft_api::try_get_exfil_label_parts(e.point, raid_clock);
        e.parts.open_in_s = fresh.open_in_s;
        e.parts.opens_after_raid = fresh.opens_after_raid;
        e.parts.train_state = fresh.train_state;
        e.parts.train_in_s = fresh.train_in_s;
        e.parts.train_departs = fresh.train_departs;
        e.parts.train_after_raid = fresh.train_after_raid;

        e.status = eft_api::get_exfil_status(e.point);
        e.eligibility = eft_api::exfil_eligibility_of(e.point);
    }
}

void TeleportModule::draw_destination_combo(const char* label, const std::vector<destination>& entries, int& selected) {
    if (entries.empty())
    {
        ImGui::TextColored(menu::palette::muted, i18n::tr("tp_none_found_fmt").c_str(), label);
        return;
    }
    if (selected < 0 || static_cast<size_t>(selected) >= entries.size()) selected = 0;
    ImGui::TextColored(menu::palette::muted, "%s", label);
    if (ImGui::BeginCombo((std::string("##") + label).c_str(), entries[static_cast<size_t>(selected)].name.c_str()))
    {
        for (size_t i = 0; i < entries.size(); ++i)
            if (ImGui::Selectable(entries[i].name.c_str(), selected == static_cast<int>(i))) selected = static_cast<int>(i);
        ImGui::EndCombo();
    }
}

void TeleportModule::teleport(const destination& entry, const destination_snapshot& snapshot) const {
    if (!eft_api::is_il2cpp_object_likely_valid(snapshot.main_player)) return;
    auto* go = unity::component_get_game_object(snapshot.main_player);
    auto* transform = go ? unity::gameobject_get_transform(go) : nullptr;
    if (!transform) return;

    unity::vector3 destination = entry.position;
    // Pier Boat and Icebreaker should land at one shared safe point. Use
    // Icebreaker's live trigger position when the Pier Boat entry is used.
    if (is_shoreline_pier_boat(entry.name, snapshot.location_id))
    {
        for (const TeleportModule::destination& transit : snapshot.transits)
        {
            if (is_icebreaker_name(transit.name))
            {
                destination = transit.position;
                break;
            }
        }
    }
    const bool use_pier_offset = is_shoreline_pier_waterfront(entry.name, snapshot.location_id);

    // For a trigger we could read a zone for (and that is not the shoreline
    // waterfront special case), land on a random grounded point inside the zone
    // instead of at the raw trigger origin. The navmesh snap is what keeps the
    // player on walkable ground; the random point is what keeps it inside the
    // exfil/transit area rather than at its out-of-bounds centre.
    if (!use_pier_offset && entry.zone.valid)
    {
        unity::vector3 grounded{};
        if (teleport_area::land_in_area(entry.zone, grounded))
        {
            // A non-finite landing point would move the player to a garbage
            // coordinate (the far-teleport bug); refuse rather than propagate it.
            if (std::isfinite(grounded.x) && std::isfinite(grounded.y) && std::isfinite(grounded.z))
            {
                unity::transform_set_pos(transform, grounded);
                return;
            }
            logger::warn("Teleport: landed point is non-finite; falling back to the raw destination");
        }
        // No standable point in the zone: fall through to the legacy placement
        // rather than teleporting nowhere.
    }

    if (use_pier_offset)
    {
        // Shoreline's north axis is +Z. Move away from the water-side
        // trigger: 20 ft north (~6.1 m) and 10 ft up (~3.05 m).
        destination.z += 6.1f;
        destination.y += 3.05f;
    }
    else
    {
        destination.y += 0.25f; // prevents placing the player below terrain at a trigger origin
    }
    // The far-teleport bug is a non-finite position; refuse to move the player to
    // one rather than let the transform land on a garbage coordinate (~2^63 m).
    if (!std::isfinite(destination.x) || !std::isfinite(destination.y) || !std::isfinite(destination.z))
    {
        logger::warn("Teleport: refusing non-finite destination");
        return;
    }
    unity::transform_set_pos(transform, destination);
}

bool TeleportModule::is_shoreline_pier_waterfront(const std::string& name, const std::string& location_id) const {
    std::string location = location_id;
    std::string destination_name = name;
    auto lower = [](std::string& value) {
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
    };
    lower(location);
    lower(destination_name);
    if (location.find("shoreline") == std::string::npos) return false;
    return destination_name.find("icebreaker") != std::string::npos
        || destination_name.find("pier boat") != std::string::npos;
}

bool TeleportModule::is_icebreaker_name(std::string name) {
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return name.find("icebreaker") != std::string::npos;
}

bool TeleportModule::is_shoreline_pier_boat(std::string name, const std::string& location) const {
    if (!is_shoreline_pier_waterfront(name, location)) return false;
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return name.find("pier boat") != std::string::npos;
}

void TeleportModule::clamp_selection() {
    // Retained for source compatibility, but it is now a no-op: the clamping
    // moved into draw_menu_extra(), the only thread that owns the selection
    // indices. Running it from gameworld_update() raced them.
}

namespace {
// WorldInteractiveObject._doorState is a byte-backed [Flags] EDoorState:
// 1=Locked, 2=Shut, 4=Open, 8=interaction-busy (see eft_api::door_state). Returns
// 0 when the field cannot be read, and 0 is deliberately NOT a valid state so a
// failed read never reads as "unlocked".
uint8_t read_door_state(Il2CppObject* door_obj) {
    if (!eft_api::is_il2cpp_object_likely_valid(door_obj)) return 0;
    return Il2CppObjectInstance(door_obj).get_field<uint8_t>("_doorState");
}
} // namespace

LockedDoorsModule::LockedDoorsModule() : Module("Locked Doors", Teleport, "locked_doors_mod") {}


void LockedDoorsModule::application_update() {
    // The game thread, and the ONLY place a raid END is observable: the
    // gameworld_update hook runs only while a raid is live (the dispatcher gates it),
    // so the out-of-raid branch in there never ran. Clearing here is what makes the
    // next raid rescan.
    if (!game_state::is_in_raid && cached_world_epoch_ != 0)
        clear();
}


void LockedDoorsModule::gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world,
    Il2CppObjectInstance main_player) {
    // The door LIST is built once per gameworld (keyed on world_epoch); only a door's
    // lock status moves after that, and that is change-detected on a low cadence and
    // republished by pointer swap ONLY when something actually changed. The 1 s
    // empty-retry loop and the per-tick player carry-forward are gone: a door that is
    // still locked at the first scan stays in the list, and a door unlocked later flips
    // its entry's `unlocked` flag instead of re-walking the whole map.
    const unsigned long long world_epoch = game_state::game_world_identity();

    if (world_epoch != cached_world_epoch_)
    {
        auto next = std::make_shared<locked_doors_snapshot>();
        next->main_player = main_player.get_instance();
        next->location_id = eft_api::read_location_id(game_world_class, game_world);
        {
            TA_ZONE_N("locked_doors::scan");
            scan_locked_doors(next->doors);
        }
        cached_world_epoch_ = world_epoch;
        door_state_ms_ = GetTickCount64();
        std::lock_guard<std::mutex> lock(data_mutex_);
        built_ = next;
        snapshot_ = next;
        return;
    }

    if (!built_) return;

    const ULONGLONG now = GetTickCount64();
    if (now - door_state_ms_ < kDoorStateIntervalMs) return;
    door_state_ms_ = now;

    // Change detection on a fresh copy, so the render thread never races an in-place
    // mutation of the published snapshot.
    Il2CppObject* player = main_player.get_instance();
    const bool player_changed = player != built_->main_player;
    auto next = std::make_shared<locked_doors_snapshot>(*built_);
    next->main_player = player;
    bool any_unlock = false;

    const size_t n = (door_objects_.size() < next->doors.size())
        ? door_objects_.size() : next->doors.size();
    for (size_t i = 0; i < n; ++i)
    {
        const uint8_t state = read_door_state(door_objects_[i]);
        if (state == door_states_[i]) continue;
        door_states_[i] = state;
        // Locked(1) -> any real non-locked state marks the door unlocked. 0 is
        // "could not read", not a state, and must never read as unlocked.
        const bool now_unlocked = state != 0 && state != kDoorStateLocked;
        if (now_unlocked && !next->doors[i].unlocked)
        {
            next->doors[i].unlocked = true;
            any_unlock = true;
        }
    }

    if (any_unlock || player_changed)
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        built_ = next;
        snapshot_ = next;
    }
}

void LockedDoorsModule::draw_menu_extra() {
    std::shared_ptr<const locked_doors_snapshot> snapshot;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        snapshot = snapshot_;
    }
    const locked_doors_snapshot& snap = *snapshot;
    const bool ready = game_state::is_in_raid && snap.main_player != nullptr;
    ImGui::TextColored(menu::palette::muted, "%s", i18n::tr("tp_current_map").c_str());
    ImGui::TextColored(menu::palette::accent2, "%s", ready && !snap.location_id.empty() ? snap.location_id.c_str() : i18n::tr("tp_enter_raid_to_select_map").c_str());
    ImGui::Dummy(ImVec2(0, 6.f * menu::get_scale_factor()));

    // Clamping moved here from gameworld_update(), which raced it against this
    // thread's writes to selected_.
    if (selected_ < 0 || static_cast<size_t>(selected_) >= snap.doors.size())
        selected_ = snap.doors.empty() ? -1 : 0;

    if (snap.doors.empty())
    {
        ImGui::TextColored(menu::palette::muted, "%s",
            ready ? i18n::tr("tp_locked_doors_none_found").c_str()
                  : i18n::tr("tp_locked_doors_appear").c_str());
        return;
    }

    ImGui::TextColored(menu::palette::muted, "%s", i18n::tr("tp_locked_door").c_str());
    const entry& selected_door = snap.doors[static_cast<size_t>(selected_)];
    const std::string selected_label = selected_door.unlocked
        ? selected_door.name + i18n::tr("tp_unlocked_suffix") : selected_door.name;
    if (ImGui::BeginCombo("##locked_door", selected_label.c_str()))
    {
        for (size_t i = 0; i < snap.doors.size(); ++i)
        {
            const std::string label = snap.doors[i].unlocked
                ? snap.doors[i].name + i18n::tr("tp_unlocked_suffix") : snap.doors[i].name;
            if (ImGui::Selectable(label.c_str(), selected_ == static_cast<int>(i)))
                selected_ = static_cast<int>(i);
        }
        ImGui::EndCombo();
    }
    if (ImGui::Button(i18n::tr("tp_teleport_locked_door").c_str(), ImVec2(-1.f, 0.f)) && ready)
        teleport(snap.doors[static_cast<size_t>(selected_)].position, snap);
}

void LockedDoorsModule::clear() {
    // selected_ is NOT touched here: it belongs to the render thread, and this
    // runs on the game thread. The render thread clamps it into range anyway.
    cached_world_epoch_ = 0;
    door_state_ms_ = 0;
    built_.reset();
    door_objects_.clear();
    door_states_.clear();
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        snapshot_ = std::make_shared<const locked_doors_snapshot>();
    }
}

void LockedDoorsModule::scan_locked_doors(std::vector<entry>& out) {
    out.clear();
    door_objects_.clear();
    door_states_.clear();

    // One scan, one definition of "which doors are locked behind which key".
    // This is the same core the ESP's keypad overlay reads, so the overlay and
    // this card cannot name the same door differently.
    const std::vector<locked_doors::door> doors = locked_doors::scan_doors();

    // The label is the KEY's own name: what the game calls the thing that opens
    // the door. Two doors can want the same key, and then the labels are
    // identical and the list cannot be picked from -- so the door's own name is
    // appended to break the tie. The key stays the label; the door only
    // disambiguates.
    std::unordered_map<std::string, int> label_counts;
    std::vector<std::string> labels;
    labels.reserve(doors.size());
    for (const locked_doors::door& d : doors)
    {
        const std::string label = locked_doors::label_for(d.requirements);
        labels.push_back(label);
        if (!label.empty())
            label_counts[label]++;
    }

    // How many entries already carry each name. Two doors can want the same
    // key AND carry the same GameObject name -- the game's door names repeat
    // across a map -- and then the tie-break below did not break the tie, so
    // the last ones are numbered. Every entry in the list names a DIFFERENT
    // door, or the player cannot tell which one they are about to walk into.
    std::unordered_map<std::string, int> used;

    out.reserve(doors.size());
    for (size_t i = 0; i < doors.size(); ++i)
    {
        const std::string& label = labels[i];
        if (label.empty())
            continue;
        const uint8_t state = read_door_state(doors[i].object);
        entry e;
        e.name = label;
        if (label_counts[label] > 1)
        {
            Il2CppObject* go = unity::component_get_game_object(doors[i].object);
            const std::string door_name = go ? unity::get_name(go) : std::string{};
            if (!door_name.empty())
                e.name += " - " + door_name;
        }
        const int nth = ++used[e.name];
        e.name = locked_doors::unique_name(e.name, nth);
        e.position = doors[i].position;
        // A door already off Locked(1) at the once-per-gameworld scan is unlocked now;
        // the change-detection pass below only flips doors that unlock afterwards.
        e.unlocked = state != 0 && state != kDoorStateLocked;
        out.push_back(std::move(e));
        door_objects_.push_back(doors[i].object);
        door_states_.push_back(state);
    }
}

void LockedDoorsModule::teleport(unity::vector3 destination, const locked_doors_snapshot& snapshot) const {
    if (!eft_api::is_il2cpp_object_likely_valid(snapshot.main_player)) return;
    Il2CppObject* go = unity::component_get_game_object(snapshot.main_player);
    Il2CppObject* transform = go ? unity::gameobject_get_transform(go) : nullptr;
    if (!transform) return;
    destination.y += 0.25f;
    if (!std::isfinite(destination.x) || !std::isfinite(destination.y) || !std::isfinite(destination.z))
    {
        logger::warn("Locked Doors: refusing non-finite destination");
        return;
    }
    unity::transform_set_pos(transform, destination);
}
