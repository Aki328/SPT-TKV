#include "common.h"
#include "WorldModule.h"
// The bot goal-clear / neutral-ally helpers now live on AiLimitModule; the
// bot-teleport path below reuses them so the shared BotOwner / BotMemory links
// are resolved once.
#include "AiLimitModule.h"

// throw_item_in_world, the one wrapper around GameWorld.ThrowItem this project has.
// Included rather than re-declared: the container pass needs the exact same call the
// item-spawn path already proves works, and a second copy of a 9-argument IL2CPP
// signature is how the two drift.
#include "ItemModule.h"
// Freeze a teleported LootItem in place so it stays on the teleporter's ring at
// the chosen height instead of falling -- see loot_physics.h.
#include "../loot_physics.h"
#include "../game_structs.h"   // verified 48982 backing-field offsets (pure; no runtime deps)
#include "../eft_camera.h"
#include "../honeypot_spawns.h"

namespace {

	using set_active_fn = void (*)(Il2CppObject*, bool, const MethodInfo*);

	// The WorldModule singleton, set in the constructor and used by the world-reset
	// thunk below. A raw function pointer in game_state's world_reset registry cannot
	// capture `this`, so the thunk reaches the instance through this file-local slot.
	WorldModule* g_world_module_instance = nullptr;

	static bool loot_shell_is_registered(Il2CppObject* game_world, Il2CppObject* loot_obj,
		Il2CppObject* item_obj, bool& readable) {
		readable = false;
		Il2CppObjectInstance world(game_world);
		Il2CppObjectInstance hydra(world.get_field<Il2CppObject*>("LootItems"));
		Il2CppObject* iteration = hydra.get_field<Il2CppObject*>("_iteration");
		if (!eft_api::is_il2cpp_object_likely_valid(iteration)) return false;
		const MethodInfo* mi = nullptr;
		const auto contains = il2utils::get_method<bool (*)(Il2CppObject*, Il2CppObject*,
			const MethodInfo*)>(iteration->klass, "Contains", 1, false, false, &mi);
		if (!contains || !mi) return false;
		const bool registered = contains(iteration, loot_obj, mi);
		readable = true;
		if (!registered) return false;
		if (!eft_api::is_il2cpp_object_likely_valid(loot_obj)) { readable = false; return false; }
		return Il2CppObjectInstance(loot_obj).get_field<Il2CppObject*>("_item") == item_obj;
	}

	static set_active_fn resolve_set_active(const MethodInfo** mi) {
		Il2CppImage* image = il2utils::resolve_image("UnityEngine.CoreModule.dll");
		const Il2CppClass* klass = il2utils::resolve_class(image, "UnityEngine", "GameObject");
		return il2utils::get_method<set_active_fn>(klass, "SetActive", 1, false, false, mi);
	}

	static void reap_merged_shell_call(Il2CppObject* game_world, Il2CppObject* loot_obj,
		Il2CppObject* item_obj, Il2CppObject* game_object, Il2CppObject* protected_go,
		reap_outcome& outcome) {
		bool readable = false;
		const bool registered = loot_shell_is_registered(game_world, loot_obj, item_obj, readable);
		if (!readable) { outcome = reap_outcome::unreadable; return; }
		if (!registered) { outcome = reap_outcome::destroyed; return; }
		if (!game_object) { outcome = reap_outcome::no_game_object; return; }
		if (protected_go && game_object == protected_go) {
			outcome = reap_outcome::guarded;
			return;
		}
		using destroy_fn = void (*)(Il2CppObject*, Il2CppObject*, const MethodInfo*);
		const MethodInfo* mi = nullptr;
		const destroy_fn destroy = il2utils::get_method<destroy_fn>(game_world->klass,
			"DestroyLoot", 1, false, false, &mi);
		// The other one-argument DestroyLoot overload takes a string, not a LootItem.
		if (destroy && mi && mi->parameters && mi->parameters[0]->type == IL2CPP_TYPE_CLASS) {
			destroy(game_world, loot_obj, mi);
			outcome = reap_outcome::destroyed;
			return;
		}
		const MethodInfo* active_mi = nullptr;
		const set_active_fn set_active = resolve_set_active(&active_mi);
		if (set_active && active_mi) {
			set_active(game_object, false, active_mi);
			outcome = reap_outcome::hidden;
		} else outcome = reap_outcome::resolver_missed;
	}

	inline bool guarded_set_active(Il2CppObject* go, set_active_fn set_active,
		const MethodInfo* mi) {
		if (!go || !set_active || !mi) return false;
		__try {
			set_active(go, false, mi);
			return true;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return false;
		}
	}

	static void reap_merged_shell(Il2CppObject* game_world, Il2CppObject* loot_obj,
		Il2CppObject* item_obj, Il2CppObject* game_object, Il2CppObject* protected_go,
		reap_outcome& outcome) {
		outcome = reap_outcome::faulted;
		__try {
			reap_merged_shell_call(game_world, loot_obj, item_obj, game_object, protected_go, outcome);
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			__try {
				bool readable = false;
				const bool registered = loot_shell_is_registered(game_world, loot_obj, item_obj, readable);
				if (!readable) {
					outcome = reap_outcome::fallback_unreadable;
				} else if (!registered) {
					outcome = reap_outcome::destroyed;
				} else if (!game_object) {
					outcome = reap_outcome::fallback_no_game_object;
				} else if (protected_go && game_object == protected_go) {
					outcome = reap_outcome::guarded;
				} else {
					const MethodInfo* mi = nullptr;
					const set_active_fn set_active = resolve_set_active(&mi);
					if (!set_active || !mi) outcome = reap_outcome::fallback_unresolved;
					else outcome = guarded_set_active(game_object, set_active, mi)
						? reap_outcome::hidden : reap_outcome::fallback_setactive_faulted;
				}
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				outcome = reap_outcome::fallback_go_faulted;
			}
		}
	}

	// unity::component_get_game_object is NOT safe to call on an arbitrary pointer.
// It resolves a managed method once and then calls it with a null check and
// nothing else -- no liveness test, no SEH guard -- so a component the game has
// already torn down gets a managed `get_gameObject` call on freed memory.
//
// That is not hypothetical. 2026-10-18 16:46:44, filter 3 (by-name), game thread,
// INSIDE the container pass and before its summary line printed:
//
//   ACCESS_VIOLATION READ of 0xFFFFFFFFFFFFFFFF
//   faulting rva=<outside this module>
//
// i.e. a managed getter reading -1 from a dead receiver. Two unguarded managed
// calls introduced in the previous commit sat in that path: one per walked
// container, and unity::get_name on a reap-failure shell -- which was DIAGNOSTIC
// TEXT. A diagnostic is never worth a process, so the name call is gone and the
// remaining call is guarded here.
	inline Il2CppObject* safe_component_game_object(Il2CppObject* component, bool& resolved) {
		resolved = false;
		if (!eft_api::is_il2cpp_object_likely_valid(component)) return nullptr;
		__try {
			Il2CppObject* go = unity::component_get_game_object(component);
			resolved = true;
			return go;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return nullptr;
		}
	}

	// Is this LootItem sitting on a known rigged spawn? The table and the
	// evidence are in module/honeypot_spawns.h.
	//
	// THIS READS A TRANSFORM, so every caller asks is_candidate(template_id)
	// first. The preview walks every loot object on every world update; without
	// that pre-filter this would add three managed calls per item to the hottest
	// loop in the card, to answer a question that is "no" for all but one
	// template in the game.
	//
	// Guarded like move_to_ring rather than calling unity::component_world_position:
	// the batch runs across frames, so a LootItem validated when it was collected
	// can have been picked up or destroyed since. A diagnostic is never worth a
	// process. No destructible object here -- C2712 forbids __try in a function
	// that needs unwinding.
	inline bool loot_is_rigged_spawn(Il2CppObject* loot_obj) {
		if (!loot_obj) return false;
		bool resolved = false;
		Il2CppObject* go = safe_component_game_object(loot_obj, resolved);
		if (!go) return false;
		Il2CppObject* tr = nullptr;
		__try {
			tr = unity::gameobject_get_transform(go);
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return false;
		}
		if (!tr) return false;
		unity::vector3 pos{};
		__try {
			pos = unity::transform_get_pos(tr);
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return false;
		}
		return honeypot_spawns::at(pos.x, pos.y, pos.z);
	}

	std::string format_container_report(const container_loot_stats& st) {
		std::string s = std::to_string(st.thrown) + " moved / " + std::to_string(st.matched)
			+ " matched / " + std::to_string(st.walked) + " of " + std::to_string(st.found)
			+ " boxes, " + std::to_string(st.elapsed_ms) + " ms";
		const auto add = [&s](const char* label, const int n) {
			if (n > 0) s += ", " + std::to_string(n) + " " + label;
			};
		// Where the walk dropped containers, so "is the pull checking liveness" is
		// answered by the report rather than by a comment in the code.
		add("dropped-not-strict", st.rejected_not_strict);
		add("dropped-not-alive", st.rejected_not_alive);
		add("dropped-unrolled", st.rejected_unrolled);
		add("detach-refused", st.detach_refused);
		add("detach-faulted", st.detach_faulted);
		add("no-template", st.no_template);
		add("throw-refused", st.throw_refused);
		add("throw-faulted", st.throw_faulted);
		// Merge first, so it reads as "stacks were folded". Both are omitted when zero:
		// a raid with nothing stackable in its crates should not grow a report line
		// telling it so.
		add("stacks-merged", st.merged);
		add("stacks-absorbed", st.merge_absorbed);
		// AND THE IDS THAT WENT IN, so a ghost can be named rather than
		// described. A sample, not a dump: a crate of currency absorbs hundreds.
		if (st.absorbed_ids[0] != 0)
			s += ", absorbed-ids [" + std::string(st.absorbed_ids) + "]";
		add("nonstackable-individually", st.nonstackable_individually);
		// Items that were refused by the world and PUT BACK. A non-zero count here
		// is a pass that did the right thing about a refusal; a refusal that could
		// NOT be undone is an orphan, and it says so in the warning.
		add("put-back", st.reattached);
		// What the budget check in the absorb loop COST, stated rather than hidden.
		// "groups-cut" is how many stack groups were abandoned part-way; "extras-left"
		// is how many stacks in them never got folded. Both zero on every press that
		// finished inside the budget, so a normal raid gains nothing here.
		if (st.merge_groups_cut > 0)
			s += ", groups-cut " + std::to_string(st.merge_groups_cut)
				+ " extras-left " + std::to_string(st.merge_cut_pending_extras);
		// CORPSES, printed whenever the walk ran, including at zero.
		//
		// `seen` counts corpse items as well as crate items, so a press reporting "1213
		// boxes" and then "moved 30" left the reader unable to tell whether the crates
		// held all thirty or a body did. These three say which.
		//
		// Printed at zero on purpose: "0 corpses" and "the corpse walk did not run" must
		// not look alike, which is the same silence that hid the QuestItemsList
		// comparison line for a whole raid on 2026-10-19.
		if (st.corpses_seen > 0 || st.corpse_items_seen > 0)
		{
			s += ", corpses " + std::to_string(st.corpses_seen)
				+ " items " + std::to_string(st.corpse_items_seen);
			if (st.corpses_no_inventory > 0)
				s += " no-inventory " + std::to_string(st.corpses_no_inventory);
		}
		// NO SHELLS-UNREAPED CLAUSE, and its absence is the fix.
		//
		// This report used to say "SHELLS-UNREAPED N [fb-go-faulted=N]", and it was
		// wrong every single time: the container path was reaping an EFT.Item, which
		// has no base class and therefore no GameObject, so the call read a
		// Nullable<int> as a pointer and faulted. There was never a shell to reap --
		// a grid item has no world representation, and removing it from the grid IS
		// the whole job.
		//
		// The reap now happens where the receiver IS a Component: the LOOSE path
		// reaps the merged-away LootItem. Its counters are reported on the loose
		// summary line, where the merge that produced them happened.
		if (st.capped) s += ", CAPPED";
		if (st.timed_out) s += ", BUDGET";
		return s;
	}

	// Ring geometry shared by the press-frame entry and the batched merge/place
	// step. One definition, so the per-ring capacity math cannot drift between the
	// frame that starts the rings and the frames that continue them.
	constexpr float k_loot_ring_spacing = 0.7f; // gap between items
	constexpr float k_loot_ring_pi = 3.14159265f;
	// Vertical lift added per stacked same-template item. See move_to_ring: the
	// first item of a run takes the next ring slot, each later one reuses that
	// slot's X/Z at +0.1f per item instead of the next spiral position.
	constexpr float k_loot_stack_step = 0.1f;

} // namespace

// THE RING CURSOR, as one value with its own methods.
//
// It was four loose members and three places that re-established the same
// invariant between them (in_ring < per_ring, and per_ring derived from the
// radius). One cursor makes the invariant local: it cannot be half-updated
// without the compiler seeing it.
//
// OUTSIDE the unnamed namespace above, because a member of a nested class
// may not be defined inside one (C2888). The ring constants it uses are
// file-scope and visible here.
int WorldModule::ring_cursor::items_per_ring(const float spacing) const {
	// A MINIMUM of 8, because a ring of fewer than 8 items looks like a
	// line, and the old code clamped it the same way in all three places.
	return (std::max)(8,
		static_cast<int>(2.f * k_loot_ring_pi * radius / spacing));
}

void WorldModule::ring_cursor::reset(const unity::vector3& at,
	const float ring_radius, const float spacing) {
	center = at;
	radius = ring_radius;
	in_ring = 0;
	per_ring = items_per_ring(spacing);
}

unity::vector3 WorldModule::ring_cursor::next_position(const float height_offset) {
	// A new ring when the current one is full. The radius grows by the
	// spacing, so the rings are adjacent, and the capacity is recomputed
	// because the circumference grew.
	if (in_ring >= per_ring) {
		radius += k_loot_ring_spacing;
		in_ring = 0;
		per_ring = items_per_ring(k_loot_ring_spacing);
	}
	const float angle = 2.f * k_loot_ring_pi
		* static_cast<float>(in_ring) / static_cast<float>(per_ring);
	++in_ring;
	last = {
		center.x + cosf(angle) * radius,
		center.y + height_offset,
		center.z + sinf(angle) * radius };
	return last;
}

WorldModule::WorldModule() : Module("World", BotSpawner, "bot_spawner_mod"),
section_spawn_(conf(new MenuSectionValue("spawn_bots_sec"))),
spawn_bot_type(conf(new SelectValue(0, spawn_bot_labels_.data(), spawn_bot_type_count_,
	"spawn_bot_type_sel", /*translate_options=*/false))),
	spawn_bot_count(conf(new IntSliderEditableValue(1, 1, 8, "spawn_bot_count_itm"))), spawn_bot_difficulty(conf(new SelectValue(1, { "Easy", "Normal", "Hard", "Impossible" }, "spawn_bot_diff_sel", /*translate_options=*/false))), spawn_bot(conf(new ActionRowValue([&] {
	spawn_bot_impl();
		},
		"spawn_bot_btn"))),
	show_game_delayed(conf(new CheckboxValue(false, "show_game_delayed_cb"))), spawn_queue_info_(conf(new InfoDrawValue([this] {
	draw_spawn_queue_info();
		},
		"spawn_queue_info"))),
	loot_circle_radius(conf(new FloatSliderEditableValue(2.5f, 1.f, 10.f, "loot_circle_radius_itm"))), loot_height_offset(conf(new FloatSliderEditableValue(0.5f, -2.f, 5.f, "loot_height_offset_itm"))), loot_to_me(conf(new CountedActionRowValue([&] {
		loot_to_me_impl();
		},
		"loot_to_me_btn", [this] {
			return get_loot_teleport_preview_count(0);
		}))),
	loot_tp_from_containers(conf(new CheckboxValue(false, "ltp_from_containers_cb"))),
	loot_tp_container_cap(conf(new IntSliderEditableValue(150, 10, 1000, "ltp_container_cap_itm"))),
	section_bot_tp_(conf(new MenuSectionValue("bot_tp_sec"))), kill_all(conf(new ActionRowValue([&] {
	kill_all_impl();
		},
		"kill_all_btn"))),
	tp_all(conf(new CountedActionRowValue([&] {
	tp_all_impl();
		},
		"tp_all_btn", [this] {
			return get_teleportable_bot_count();
		}))),
	tp_one_mode(conf(new SelectValue(1, {
											"tp_one_closest_sel",
											"tp_one_crosshair_sel",
		},
		"tp_one_mode_sel"))),
		tp_one(conf(new ActionRowValue([&] {
	tp_one_impl();
			},
			"tp_one_btn"))),
	tp_scav(conf(new CheckboxValue(false, "tp_scav_cb"))), tp_boss(conf(new CheckboxValue(false, "tp_boss_cb"))), tp_guard(conf(new CheckboxValue(false, "tp_guard_cb"))), tp_cultist(conf(new CheckboxValue(false, "tp_cultist_cb"))), tp_raider(conf(new CheckboxValue(false, "tp_raider_cb"))), tp_rogue(conf(new CheckboxValue(false, "tp_rogue_cb"))), tp_defector(conf(new CheckboxValue(false, "tp_defector_cb"))), tp_black_division(conf(new CheckboxValue(false, "tp_black_division_cb"))),
	tp_pmc(conf(new CheckboxValue(false, "tp_pmc_cb"))),
	tp_infected(conf(new CheckboxValue(false, "tp_infected_cb"))) {
	g_world_module_instance = this;
	cached_spawner_.set_resolver(&WorldModule::resolve_cached_spawner);
	// show_game_delayed and spawn_bot_difficulty are back on this card. They
	// were hidden with no card of their own to go to, which left two live
	// settings -- the spawn queue really does read the first
	// (WorldModule.cpp:2086) and the bot difficulty the second (:2103) -- that
	// no user could change.
}

void WorldModule::world_reset_thunk() noexcept {
	if (g_world_module_instance)
		g_world_module_instance->reset_loot_raid_state();
}

void WorldModule::init() {
	// The raid-scoped loot-teleporter state is reset on the world_reset registry so it
	// fires uniformly at every world boundary (raid start, raid end, transit) instead of
	// relying on the !is_in_raid switch-gate and the gameworld_update epoch pull alone.
	// The existing pull (last_world_epoch_ != game_world_identity()) stays as a safety net.
	game_state::register_world_reset(&WorldModule::world_reset_thunk,
		"WorldModule::reset_loot_raid_state");
	// The spawned quest-item set is a raid-scoped global cleared with the same boundary.
	// It is registered separately so the set's own reset has one owner, decoupled from the
	// loot-teleporter body that happens to clear it today.
	game_state::register_world_reset(&eft_api::reset_spawned_quest_item_ids,
		"eft_api::reset_spawned_quest_item_ids");
}

void WorldModule::application_update() {
	TA_ZONE_N("world::application_update");
	// THE HANDBOOK PROBE, and THIS is the driver.
	//
	// The probe used to be driven by PrepareGameJob and by the in-raid
	// gameworld_update. The in-raid one never runs at the MAIN MENU, and the
	// PrepareGameJob one runs too early -- the game builds the handbook from
	// SERVER data and the object is not there yet -- so the ten-second floor
	// that hid the early failure also swallowed the whole window. On 2026-10-21
	// the job ran 11:38:56 to 11:39:05 and the floor expired at 11:39:06, so
	// every one of its frames was refused and the probe never made a single
	// attempt: there is no log line for it at all, which is what made it look
	// like the probe worked.
	//
	// The driver is THIS tick, because it runs in the menu, in the hideout and
	// in a raid. The guard is the JOB'S COMPLETION, which the PrepareGameJob
	// hook records -- the scene is built by then, which is the frame the
	// unguarded version faulted on.
	//
	// The probe returns on its first line once it has what it came for, so the
	// cost here is one call per frame.
	// THE HANDBOOK PROBE, and the gate is the handbook's own state, not a timer.
	//
	// The hideout has to be OPEN -- the game fetches the handbook from SERVER data
	// when the session starts, and by the time the hideout is open the fetch has
	// finished. The probe's own "IS IT BUILT?" check (Handbook.Items non-null) is
	// the real gate and retries on its own cadence until the handbook arrives, so
	// no wall-clock timer is needed here (see eft_api::probe_handbook).
	//
	// The application was cached at PrepareGameJob, so the probe gets it for free
	// and never does the scene-wide FindObjectsOfType (8.4 ms average, 135 ms PEAK
	// -- the peak is the hitch a player feels).
	//
	// The driver is THIS tick, because it runs in the menu, in the hideout and
	// in a raid. The probe returns on its first line once it has what it came
	// for, so the cost here is one call per frame.
	if (game_state::hideout_open) {
		eft_api::probe_handbook(game_state::handbook_app_hint, "app_update");
		// And the reveal applies ITSELF, because the switch and the handbook are
		// two independent events and either can land first. It needs no profile
		// of its own: the handbook carries the one it was last updated with.
		eft_api::apply_handbook_reveal_if_wanted(nullptr);
	}
	// THE RAID-END EDGE, and the only place the loot batch is reset.
	//
	// The reset used to live in gameworld_update's `if (!game_state::is_in_raid)`
	// branch, and THAT BRANCH CANNOT RUN. gameworld_update is dispatched from
	// common_hooks.cpp:489-491, and that dispatch sits AFTER the gate at
	// common_hooks.cpp:455 -- "// no modules outside of raid". ChamsModule.cpp:63-65
	// says so in as many words: "hk_game_world_update gates every module's
	// gameworld_update on game_state::is_in_raid, so the instant a raid ends --
	// death, exfil, disconnect -- nothing in gameworld_update runs again to
	// notice".
	//
	// So a batch in flight when the raid ended kept loot_batch_phase_ != idle and
	// kept loot_batch_items_ full of the OLD raid's LootItem*. The next raid's
	// first gameworld_update hit
	//
	//     if (loot_batch_phase_ != loot_batch_phase::idle)
	//         run_loot_batch_step(game_world_instance, main_player);
	//
	// and ran the merge/place against the previous raid's freed objects with the
	// NEW raid's game_world_instance. Il2CppObjectInstance carrier_instance(
	// loot_batch_items_[group_start].loot) reads loot_obj->klass off freed memory
	// and get_field("_item") then walks that garbage class, with no __try on
	// either -- and is_il2cpp_object_likely_valid is documented at
	// eft_api.h:5428-5431 as returning "a stale-but-mapped object rather than a
	// fault", so the read is not caught.
	//
	// The stale batch also reached finish, so the NEW raid's containers got
	// teleported with the OLD raid's loot_batch_filter_, unprompted. And
	// the pending press was not cleared either, so a press
	// that landed mid-batch fired at the start of the following raid.
	//
	// application_update IS THE RIGHT HOOK, and the check that it is the right one
	// is the reason the old one was wrong: it is dispatched from
	// hk_tarkov_application_update (common_hooks.cpp:418-420), which is NOT gated
	// on is_in_raid, and game_state::set_in_raid(false) is called a few lines
	// above that dispatch when the raid ends. So this runs at the boundary the
	// old code could not reach.
	//
	// NOT clear_runtime_cache(). That is called from ConfigModule::clear_all_caches
	// -- a manual cache clear and a config load -- and WorldModule does not
	// override it at all, so it is not a raid-end edge either. The handoff named
	// it as the natural candidate; reading the call site says otherwise, and
	// "the fix has to hook a path that actually runs at the raid boundary" is the
	// whole point.
	// The raid-boundary reset.
	//
	// THE HANDBOOK PROBE IS NOT HERE, and putting it back was wrong.
	//
	// It was here once, because the 18:37 reading found the handbook in the MENU
	// after 16 attempts, and the 20:19 PrepareGameJob attempt found nothing -- which
	// looked like "the menu is where the handbook lives, so drive it from the menu".
	//
	// The 20:23:41 reading settled it, and against that reading:
	//
	//   handbook probe: FOUND via RagFair._handbook (app found in the scene) --
	//   categories 90 items 5220 ... | after 3 attempt(s)
	//
	// "app found in the scene" is the NO-HINT path -- and in that build the only
	// no-hint driver was gameworld_update, because 6ac8b8ea7 had removed this one.
	// The success was the IN-RAID retry, four minutes after PrepareGameJob failed
	// and about two minutes after the raid went live.
	//
	// So the menu driver was never needed, and the restoration was justified by a
	// reading from a build that did not contain it. The drivers are the two that
	// are real: PrepareGameJob (earliest, and free -- it hands the probe the
	// application so there is no scene search) and gameworld_update (in a raid,
	// where the scene is built and the session is settled).
	if (game_state::is_in_raid) return;

	// The phase check first, so a menu frame with nothing pending costs one
	// comparison. Everything below is a reset of a value that is only meaningful
	// during a raid, so doing it in the menu is harmless.
	if (loot_batch_phase_ == loot_batch_phase::idle
		&& !loot_request_.pending)
		return;

	reset_loot_raid_state();
}

void WorldModule::reset_loot_raid_state() {
	loot_batch_phase_ = loot_batch_phase::idle;
	loot_batch_items_.clear();
	loot_batch_merged_away_.clear();
	loot_batch_cursor_ = 0;
	loot_batch_group_cursor_ = 0;
	loot_batch_carrier_cursor_ = 0;
	loot_batch_moved_ = 0;
	loot_batch_merged_ = 0;
	loot_batch_merge_refused_ = 0;
	loot_batch_merge_skipped_ = 0;
	loot_batch_folded_ = 0;
	loot_batch_fold_refused_ = 0;
	loot_batch_skipped_merged_ = 0;
	loot_batch_skipped_dead_ = 0;
	loot_batch_skipped_nogo_ = 0;
	loot_batch_skipped_notransform_ = 0;
	loot_batch_filter_ = 0;
	loot_batch_handbook_scope_.clear();
	loot_request_.handbook_scope.clear();
	loot_tp_merged_shells_reaped_ = 0;
	loot_tp_merged_reap_failures_.fill(0);
	// The SPAWNED quest-item set is raid-scoped: it is what the game had spawned
	// when the raid ended (or when a transit swapped the world), which is a list
	// of objects that no longer exist. It has to go with the raid, or the next
	// raid's set would answer with the previous raid's items -- and the
	// membership test would say "yes, that is a quest item" about an id the
	// player carried out of the last one.
	{
		std::vector<std::string> none;
		eft_api::merge_spawned_quest_item_ids(none);
	}
	spawned_quest_ids_last_ms_ = 0;
	// A press that landed mid-batch must not fire in the next raid.
	loot_request_ = {};
	// The card's report belongs to the raid that produced it. Left in place, the
	// card showed the PREVIOUS raid's container report indefinitely -- across
	// raids, across filter changes, and after the checkbox was turned off --
	// because this flag was set once and never cleared. It is the third "has this
	// run" notion in this module, next to loot_batch_phase_ and
	// loot_tp_container_has_run_, and it is the one that outlives the raid.
	loot_tp_container_has_run_ = false;
}

void WorldModule::spawn_bot_impl() {
	if (!game_state::is_in_raid) return;
	queue_spawn_bot = true;
}

void WorldModule::loot_to_me_impl(const int filter, std::string handbook_scope) {
	if (!game_state::is_in_raid) return;
	// The dev-gate count is per press: a second press is a new press, and a count
	// carried over would make the second one report the first one's refusals.
	loot_batch_dev_refused_ = 0;
	loot_batch_dev_refused_sample_.clear();
	loot_batch_ghost_refused_ = 0;
	loot_batch_honeypot_refused_ = 0;
	loot_request_.filter = filter;
	loot_request_.handbook_scope = std::move(handbook_scope);
	loot_request_.pending = true;
}

void WorldModule::set_loot_teleport_filter_matcher(
	std::function<bool(int, const std::string&, const std::string&, bool, Il2CppObject*)> matcher) {
	loot_teleport_filter_matcher_ = std::move(matcher);
}

[[nodiscard]] int WorldModule::get_loot_teleport_preview_count(const int filter) const {
	if (filter < 0 || filter >= static_cast<int>(loot_teleport_preview_counts_.size()))
		return 0;
	// Only ever a COMPLETE snapshot -- see the mutex's comment in the header.
	std::lock_guard<std::mutex> lock(loot_teleport_preview_mutex_);
	return loot_teleport_preview_counts_[filter];
}

[[nodiscard]] int WorldModule::get_teleportable_bot_count() const {
	// Outside a raid there is no AllAlivePlayersList to count, and the last
	// raid's number would otherwise sit on the card as if it still meant
	// something. Zero is the truthful answer there: Teleport All moves nobody.
	return game_state::is_in_raid ? teleportable_bot_count_ : 0;
}

[[nodiscard]] std::string WorldModule::get_loot_tp_container_report() const {
	// Formatted HERE, on the render thread, rather than cached as a string by the pass
	// on the game thread -- see container_loot_stats in WorldModule.h for why a string
	// crossing that boundary is a freed-pointer read rather than a stale number.
	if (!loot_tp_container_has_run_) return "Not run yet";
	return format_container_report(loot_tp_container_stats_);
}

void WorldModule::refresh_loot_teleport_preview(Il2CppObjectInstance game_world_instance,
	Il2CppObjectInstance main_player) {
	// Zoned 2026-10-12. Called from gameworld_update on every world update, and
	// called BEFORE the gate on the next line -- so the gate is inside the zone,
	// which is the point. A zone placed after the early return would read cheap
	// forever and prove nothing.
	//
	// The comment below says this used to cost a full-map pass plus an uncached
	// string allocation per item, and was throttled for that reason. Whether the
	// throttle is actually holding is a measurement, not an assertion, and this is
	// the zone that makes it one.
	TA_ZONE_N("world::loot_teleport_preview");
	// This only feeds a UI counter ("All loot: N / Quest item loot: N / ...")
	// that's invisible whenever the addon's own menu is closed — but it used to
	// run unconditionally every 500ms regardless: a full loot-list scan (the same
	// full-map pass EspModule's loot ESP does) plus a full QuestItemsList scan,
	// several IL2CPP calls and an uncached string allocation per item. Skipping it
	// while nobody can see the result removes that cost for the vast majority of
	// actual raid time (menu closed), independent of any ESP toggle.
	if (!menu::is_active()) return;

	const ULONGLONG now = GetTickCount64();
	if (now - loot_teleport_preview_refresh_ms_ < 500)
		return;
	loot_teleport_preview_refresh_ms_ = now;
	// Counted LOCALLY and published under the mutex as one array copy -- never
	// filled and re-counted in the member, which is what let the render thread
	// read zeros or a half-counted mix mid-refresh.
	std::array<int, 8> counts{};

	auto publish = [&]() {
		std::lock_guard<std::mutex> lock(loot_teleport_preview_mutex_);
		loot_teleport_preview_counts_ = counts;
	};

	// Shared event-driven store (OnLootSpawn dirty edge + 5 s heal), not a
	// direct GameWorld list read on this counter's own 500 ms clock. A world
	// with no built loot list heals to an empty view and counts zero loose
	// items; the QuestItemsList pass below is independent of it.
	eft_api::loot_items::maybe_heal(game_world_instance.get_instance(), now);

	const auto count_match = [&](Il2CppObject* loot_obj, const bool force_quest = false) {
		if (!loot_obj) return;
		if (!loot_teleport_filter_matcher_) return;

		Il2CppObjectInstance loot_instance(loot_obj);
		Il2CppObject* item_obj = loot_instance.get_field<Il2CppObject*>("_item");
		const std::string template_id = item_obj
			? eft_api::try_get_item_template_id(item_obj)
			: std::string{};
		// THE DEV GATE, ON THE "All loot" COUNT TOO.
		//
		// This count is what the card promises the press will take, and the press
		// now refuses a developer template before it looks at the filter (see
		// loot_item_matches). Counting one here would promise an item the button
		// then leaves on the ground. It does NOT touch the refusal counter: the
		// counter is for the press, and this runs every world update.
		if (game_items::is_dev_item_id(template_id)) return;
		// THE GHOST GATE, mirroring loot_item_matches: an item the press
		// refuses is one the preview must not count, or the card promises
		// what the button leaves on the ground. Same predicate and same
		// reasoning -- see loot_item_matches for the empty spawned set and
		// the forbidden global quest_targets fallback.
		if (eft_api::is_unwanted_quest_item(template_id, item_obj)) return;
		// THE RIGGED-SPAWN GATE, mirroring loot_item_matches: the count is what
		// the card promises, so it must not include an item the press refuses.
		// No refusal counter here -- this runs every world update, and the
		// counter belongs to the press.
		if (honeypot_spawns::is_candidate(template_id) && loot_is_rigged_spawn(loot_obj)) return;
		++counts[0];
		const bool is_quest = force_quest || eft_api::is_quest_required_item(template_id, item_obj);
		// Filters 1..7. The combined category-or-wishlist option 2 is still a valid
		// filter number and is still counted, so any caller that has not been moved to
		// the split halves keeps working; 4 and 5 are the halves, counted separately;
		// 6 is the HANDBOOK CATEGORY axis, the game's own 90 categories; 7 is the
		// SIDEQUEST axis, the items of the one picked quest.
		//
		// The bound is the array's size, not a literal, so a new filter cannot
		// write past it -- which is the class of bug this array's size is here to
		// prevent, and the class the handoff named for the reap outcome array.
		for (int filter = 1;
			filter < static_cast<int>(counts.size()); ++filter)
		{
			if (!loot_teleport_filter_matcher_(
				filter, template_id, {}, is_quest, main_player.get_instance()))
				continue;
			++counts[filter];
		}
		};

	for (Il2CppObject* loot_obj : eft_api::loot_items::live_view())
        count_match(loot_obj);

	// QuestItemsList is not part of the normal loose-loot action, but the
	// quest-only action also moves it, so include it in that action's preview.
	auto* quest_set = game_world_instance
		.get_field<unity::hashset<Il2CppObject*>*>("QuestItemsList");
	if (!quest_set || !quest_set->m_p_slots) {
		publish();
		return;
	}
	auto* slots = quest_set->get_slots();
	for (int i = 0; i < quest_set->m_i_last_index; ++i)
	{
		if (slots[i].m_i_hash_code < 0) continue;
		Il2CppObject* loot_obj = slots[i].m_t_value;
		if (!loot_obj || !loot_teleport_filter_matcher_) continue;
		Il2CppObjectInstance loot_instance(loot_obj);
		Il2CppObject* item_obj = loot_instance.get_field<Il2CppObject*>("_item");
		const std::string template_id = item_obj
			? eft_api::try_get_item_template_id(item_obj)
			: std::string{};
		// Same gates as above, and the press reaches these through
		// loot_item_matches too, so an item counted here that either gate refuses
		// would be a promise the quest button does not keep.
		if (game_items::is_dev_item_id(template_id)) continue;
		if (eft_api::is_unwanted_quest_item(template_id, item_obj)) continue;
		if (honeypot_spawns::is_candidate(template_id) && loot_is_rigged_spawn(loot_obj)) continue;
		if (loot_teleport_filter_matcher_(
			1, template_id, {}, true, main_player.get_instance()))
		{
			++counts[1];
		}
	}
	publish();
}

void WorldModule::kill_all_impl() {
	if (!game_state::is_in_raid) return;
	queue_kill_all = true;
}

void WorldModule::tp_all_impl() {
	if (!game_state::is_in_raid) return;
	queue_tp_all = true;
}

void WorldModule::tp_one_impl() {
	if (!game_state::is_in_raid) return;
	queue_tp_one = true;
}

void WorldModule::draw_overlay(ImDrawList* draw_list) {
	(void)draw_list;
}

bool WorldModule::is_local_player(Il2CppObjectInstance& player_instance) {
	const auto is_your_player = player_instance.get_method<bool (*)(Il2CppObject*)>("get_IsYourPlayer", 0);
	if (is_your_player)
		return is_your_player(player_instance.get_instance());
	return false;
}

namespace {

	// UnityEngine.AI.NavMeshHit, 1.3.0.0.48484 (dump: m_Position 0x0, m_Normal
	// 0xC, m_Distance 0x18, m_Mask 0x1C, m_Hit 0x20). Only the position is read;
	// the tail is here so NavMesh.SamplePosition has a whole buffer to write to.
	struct unity_navmesh_hit
	{
		unity::vector3 position;
		unity::vector3 normal;
		float distance;
		int32_t mask;
		int32_t hit;
	};

	static_assert(sizeof(unity_navmesh_hit) == 0x24, "UnityEngine.AI.NavMeshHit layout");

	// bool NavMesh.SamplePosition(Vector3 sourcePosition, out NavMeshHit hit,
	//     float maxDistance, int areaMask, const MethodInfo*)
	// The Vector3 is by value in the generated native signature, which MSVC passes
	// as a pointer -- the same convention as Physics.Raycast's origin, verified
	// against the call site at CastFromPos 0x3D140FF..0x3D141BA.
	using sample_position_fn = bool (*)(unity::vector3, unity_navmesh_hit*, float, int,  // ABI-ATTR(A): Vector3 by-value in native signature — MSVC-equivalent today, fragile
		const MethodInfo*);

	// How far from the asked-for point a standable point may be. The clump points
	// are 0.9 m apart, so a larger search starts letting two bots snap onto the
	// same navmesh vertex; the game's own validity test (CastFromPos) accepts only
	// within 0.15 m of the navmesh, so anything this returns is accepted by it.
	constexpr float k_navmesh_sample_radius = 2.f;

	// SamplePosition searches k_navmesh_sample_radius in EVERY axis, and the
	// destination carries the player's own feet height. Ground six metres ahead
	// is not at the player's height: on a dirt slope or at the lip of a ledge it
	// can sit a few metres up or down, and then the search box holds no navmesh
	// even though the spot is walkable. That was the 2026-11-05 "no-ground on
	// regular terrain" report, and it refused every bot in one press because
	// they all share base_dest.y. Sweep the vertical through the aim point
	// before declaring no floor. +-6 m at six metres out covers a 45 degree
	// hillside; the horizontal search stays at 2 m throughout, so the clump
	// spacing above is not affected.
	constexpr float k_navmesh_vertical_offsets[] = { 0.f, 2.f, -2.f, 4.f, -4.f, 6.f, -6.f };

	// NavMesh.AllAreas. Deliberately not the bot's own terrain area: a player aims
	// at a floor inside a building as readily as at open terrain, and both are
	// navmesh the bot can walk on.
	constexpr int k_navmesh_all_areas = -1;

	// Just above the surface, on the same reasoning as the raycast version had:
	// feet, not centre, and the mover's own tolerance is 0.15 m so a 5 cm lift
	// cannot push the point outside it.
	constexpr float k_navmesh_lift = 0.05f;

	// Where a player object actually stands, read back from its transform. False
	// when the object has no GameObject or Transform (it despawned mid-pass).
	bool try_get_player_position(Il2CppObject* player_object, unity::vector3& out) {
		if (!player_object) return false;
		Il2CppObject* go = unity::component_get_game_object(player_object);
		Il2CppObject* tr = go ? unity::gameobject_get_transform(go) : nullptr;
		if (!tr) return false;
		out = unity::transform_get_pos(tr);
		return true;
	}

} // namespace

ground_probe WorldModule::resolve_ground_destination(const unity::vector3& dest, unity::vector3& out) {
	// Latched on SUCCESS only. A failed resolve used to latch too, so one miss
	// (an image that was not registered yet, a transient resolver failure) turned
	// every later press into a silent "no floor"; retrying costs a linear scan
	// only until the first success.
	static const MethodInfo* sample_mi = nullptr;
	if (!sample_mi)
	{
		if (const Il2CppImage* ai_image = il2utils::resolve_image("UnityEngine.AIModule.dll"))
		{
			if (const Il2CppClass* navmesh_class = il2utils::resolve_class(ai_image, "UnityEngine.AI", "NavMesh"))
			{
				il2utils::get_method<sample_position_fn>(navmesh_class, "SamplePosition", 4,
					/*log_fail=*/true, /*allow_any_argc=*/false, &sample_mi);
			}
		}
	}
	if (!sample_mi || !sample_mi->methodPointer) return ground_probe::unavailable;

	unity_navmesh_hit hit{};
	const auto sample = reinterpret_cast<sample_position_fn>(sample_mi->methodPointer);
	for (const float dy : k_navmesh_vertical_offsets)
	{
		hit = {};
		const unity::vector3 probe{ dest.x, dest.y + dy, dest.z };
		if (!sample(probe, &hit, k_navmesh_sample_radius, k_navmesh_all_areas, sample_mi))
			continue;

		// The sampled point, not the asked-for one. It can differ by up to the
		// search radius in XZ, and that difference is the fix: the point that
		// comes back is on the navmesh, so it is walkable, it is not inside
		// geometry, and the mover will not re-place the bot on its next update.
		out = { hit.position.x, hit.position.y + k_navmesh_lift, hit.position.z };
		return ground_probe::ok;
	}
	return ground_probe::no_ground;
}

bool WorldModule::try_teleport_pos_in_front(Il2CppObjectInstance& main_player, unity::vector3& out,
	unity::vector3* out_right, const float distance) {
	Il2CppObject* mp_go = unity::component_get_game_object(main_player.get_instance());
	Il2CppObject* mp_tr = mp_go ? unity::gameobject_get_transform(mp_go) : nullptr;
	if (!mp_tr) return false;

	const unity::vector3 pos = unity::transform_get_pos(mp_tr);
	Il2CppObjectInstance tr_inst(mp_tr);
	const auto get_forward = tr_inst.get_method<unity::vector3* (*)(unity::vector3*, Il2CppObject*)>("get_forward", 0);
	if (!get_forward) return false;

	unity::vector3 forward{};
	get_forward(&forward, mp_tr);
	float fx = forward.x;
	float fz = forward.z;
	float flat_len = sqrtf(fx * fx + fz * fz);
	if (flat_len < 1e-4f)
	{
		// Looking straight up/down — fall back to transform right → forward on XZ.
		const auto get_right = tr_inst.get_method<unity::vector3* (*)(unity::vector3*, Il2CppObject*)>("get_right", 0);
		if (get_right)
		{
			unity::vector3 right{};
			get_right(&right, mp_tr);
			fx = -right.z;
			fz = right.x;
			flat_len = sqrtf(fx * fx + fz * fz);
		}
		if (flat_len < 1e-4f)
		{
			fx = 0.f;
			fz = 1.f;
			flat_len = 1.f;
		}
	}
	fx /= flat_len;
	fz /= flat_len;

	// Keep feet at player height (+tiny lift to avoid floor clip), never apply pitch to Y.
	constexpr float y_lift = 0.05f;
	out = {
		pos.x + fx * distance,
		pos.y + y_lift,
		pos.z + fz * distance };
	if (out_right)
		*out_right = { fz, 0.f, -fx };
	return true;
}

bool WorldModule::try_teleport_bot_path(Il2CppObject* player_object, const unity::vector3& dest) {
	if (!player_object) return false;

	Il2CppObject* bot_owner = AiLimitModule::try_get_bot_owner_from_player(player_object);
	if (!bot_owner) return false;

	// Cancel active goal so boss brain does not path-snap back immediately.
	if (Il2CppObject* memory = AiLimitModule::try_get_bot_memory(bot_owner))
		AiLimitModule::bot_lose_vision_current_enemy(memory);

	// LoseVisionCurrentEnemy only records the loss-of-vision timestamp; it does
	// not drop GoalEnemy. An enemy still in memory is enough for the brain to
	// issue a fresh path on its next decision tick -- straight back to where the
	// bot came from. Clear both GoalTarget and GoalEnemy below.
	AiLimitModule::bot_clear_goals(bot_owner);

	static const MethodInfo* get_mover_method = nullptr;
	if (!get_mover_method)
		get_mover_method = il2utils::resolve_method(bot_owner->klass, "get_Mover", 0);
	if (!get_mover_method || !get_mover_method->methodPointer) return false;

	Il2CppObject* mover = il2utils::bind_method<Il2CppObject * (*)(Il2CppObject*)>(get_mover_method)(bot_owner);
	if (!mover) return false;

	// Stop() clears IsMoving and forwards to BotPathController.Stop, which nulls
	// the controller's _curPath -- the path itself is cancelled here, not merely
	// paused. (BotMover has no StopMove in 1.3.0.0.48484; that call was a silent
	// miss and is gone.)
	static const MethodInfo* stop_method = nullptr;
	if (!stop_method)
		stop_method = il2utils::resolve_method(mover->klass, "Stop", 0);
	if (stop_method && stop_method->methodPointer)
		il2utils::bind_method<void (*)(Il2CppObject*)>(stop_method)(mover);

	// Longer pause for bosses — brain re-issues GoToPoint quickly otherwise.
	constexpr float pause_sec = 2.5f;
	static const MethodInfo* movement_pause_2_method = nullptr;
	if (!movement_pause_2_method)
		movement_pause_2_method = il2utils::resolve_method(mover->klass, "MovementPause", 2);
	if (movement_pause_2_method && movement_pause_2_method->methodPointer)
		il2utils::bind_method<void (*)(Il2CppObject*, float, bool)>(movement_pause_2_method)(mover, pause_sec, true);
	else
	{
		static const MethodInfo* movement_pause_1_method = nullptr;
		if (!movement_pause_1_method)
			movement_pause_1_method = il2utils::resolve_method(mover->klass, "MovementPause", 1);
		if (movement_pause_1_method && movement_pause_1_method->methodPointer)
			il2utils::bind_method<void (*)(Il2CppObject*, float)>(movement_pause_1_method)(mover, pause_sec);
	}

	// The mover does not necessarily land where it is told. BotMover.Teleport
	// (0x29A4A10) hands the point to SetPosition -> CastFromPos, which links it to
	// the navmesh; when that first cast fails and the previous successful cast is
	// less than a second old (the Time.time check at 0x292E427), it retries with a
	// position derived from that previous cast, and TryFindLinkedTeleportPosition
	// may rewrite the point as well. A destination the ground raycast already
	// proved solid is what keeps the first cast succeeding, and the bool is
	// returned so the caller can report the case where it did not.
	static const MethodInfo* teleport_method = nullptr;
	if (!teleport_method)
		teleport_method = il2utils::resolve_method(mover->klass, "Teleport", 2);
	if (!teleport_method || !teleport_method->methodPointer) return false;
	return il2utils::bind_method<bool (*)(Il2CppObject*, const unity::vector3*, bool, const MethodInfo*)>(teleport_method)(mover, &dest, true, teleport_method);
}

void WorldModule::try_set_movement_transform_pos(Il2CppObject* player_object, const unity::vector3& dest) {
	if (!player_object || !player_object->klass) return;

	// get_MovementContext is a pure field return (`mov rax,[rcx+60h]; ret`,
	// PDB): read Player._movementContext directly. The only caller is
	// teleport_player_to, which resolves Player.Teleport on this same
	// receiver, so it is a Player instance (layout inherited by subclasses).
	Il2CppObject* movement_ctx = *reinterpret_cast<Il2CppObject**>(
		reinterpret_cast<uintptr_t>(player_object)
		+ game_structs::Player::movement_context);
	if (!movement_ctx) return;

	// Cache set_TransformPosition MethodInfo after first resolution.
	static const MethodInfo* set_pos_method = nullptr;
	if (!set_pos_method)
		set_pos_method = il2utils::resolve_method(movement_ctx->klass, "set_TransformPosition", 1);
	if (set_pos_method && set_pos_method->methodPointer)
		il2utils::bind_method<void (*)(Il2CppObject*, const unity::vector3*, const MethodInfo*)>(set_pos_method)(movement_ctx, &dest, set_pos_method);
}

bool WorldModule::teleport_player_to(Il2CppObject* player_object, const unity::vector3& dest) {
	if (!player_object) return false;

	// Reject a non-finite destination before any Teleport write. The far-teleport
	// bug is a read-faithful garbage coordinate (~2^63 m); this funnel is where
	// every bot teleport writes, so the guard lives here rather than per caller.
	if (!std::isfinite(dest.x) || !std::isfinite(dest.y) || !std::isfinite(dest.z))
	{
		logger::warn("TP: refusing non-finite destination");
		return false;
	}

	// Clear AI path first so the mover cannot pull the body back to the old waypoint.
	try_teleport_bot_path(player_object, dest);

	// Cache Player.Teleport MethodInfo after first resolution.
	static const MethodInfo* teleport_method = nullptr;
	if (!teleport_method)
		teleport_method = il2utils::resolve_method(player_object->klass, "Teleport", 2);
	if (teleport_method && teleport_method->methodPointer)
		il2utils::bind_method<void (*)(Il2CppObject*, const unity::vector3*, bool, const MethodInfo*)>(teleport_method)(player_object, &dest, true, teleport_method);

	// Keep MovementContext / bifacial transform in sync with the new feet position.
	try_set_movement_transform_pos(player_object, dest);

	// Re-apply BotMover.Teleport after Player.Teleport so path state matches final pose.
	const bool mover_ok = try_teleport_bot_path(player_object, dest);

	// Read back where the bot actually stands. This is the falsifier for the
	// "teleporting sometimes puts them back" report: the mover can refuse the
	// point or substitute a relinked one (see try_teleport_bot_path), and without
	// this line that would only ever show up as a bot that wandered off again.
	unity::vector3 actual{};
	if (try_get_player_position(player_object, actual))
	{
		const float dx = actual.x - dest.x;
		const float dy = actual.y - dest.y;
		const float dz = actual.z - dest.z;
		const float off = sqrtf(dx * dx + dy * dy + dz * dz);
		if (off > 1.5f)
		{
			logger::warn("TP: bot left " + std::to_string(off) + "m from the requested point"
				" (mover " + (mover_ok ? "accepted" : "REFUSED") + ", asked "
				+ std::to_string(dest.x) + "," + std::to_string(dest.y) + "," + std::to_string(dest.z)
				+ " got " + std::to_string(actual.x) + "," + std::to_string(actual.y) + ","
				+ std::to_string(actual.z) + ")");
		}
	}
	return mover_ok;
}

void WorldModule::kill_all_players(Il2CppObjectInstance& game_world_instance) {
	// The source is now the event-driven alive-players store (RegisterPlayer /
	// UnregisterPlayer hooks + a 5 s heal), not a per-frame list read.
	eft_api::alive_players::maybe_heal(game_world_instance.get_instance(), GetTickCount64());

	constexpr int damage_type_landmine = 2048;
	int killed = 0;

	eft_api::alive_players::for_each_live([&](Il2CppObject* player_object) {
		if (!player_object) return;

		Il2CppObjectInstance player_instance(player_object);
		if (is_local_player(player_instance)) return;

		// Cache get_ActiveHealthController MethodInfo after first resolution.
		static const MethodInfo* get_health_controller_method = nullptr;
		if (!get_health_controller_method)
			get_health_controller_method = il2utils::resolve_method(player_object->klass, "get_ActiveHealthController", 0);

		Il2CppObject* health_controller_obj = nullptr;
		if (get_health_controller_method && get_health_controller_method->methodPointer)
			health_controller_obj = il2utils::bind_method<Il2CppObject * (*)(Il2CppObject*)>(get_health_controller_method)(player_object);
		if (!health_controller_obj) return;

		// Cache Kill MethodInfo after first resolution.
		static const MethodInfo* kill_method = nullptr;
		if (!kill_method)
			kill_method = il2utils::resolve_method(health_controller_obj->klass, "Kill", 1);
		if (kill_method && kill_method->methodPointer)
			il2utils::bind_method<void (*)(Il2CppObject*, int)>(kill_method)(health_controller_obj, damage_type_landmine);
		killed++;
	});

	logger::info("Kill All: killed " + std::to_string(killed) + " players");
}

void WorldModule::refresh_teleportable_bot_count(Il2CppObjectInstance game_world_instance) {
	TA_ZONE_N("world::teleportable_bot_count");
	// Only the Bot Controls card shows this number, so it is only computed
	// while that card can be open -- the same gate, and the same reason, as
	// refresh_loot_teleport_preview. A closed menu keeps the last value, which
	// is the value the label was showing when it closed.
	if (!menu::is_active()) return;

	const ULONGLONG now = GetTickCount64();
	if (now - teleportable_bot_refresh_ms_ < 500)
		return;
	teleportable_bot_refresh_ms_ = now;

	teleportable_bot_count_ = 0;
	// The source is now the event-driven alive-players store (RegisterPlayer /
	// UnregisterPlayer hooks + a 5 s heal), not a per-frame list read.
	eft_api::alive_players::maybe_heal(game_world_instance.get_instance(), now);

	eft_api::alive_players::for_each_live([&](Il2CppObject* player_object) {
		if (!player_object) return;

		// The same three refusals tp_all_players applies, in the same order: a
		// local-player entry is the player themselves, the BTR is a vehicle
		// tp_role_allowed always refuses, and the role checkboxes narrow
		// everything else. Keeping them here is what makes the label a count
		// of the press rather than of the raid.
		Il2CppObjectInstance player_instance(player_object);
		if (is_local_player(player_instance)) return;
		if (!tp_role_allowed(eft_api::classify_player_kind(player_object))) return;
		++teleportable_bot_count_;
	});
}

bool WorldModule::tp_role_allowed(const eft_api::npc_kind kind) const {
	// BTR never teleports (vehicle body / shooter special-case).
	if (kind == eft_api::npc_kind::btr)
		return false;

	const bool any_filter =
		tp_scav->get_value()
		|| tp_boss->get_value()
		|| tp_guard->get_value()
		|| tp_cultist->get_value()
		|| tp_raider->get_value()
		|| tp_rogue->get_value()
		|| tp_defector->get_value()
		|| tp_black_division->get_value()
		|| tp_pmc->get_value()
		|| tp_infected->get_value();

	// No filters selected → everyone except BTR (and self, checked elsewhere).
	if (!any_filter)
		return true;

	switch (kind)
	{
	case eft_api::npc_kind::scav: return tp_scav->get_value();
	case eft_api::npc_kind::boss: return tp_boss->get_value();
	case eft_api::npc_kind::guard: return tp_guard->get_value();
	case eft_api::npc_kind::cultist: return tp_cultist->get_value();
	case eft_api::npc_kind::raider: return tp_raider->get_value();
	case eft_api::npc_kind::rogue: return tp_rogue->get_value();
	case eft_api::npc_kind::defector: return tp_defector->get_value();
	case eft_api::npc_kind::civilian: return tp_scav->get_value(); // peaceful map to scav filter
	case eft_api::npc_kind::black_division: return tp_black_division->get_value();
	case eft_api::npc_kind::pmc: return tp_pmc->get_value();
	case eft_api::npc_kind::infected: return tp_infected->get_value();
	case eft_api::npc_kind::btr: return false;
	default: return false;
	}
}

void WorldModule::tp_all_players(Il2CppObjectInstance& game_world_instance, Il2CppObjectInstance& main_player) {
	// The source is now the event-driven alive-players store (RegisterPlayer /
	// UnregisterPlayer hooks + a 5 s heal), not a per-frame list read.
	eft_api::alive_players::maybe_heal(game_world_instance.get_instance(), GetTickCount64());

	unity::vector3 base_dest;
	unity::vector3 right_h{};
	if (!try_teleport_pos_in_front(main_player, base_dest, &right_h, 6.f)) return;

	// try_teleport_pos_in_front hands back the horizontal RIGHT vector
	// ({fz, 0, -fx}); forward is that rotated back a quarter turn.
	const unity::vector3 forward_h{ -right_h.z, 0.f, right_h.x };

	// A GOLDEN-ANGLE DISC, not a line. The first version walked ±side in
	// bot_spacing steps along `right`, which put every bot on one row across the
	// corridor -- the shape the player asked to change. Incrementing the angle by
	// the golden angle and the radius by sqrt(i) is the phyllotaxis pattern: the
	// points stay evenly spread with no two neighbours sharing a ring, so the
	// group reads as a clump and the count can grow without stretching into a row.
	constexpr float k_clump_step = 0.9f;            // metres between neighbouring points
	constexpr float k_golden_angle = 2.39996323f;   // pi * (3 - sqrt(5))

	int moved = 0;
	int skipped_btr = 0;
	int skipped_filter = 0;
	int skipped_no_ground = 0;
	int probe_unavailable = 0;
	int mover_refused = 0;

	eft_api::alive_players::for_each_live([&](Il2CppObject* player_object) {
		if (!player_object) return;

		Il2CppObjectInstance player_instance(player_object);
		if (is_local_player(player_instance)) return;

		const eft_api::npc_kind kind = eft_api::classify_player_kind(player_object);
		if (kind == eft_api::npc_kind::btr)
		{
			skipped_btr++;
			return;
		}
		if (!tp_role_allowed(kind))
		{
			skipped_filter++;
			return;
		}

		const float radius = k_clump_step * sqrtf(static_cast<float>(moved));
		const float angle = k_golden_angle * static_cast<float>(moved);
		const float off_r = cosf(angle) * radius;
		const float off_f = sinf(angle) * radius;
		const unity::vector3 aim = {
			base_dest.x + right_h.x * off_r + forward_h.x * off_f,
			base_dest.y,
			base_dest.z + right_h.z * off_r + forward_h.z * off_f };

		// Every point is checked on its own: the disc can straddle a ledge, so a
		// centre that is solid says nothing about the rim. A point with nowhere
		// standable under it is skipped -- that is the whole guard against moving a
		// bot off the map -- and the next bot takes the slot rather than a further
		// one.
		unity::vector3 dest{};
		const ground_probe probe = resolve_ground_destination(aim, dest);
		if (probe != ground_probe::ok)
		{
			// Two counters, not one: a probe that never resolved is a code fault
			// and reports itself apart from a probe that ran and found nothing.
			if (probe == ground_probe::unavailable) probe_unavailable++;
			else skipped_no_ground++;
			return;
		}

		if (!teleport_player_to(player_object, dest))
			mover_refused++;
		moved++;
	});

	logger::info(
		"TP All: moved " + std::to_string(moved)
		+ " (skip filter=" + std::to_string(skipped_filter)
		+ " btr=" + std::to_string(skipped_btr)
		+ " no-ground=" + std::to_string(skipped_no_ground)
		+ " probe-unavailable=" + std::to_string(probe_unavailable)
		+ " mover-refused=" + std::to_string(mover_refused) + ")");

	if (moved == 0 && skipped_no_ground > 0)
	{
		// The coordinates are the half the 2026-11-05 report was missing: a bare
		// "no-ground" cannot be checked against the map afterwards.
		unity::vector3 feet{};
		const std::string feet_text = try_get_player_position(main_player.get_instance(), feet)
			? std::to_string(feet.x) + "," + std::to_string(feet.y) + "," + std::to_string(feet.z)
			: std::string("unreadable");
		logger::warn("TP All: every candidate refused for want of ground -- aim="
			+ std::to_string(base_dest.x) + "," + std::to_string(base_dest.y) + ","
			+ std::to_string(base_dest.z) + " feet=" + feet_text);
	}
}

void WorldModule::tp_one_player(Il2CppObjectInstance& game_world_instance, Il2CppObjectInstance& main_player) {
	// The source is now the event-driven alive-players store (RegisterPlayer /
	// UnregisterPlayer hooks + a 5 s heal), not a per-frame list read.
	eft_api::alive_players::maybe_heal(game_world_instance.get_instance(), GetTickCount64());

	unity::vector3 dest;
	if (!try_teleport_pos_in_front(main_player, dest, nullptr, 5.f)) return;

	Il2CppObject* mp_go = unity::component_get_game_object(main_player.get_instance());
	Il2CppObject* mp_tr = mp_go ? unity::gameobject_get_transform(mp_go) : nullptr;
	if (!mp_tr) return;
	const unity::vector3 my_pos = unity::transform_get_pos(mp_tr);

	const int mode = tp_one_mode->get_value(); // 0 world-closest, 1 crosshair
	Il2CppObject* cam = (mode == 1) ? unity::get_current_camera() : nullptr;
	const float screen_cx = menu::get_width() * 0.5f;
	const float screen_cy = menu::get_height() * 0.5f;

	Il2CppObject* best = nullptr;
	float best_score = 1e30f;

	eft_api::alive_players::for_each_live([&](Il2CppObject* player_object) {
		if (!player_object) return;

		Il2CppObjectInstance player_instance(player_object);
		if (is_local_player(player_instance)) return;

		const eft_api::npc_kind kind = eft_api::classify_player_kind(player_object);
		if (kind == eft_api::npc_kind::btr) return;
		if (!tp_role_allowed(kind)) return;

		Il2CppObject* go = unity::component_get_game_object(player_object);
		Il2CppObject* tr = go ? unity::gameobject_get_transform(go) : nullptr;
		if (!tr) return;
		const unity::vector3 pos = unity::transform_get_pos(tr);

		float score = 1e30f;
		if (mode == 1 && cam)
		{
			const unity::vector3 screen = eft_api::world_to_screen(cam, pos, game_state::current_zoom);
			if (!eft_api::is_visible(screen)) return;
			const float dx = screen.x - screen_cx;
			const float dy = screen.y - screen_cy;
			score = dx * dx + dy * dy;
		}
		else
		{
			const float dx = pos.x - my_pos.x;
			const float dy = pos.y - my_pos.y;
			const float dz = pos.z - my_pos.z;
			score = dx * dx + dy * dy + dz * dz;
		}

		if (score < best_score)
		{
			best_score = score;
			best = player_object;
		}
	});

	if (!best)
	{
		logger::warn("TP One: no eligible target");
		return;
	}

	// Same guard as TP All: the point in front of the player is only a candidate
	// until the navmesh confirms a bot can stand there. Nothing is moved if the
	// spot is over a void (looking off a roof, a railing, a hole) or has no
	// navmesh at all.
	unity::vector3 grounded{};
	switch (resolve_ground_destination(dest, grounded))
	{
	case ground_probe::ok:
		break;
	case ground_probe::unavailable:
		logger::warn("TP One: NavMesh.SamplePosition is not resolved this build -- target left in place");
		return;
	case ground_probe::no_ground:
		logger::warn("TP One: nowhere standable under the destination (aim="
			+ std::to_string(dest.x) + "," + std::to_string(dest.y) + ","
			+ std::to_string(dest.z) + ") -- target left in place");
		return;
	}

	if (!teleport_player_to(best, grounded))
		logger::warn("TP One: the bot's mover refused the destination");
	logger::info("TP One: teleported target to front (mode=" + std::to_string(mode) + ")");
}

namespace {

	// Wall-clock budget for ONE container pass. The item cap bounds how many items get
	// moved; this bounds how long SEARCHING for them may take, which a cap cannot do --
	// a filter that matches nothing still walks every container in the scene before it
	// knows that. The 2026-10-15 attempt had neither bound and stalled 19.9 s on a map
	// holding 733 live containers, logging nothing from inside the pass.
	constexpr ULONGLONG kContainerPassBudgetMs = 2000;

	// The CORPSE walk's own budget, and it is separate because the corpse walk now
	// runs FIRST (see teleport_container_loot): without its own ceiling a raid with
	// two hundred bodies could spend the whole container budget before the crate
	// walk started, and the crate walk is where most of the loot is.
	//
	// A quarter of the container budget, because 13 corpses cost about 3 ms
	// (measured 2026-10-19, 15:48) and 265 to 1213 crates cost 78 to 2140 ms.
	constexpr ULONGLONG kCorpsePassBudgetMs = 500;

	// The same ceiling ChamsModule::discover_containers puts on its cache
	// (ChamsModule.cpp:1005-1008): find_objects_of_type can hand back a pathological
	// count on a scene that has not finished loading.
	constexpr size_t kContainerWalkLimit = 4096;

	// One candidate: the item plus its template id, read ONCE during collection. The
	// sort below then compares strings already in memory instead of re-crossing the
	// IL2CPP boundary twice per comparison -- the anti-pattern the comment on
	// `world::loot_to_me:sort` exists to warn about, and the one the reverted container
	// pass reintroduced verbatim.
	struct container_candidate {
		std::string template_id;
		Il2CppObject* item = nullptr;
		// The GameObject of the LootableContainer this item was found in, or null.
		//
		// GONE, and the guard it existed for went with it. The field was added
		// 2026-10-18 after the 14:1x raid reported a player container left unusable:
		// the merge reaped an absorbed stack's shell with Object.Destroy, and
		// nothing on disk could show WHICH object was destroyed -- so "is the
		// teleporter removing the stack or the container?" was unanswerable.
		//
		// The answer turned out to be "neither", because the reap was handed an
		// EFT.Item, which has no base class and therefore no GameObject: the call
		// read a Nullable<int> as a pointer and faulted on every shell, and the
		// guard compared that garbage against the container's real GameObject and
		// could never fire. So the container was protected only by the reap failing,
		// which is not a protection.
		//
		// Now the container pass destroys nothing at all, so there is nothing to
		// protect and no pointer to carry -- and the guarded managed call that
		// fetched it, once per walked container (1,197 in one raid), went with it.
	};

	// GameWorld.ThrowItem under an SEH guard. Returns 1 on success, 0 when the game
	// refused, -1 when the call faulted.
	//
	// WHY GUARDED HERE AND NOT AT throw_item_in_world. The 9-argument ThrowItem this
	// reaches (GameWorld.txt:21658) has explicit managed throw sites in its own body --
	// Exception("Prefab is null") at ISIL offset 1126 and
	// Exception("Singleton<ObjectsFactory>.Instance is null") at 1143 -- plus a tail of
	// NullReferenceException throws. ItemModule hands it
	// items the item factory just built; this path hands it items that were sitting in
	// a crate, which is input nobody validated. A managed throw crossing into a native
	// frame arrives as 0xE06D7363 and ends the process, so it is caught here instead.
	//
	// The __try frame holds no destructible object (AGENTS.md, MSVC traps) -- the body
	// one call down is where unity::vector3 and the std::function live. That is also
	// why `throw_result` is trivially destructible: returning one by value across
	// this boundary would put a destructor in the frame MSVC forbids.
	inline int throw_item_guarded_body(Il2CppObject* game_world, Il2CppObject* player,
		Il2CppObject* item, const unity::vector3& position, Il2CppObject** loot_out) {
		// `.loot`, not the struct's truthiness: it was a bare pointer before, and a
		// struct with a default-constructed first member would convert to true
		// unconditionally.
		//
		// The LootItem comes back out because it is the only handle on the pile this
		// throw just created, and the pile is what a later fold has to reap once its
		// units have been moved somewhere else. Nothing else reports it: the item
		// pointer the caller already holds names the stack, not the world object.
		const throw_result result = throw_item_in_world(game_world, player, item, position);
		if (loot_out) *loot_out = result.loot;
		return result.loot ? 1 : 0;
	}

	inline int throw_item_guarded(Il2CppObject* game_world, Il2CppObject* player,
		Il2CppObject* item, const unity::vector3& position, Il2CppObject** loot_out = nullptr) {
		__try {
			return throw_item_guarded_body(game_world, player, item, position, loot_out);
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return -1;
		}
	}

	container_loot_stats teleport_container_loot(
		Il2CppObjectInstance game_world_instance, Il2CppObjectInstance main_player,
		const std::function<bool(Il2CppObject*)>& item_matches,
		const std::function<unity::vector3(const std::string&)>& next_ring_pos, const int item_cap,
		const std::function<void(const std::string&, Il2CppObject*)>& on_thrown) {
		container_loot_stats st;
		if (item_cap <= 0) return st;

		const ULONGLONG t0 = GetTickCount64();
		const auto budget_left = [&] { return GetTickCount64() - t0 <= kContainerPassBudgetMs; };
		const auto finish = [&] {
			st.elapsed_ms = GetTickCount64() - t0;
			return st;
			};

		// One scene-wide FindObjectsOfType per button press, and deliberately NOT through the
		// shared cache (module/scene_search.h). The ESP and chams walk this same type on a
		// 3.5 s / 60 s clock; a press that reused their list would silently skip a container
		// that streamed in since. Forcing a fresh search through the cache would also be
		// correct, but this pass owns its budget and its zone, and one walk per explicit user
		// action needs no clock at all. The System.Type itself is process-lifetime, so it is
		// memoised the way EspModule memoises its container type.
		static auto* container_assembly = il2utils::resolve_image("Assembly-CSharp.dll");
		static Il2CppObject* container_type = nullptr;
		if (!container_type)
		{
			if (container_assembly)
				container_type = il2utils::get_system_type(container_assembly, "EFT.Interactive",
					"LootableContainer");
			if (!container_type) return finish();
		}

		size_t found = 0;
		Il2CppObject** objects = nullptr;
		{
			TA_ZONE_N("world::loot_to_me:containers_find");
			objects = unity::find_objects_of_type(container_type, &found);
		}
		st.found = static_cast<int>(found);

		// THE CANDIDATE LIST IS DECLARED HERE, BEFORE EITHER WALK, because the
		// CORPSE WALK RUNS FIRST -- and because the corpse walk used to be skipped
		// entirely by the early return this replaces.
		//
		// `if (!objects || found == 0) return finish();` meant a raid with no
		// LootableContainer never walked a single corpse, and a raid with plenty of
		// crates never walked one either, because the corpse walk shared the crate
		// walk's cap and budget and ran second: whenever the crates produced
		// >= item_cap matches (filter 0 "all loot" on a populated map) the corpse
		// walk broke on its FIRST iteration, with corpses_seen == 0 -- and the
		// report's corpse clause is `if (corpses_seen > 0 || corpse_items_seen > 0)`,
		// so the line was not printed at all. "No corpses in this raid" and "the
		// corpse walk never ran" were indistinguishable, which is the exact ambiguity
		// the corpse commit claimed to close.
		//
		// CORPSES GO FIRST because they are FEW -- 13 in the 15:48 raid, against 265
		// to 1213 crates -- and because their contents are the ones a player wants
		// (scav masks, hats, PMC gear). The crate walk is the one that can
		// legitimately exhaust the cap or the budget, so it is the one that should
		// absorb what is left.
		std::vector<container_candidate> candidates;
		candidates.reserve(static_cast<size_t>((std::min)(item_cap, 1024)));

		// THE CORPSE WALK -- first, with its own budget.
		//
		// Not reachable from the FindObjectsOfType above, and not an oversight in it:
		// EFT.Interactive.Corpse derives from LootItem and is held in
		// GameWorld.LootItems._iteration, which is a managed list rather than scene
		// objects. Asking the scene for LootableContainer cannot return one however
		// many times it is asked.
		//
		// STATIONARYWEAPON IS DELIBERATELY NOT INCLUDED. It implements IStaticLoot
		// directly rather than deriving from LootableContainer, so the crate pass misses
		// it too -- but a stationary weapon is a whole weapon, not a container with
		// contents, so there is nothing to take out of it, and moving one would relocate
		// a gun that is part of the map. The player's call, 2026-10-19.
		//
		// Everything below is reuse rather than new machinery: try_resolve_corpse_inventory_root
		// is what EspModule's corpse registry resolves (EspModule.cpp:4531, :3297), and
		// foreach_corpse_outermost_item walks the same slots through the same
		// GetSlot/try_get_slot_contained_item pair -- with one deliberate difference: ESP
		// lists everything inside a body, this pass takes the outermost thing that
		// matches. See eft_api.h for why the two questions differ.
		{
			// ITS OWN BUDGET, because it now runs FIRST and would otherwise be able
			// to spend the whole container budget before the crate walk starts. A
			// quarter of it: 13 corpses cost about 3 ms, and a raid with 200 of them
			// must not be able to starve the crates.
			const ULONGLONG corpse_t0 = GetTickCount64();
			const auto corpse_budget_left = [&] {
				return GetTickCount64() - corpse_t0 <= kCorpsePassBudgetMs;
			};
			Il2CppObject* corpse_loot = game_world_instance.get_field<Il2CppObject*>("LootItems");
			if (corpse_loot)
			{
				Il2CppObjectInstance corpse_hydra(corpse_loot);
				unity::list* corpse_list = corpse_hydra.get_field<unity::list*>("_iteration");
				if (corpse_list && corpse_list->m_p_list_array)
				{
					Il2CppArray* corpse_array = corpse_list->m_p_list_array;
					const int corpse_count = static_cast<int>(corpse_array->max_length);
					const auto corpse_obj_elems = eft_api::il2cpp_array_range<Il2CppObject*>(corpse_array);
					for (int ci = 0; ci < corpse_count; ++ci)
					{
						if (static_cast<int>(candidates.size()) >= item_cap) { st.capped = true; break; }
						if (!corpse_budget_left()) { st.timed_out = true; break; }

						Il2CppObject* corpse_obj =
					    corpse_obj_elems[ci];
						// The same gate EspModule.cpp:2254 and :4508 use, and for the same
						// reason: the class name is what separates a body from every other
						// LootItem without a managed type lookup per entry.
						if (!corpse_obj
							|| !eft_api::is_il2cpp_object_strict(corpse_obj)
							|| !eft_api::class_name_contains(corpse_obj, "Corpse")) continue;
						++st.corpses_seen;

						Il2CppObjectInstance corpse_instance(corpse_obj);
						Il2CppObject* corpse_item =
							corpse_instance.get_field<Il2CppObject*>("_item");
						if (!corpse_item) continue;

						Il2CppObject* corpse_inv =
							eft_api::try_resolve_corpse_inventory_root(corpse_obj, corpse_item);
						if (!corpse_inv) { ++st.corpses_no_inventory; continue; }

						TA_ZONE_N("world::loot_to_me:corpses_collect");
						// OUTERMOST MATCH WINS.
						//
						// The walk offers a worn item when it MATCHES and does not descend
						// into it; only an unmatched worn container is opened, and only an
						// unmatched thing inside one. That is the rule "teleport all should
						// bring top-most containers where possible": under "all loot" the rig
						// matching means the RIG moves, contents inside it, and the body is
						// not stripped item by item. A by-name filter naming the rig gets the
						// same rig; one naming a magazine gets the magazine out of the rig.
						//
						// The 2026-11-01 report -- a rig named as this round's quest target
						// that would not move off a body -- was the previous walk offering
						// only a worn container's CONTENTS, and only the container itself when
						// its grid was empty. The log from that session is the shape: 29
						// corpses / 291 items seen, 0 matched under a by-name filter.
						//
						// No de-duplication set is needed any more, and its absence is the
						// proof this shape is right rather than a coincidence: a matched node
						// is never descended, so no item can be offered twice.
						const auto corpse_item_matches = [&](Il2CppObject* item_obj) {
							++st.corpse_items_seen;
							++st.seen;
							return item_matches(item_obj);
						};
						const auto offer_corpse_item = [&](Il2CppObject* item_obj) {
							if (static_cast<int>(candidates.size()) >= item_cap)
							{
								st.capped = true;
								return false;
							}
							candidates.push_back({ eft_api::try_get_item_template_id(item_obj), item_obj });
							return true;
						};
						eft_api::foreach_corpse_outermost_item(
							corpse_inv, corpse_item_matches, offer_corpse_item);
					}
				}
			}
		}

		// THE CRATE WALK, second, and it absorbs whatever the corpse walk left.
		//
		// walk_limit is ZERO when there are no containers, so the loop simply does not
		// run -- which is the point: the old `if (!objects || found == 0) return
		// finish();` returned from the whole pass, taking the corpse candidates with
		// it, and a raid with no LootableContainer never walked a single body.
		const size_t walk_limit = (objects && found > 0)
			? (std::min)(found, kContainerWalkLimit) : 0;
		for (size_t i = 0; i < walk_limit; ++i)
		{
			if (static_cast<int>(candidates.size()) >= item_cap) { st.capped = true; break; }
			if (!budget_left()) { st.timed_out = true; break; }

			Il2CppObject* container = objects[i];
			if (!eft_api::is_il2cpp_object_likely_valid(container)) continue;

			// THE LIVENESS GATE ESP HAS AND THIS PASS DID NOT.
			//
			// Asked directly on 2026-10-18: "does the container pull check that the
			// container is live in this raid instance, the way ESP checks before drawing
			// a label?" No, and it did not. EspModule.cpp:3200-3205 runs FOUR checks before
			// it walks a container at all:
			//
			//   is_il2cpp_object_strict(container)
			//   is_container_object_alive(container)     <- GameObject + Transform
			//   is_lootable_container_valid(container)   <- ItemOwner + root item
			//   is_il2cpp_object_strict(root_item)
			//
			// and this pass had only is_container_actually_placed, which is the ROLL
			// check -- "did the spawner choose this container" -- and says nothing about
			// whether the object is still alive. A container whose GameObject has been
			// destroyed still has its LootableContainer component alive and still passes
			// a roll check, because neither test looks at the Transform. So the pass was
			// reaching into containers that no longer exist as far as the scene is
			// concerned, and taking their root item's children with it.
			//
			// The order matters and is copied from ESP: strict validity FIRST, then the
			// liveness test. is_container_object_alive calls
			// unity::component_get_game_object, which is an UNGUARDED managed call --
			// exactly the shape that faulted at 16:46:44 -- and running it after the
			// strict check is what makes it as safe as it is in the ESP path.
			//
			// is_lootable_container_valid is deliberately NOT added: it is
			// try_get_container_item_owner + try_get_controller_root_item, and the two
			// lines below already do exactly that. Adding it would be a third identical
			// managed read per container for no new information.
			//
			// Each stage is counted. "did the pull check liveness" is a question a number
			// answers and a code comment does not.
			if (!eft_api::is_il2cpp_object_strict(container)) { ++st.rejected_not_strict; continue; }
			if (!eft_api::is_container_object_alive(container)) { ++st.rejected_not_alive; continue; }
			// GHOST FILTER, for the reason eft_api.h gives in full above
			// is_container_actually_placed: every map ships far more LootableContainer
			// prefabs than one raid rolls, and the un-rolled ones keep a live component,
			// a position and a renderer with nothing about them distinguishable from a
			// real container except that Init() never ran on them.
			if (!eft_api::is_container_actually_placed(container)) { ++st.rejected_unrolled; continue; }
			++st.walked;

			Il2CppObject* item_owner = eft_api::try_get_container_item_owner(container);
			Il2CppObject* root_item = eft_api::try_get_controller_root_item(item_owner);
			if (!root_item) continue;

			// NO GameObject PER CONTAINER, and its absence is a perf win.
			//
			// This used to read the container's GameObject for every walked container
			// (1,197 of them in one raid) so that the reap could refuse to destroy it.
			// The reap is gone -- it was handed an EFT.Item, which has no base class
			// and therefore no GameObject, so the call read a Nullable<int> as a
			// pointer and faulted every single time -- and with it goes the guard it
			// existed for, and the guarded managed call that cost a call per crate.
			//
			// Nothing in this pass destroys anything now, so there is no container to
			// protect.
			TA_ZONE_N("world::loot_to_me:containers_collect");
			// OUTERMOST MATCH WINS, the same rule as the corpse walk: a backpack that
			// matches is taken whole and not opened, and only an unmatched one is walked
			// into. Under "all loot" that is what the button should do -- the bag comes
			// out with its contents inside it instead of being emptied onto the floor
			// item by item.
			//
			// The container's own root CompoundItem is never offered; throwing it is how
			// you get a second crate on the floor where the crate already is, which is
			// what the hand-rolled walk in the reverted pass did.
			//
			// `st.seen` counts what the walk CONSIDERED, not what it found: a matched bag
			// is one considered item, not one plus its contents.
			const auto consider_item = [&](Il2CppObject* item_obj) {
				++st.seen;
				return item_matches(item_obj);
			};
			eft_api::foreach_outermost_container_item(root_item, consider_item,
				[&](Il2CppObject* item_obj) {
					if (static_cast<int>(candidates.size()) >= item_cap)
					{
						st.capped = true;
						return false; // stop this container; the outer loop stops next turn
					}
					candidates.push_back({ eft_api::try_get_item_template_id(item_obj), item_obj });
					return true;
				});
		}


		st.matched = static_cast<int>(candidates.size());
		{
			TA_ZONE_N("world::loot_to_me:containers_sort");
			std::sort(candidates.begin(), candidates.end(),
				[](const container_candidate& a, const container_candidate& b) {
					return a.template_id < b.template_id;
					});
		}

		{
			TA_ZONE_N("world::loot_to_me:containers_move");
			// WALK IN TEMPLATE-ID GROUPS, not one item at a time. `candidates` is already
			// sorted by template id, so a group is a run of equal ids -- no extra sort,
			// no map. A group throws ONCE and absorbs its remaining stacks, which is what
			// makes a crate of eight 30-round mags land as one pile instead of eight.
			//
			// This also makes the pass CHEAPER, which is the part worth stating: the loop
			// is inside a time budget (kContainerPassBudgetMs) and an item cap, and every
			// absorbed stack removes one ThrowItem call, one prefab read and one ring slot.
			for (size_t i = 0; i < candidates.size();)
			{
				if (!budget_left()) { st.timed_out = true; break; }

				size_t group_end = i + 1;
				while (group_end < candidates.size()
					&& candidates[group_end].template_id == candidates[i].template_id)
					++group_end;

				const container_candidate& c = candidates[i];

				// PRE-FLIGHT. ThrowItem builds the loot view from the item's prefab,
				// which comes off its template, and throws "Prefab is null" when there
				// is none. Asking first is the fix AiLimitModule.cpp:152 records for the
				// same class of problem: make the throwing call unreachable rather than
				// surviving it.
				if (!eft_api::try_get_item_template(c.item))
				{
					// ADVANCE BY ONE, not to the end of the group.
					//
					// `i = group_end` abandoned every same-template sibling of a
					// template-less carrier. They were in `st.matched` and in none of
					// thrown / merge_absorbed / nonstackable_individually, so the
					// accounting had a hole with no counter naming it -- the same
					// shape 5d193625f closed for the non-stackable case.
					//
					// A carrier with no template is one whose prefab the game cannot
					// build, and its siblings are not necessarily in the same state, so
					// each is judged on its own.
					++st.no_template;
					i = i + 1;
					continue;
				}

				// DETACH FIRST, and verify it took. An item still owned by a crate
				// cannot be thrown: ThrowItem roots a brand-new ItemController in
				// whatever it is handed, so the crate would keep the item AND the ground
				// loot would claim it.
				// THE ADDRESS IS KEPT, because it is the only way back: if the world
				// refuses the throw, the item has to go home.
				Il2CppObject* carrier_address = nullptr;
				const auto detached = eft_api::detach_item_from_owner(c.item, &carrier_address);
				if (detached == eft_api::detach_result::refused)
				{
					// ADVANCE BY ONE, not to the end of the group.
					//
					// A refused detach means the CARRIER died between collection and
					// the move -- is_il2cpp_object_likely_valid failed on it
					// (eft_api.h:5970). Its same-template siblings are alive and
					// detachable, and abandoning the whole group on the dead one's
					// behalf is how a pile of six identical items moved one.
					//
					// The siblings are counted in st.matched and in none of thrown /
					// merge_absorbed / nonstackable_individually, so the gap had no
					// name in the report.
					++st.detach_refused;
					i = i + 1;
					continue;
				}
				if (detached == eft_api::detach_result::faulted)
				{
					// A managed throw out of ItemAddress.Remove means our model of this
					// item is wrong. Stop rather than repeat it a few hundred times.
					++st.detach_faulted;
					logger::warn("Loot Teleporter: ItemAddress.Remove faulted, stopping the "
						"container pass");
					break;
				}
				++st.detached;

				Il2CppObject* thrown_loot = nullptr;
				const int thrown = throw_item_guarded(game_world_instance.get_instance(),
					main_player.get_instance(), c.item, next_ring_pos(c.template_id), &thrown_loot);
				if (thrown <= 0)
				{
					if (thrown < 0)
					{
						++st.throw_faulted;
						logger::warn("Loot Teleporter: GameWorld.ThrowItem faulted on '"
							+ c.template_id + "', stopping the container pass");
						break;
					}

					// Refused AFTER a successful detach: the item is out of its container and
					// not in the world. That is the orphan ItemModule.cpp:413-419 warns
					// about, and it is counted separately from a pre-detach refusal so the
					// log distinguishes "the game kept it where it was" from "we lost it".
					// The rest of the group is skipped rather than thrown individually: they
					// are the same template, so if the carrier was refused they will be too,
					// and each attempt would orphan another item the same way.
					++st.throw_refused;
					// PUT IT BACK, and the address is what makes that possible.
					//
					// The detach has to come before the throw -- ThrowItem performs no
					// ownership check, so an item still in the crate would end up with
					// two owners -- and so a REFUSED throw leaves the item out of its
					// container and nowhere else. That is the ghost: the player can see
					// the item is neither in the crate nor on the ground.
					//
					// ItemAddress.Add(Item, false) is the game's own "put this stack in
					// this place", and the place is the address the item came out of.
					if (eft_api::reattach_item_to_address(carrier_address, c.item)) {
						++st.reattached;
						logger::info("Loot Teleporter: the world refused '" + c.template_id
							+ "', so it was put back in its container");
					} else {
						logger::warn("Loot Teleporter: container item ORPHANED -- detached, "
							"the world refused it, and it could not be put back, template '"
							+ c.template_id + "'");
					}
					i = group_end;
					continue;
				}
				++st.thrown;
				// A container item is thrown through GameWorld.ThrowItem, which
				// builds a dynamic Rigidbody with gravity -- so without this it
				// falls to the floor below the ring instead of staying at the
				// ring's chosen +-height. Freeze it the same way the loose/quest
				// move does (move_to_ring).
				loot_physics::freeze(thrown_loot);
				// The pile this throw created, handed out so the fold below can meet
				// it. The absorb loop underneath grows its COUNT, not its identity, so
				// recording it here still names everything the pile will hold.
				on_thrown(c.template_id, thrown_loot);

				// ---- STACK MERGE ------------------------------------------------
				// Only for templates that actually stack. StackMaxSize is a plain field
				// on ItemTemplate (dump.cs 451192, 0x58) and reads 1 for the vast majority
				// of templates, which is why loose gear never needs this at all. Currency
				// carries its own per-template value, so this needs no special case.
				const int stack_max = eft_api::try_get_item_stack_max(c.item);
				if (stack_max <= 1)
				{
					// NOT STACKABLE, so there is nothing to merge into -- AND THE OLD CODE
					// TREATED THAT AS "SKIP THE REST OF THE GROUP".
					//
					// `i = group_end` jumped past every other item of the same template
					// WITHOUT detaching or throwing any of them. They were matched, they
					// were counted in `matched`, and then they were silently left where
					// they were.
					//
					// The 15:48 wishlist press is the proof: "32 moved / 120 matched" with
					// NO counter anywhere to account for the other 88 -- not stacks-merged,
					// not detach-refused, not throw-refused, not no-template, not
					// detach-faulted. The difference simply had no name, and 88 items the
					// teleporter had matched were left in their crates.
					//
					// A non-stackable template has no stack to fold extras into, so each
					// one becomes its own carrier: advance by ONE, not to the end of the
					// group, and the next item of the same template is thrown next.
					//
					// This is also why CORPSE items looked "in the list but not taken
					// out": a body holding two of the same non-stackable item lost one of
					// them every time, and a corpse is where duplicates are most likely.
					++st.nonstackable_individually;
					i = i + 1;
					continue;
				}
				if (group_end - i <= 1)
				{
					i = group_end;
					continue;
				}

				int absorbed = 0;
				bool cut_by_budget = false;
				size_t next = i + 1;
				for (; next < group_end; ++next)
				{
					if (!budget_left()) { cut_by_budget = true; break; }
					Il2CppObject* extra_item = candidates[next].item;
					if (eft_api::merge_item_into(c.item, extra_item) <= 0
						|| eft_api::try_get_item_stack_count(extra_item) != 0)
						break;
					++st.detached;
					++absorbed;
					size_t used = std::strlen(st.absorbed_ids);
					if (used + c.template_id.size() + 2 < sizeof(st.absorbed_ids)) {
						if (used) st.absorbed_ids[used++] = ',';
						std::memcpy(st.absorbed_ids + used, c.template_id.c_str(),
							c.template_id.size() + 1);
					}
				}
				if (absorbed > 0) {
					++st.merged;
					st.merge_absorbed += absorbed;
				}
				if (cut_by_budget) {
					st.timed_out = true;
					++st.merge_groups_cut;
					st.merge_cut_pending_extras += static_cast<int>(group_end - next);
					break;
				}
				// A source that did not fit or was refused becomes the next carrier.
				i = next;
			}
		}

		return finish();
	}

} // namespace

void WorldModule::gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world_instance,
	Il2CppObjectInstance main_player) {
	TA_ZONE_N("world::gameworld_update");
	// THE TRANSIT EDGE, in-raid. application_update() clears the raid-scoped state
	// at raid END (!is_in_raid), but a raid->raid transit keeps is_in_raid true
	// while game_state::begin_world_handover() bumps world_epoch -- so that clear
	// never fires and the batch / pending press / container report survive the
	// world swap holding the previous world's LootItem*. Keying the reset on
	// game_world_identity() makes the FIRST gameworld_update of the destination
	// world clear the stale state, so the first bring re-walks the NEW world's
	// containers instead of resuming the previous world's batch. Cheap: one
	// relaxed load compared per frame, and the reset body runs only on a change.
	const unsigned long long world_epoch = game_state::game_world_identity();
	if (world_epoch != last_world_epoch_) {
		reset_loot_raid_state();
		last_world_epoch_ = world_epoch;
	}
	eft_api::refresh_active_quest_item_ids(main_player.get_instance());
	// THE GAME'S OWN QUEST-ITEM LIST, adopted into the quest set, on a 2 s clock.
	//
	// This is the fix for the sidequest handover items, and it is here because the
	// alternatives do not work:
	//
	//  - The CONDITION walk cannot supply them. Measured 2026-10-20 14:38, 20
	//    started quests: the conditions named exactly ONE quest item (one
	//    ConditionCompletableItem), while the game had spawned SIX -- and all six
	//    were known item templates that no condition we can see named. The 52
	//    rejected target strings were all non-item classes (ConditionQuest=40,
	//    ConditionGlobalVariableValue=10, ConditionKills=2), so the handover items
	//    are not hiding in the rejects; they are simply not in any `target` we read.
	//
	//  - The ESP's quest-item scan reads the same list, but it is gated on the
	//    "Quest Item ESP" checkbox, so the set would only be populated when that
	//    toggle happened to be on.
	//
	//  - The teleporter's own QuestItemsList walk is inside the press path, so the
	//    set would only be populated when the teleporter was used.
	//
	// gameworld_update runs every raid frame regardless of toggles, which makes it
	// the one place all three consumers can depend on. The read is a hashset walk
	// over a handful of entries -- the game listed 6 -- and 2 s is far finer than
	// the set it feeds.
	{
		const ULONGLONG now = GetTickCount64();
		if (now - spawned_quest_ids_last_ms_ >= 2000) {
			spawned_quest_ids_last_ms_ = now;
			std::vector<std::string> ids;
			eft_api::read_spawned_quest_item_ids(game_world_instance.get_instance(), ids);
			eft_api::merge_spawned_quest_item_ids(ids);
		}
	}
	refresh_loot_teleport_preview(game_world_instance, main_player);
	refresh_teleportable_bot_count(game_world_instance);
	// THE HANDBOOK PROBE'S RETRY, here because this is the second moment when
	// everything is alive.
	//
	// The primary trigger is PrepareGameJob (always_on.h), which is the game's own
	// transition into a raid and hands the probe the TarkovApplication directly. If
	// that attempt did not get an answer -- the session was not ready, or the raid was
	// joined before the mod was loaded, so PrepareGameJob never fired -- this is where
	// it retries, and in a raid the scene is built and the session is settled, so the
	// scene search is safe here in a way it never was three seconds into the session.
	// The profile comes with it, because the reveal needs one to rebuild the game's
	// known-items tree, and the probe is the only place that knows WHEN the handbook
	// actually arrived.
	{
		// get_Profile is a pure field return (`mov rax,[rcx+0AB0h]; ret`):
		// read Player._profile directly.
		Il2CppObject* profile = main_player.get_instance()
			? *reinterpret_cast<Il2CppObject**>(
				  reinterpret_cast<uintptr_t>(main_player.get_instance())
				  + game_structs::Player::profile)
			: nullptr;
		// The cached application, so this path uses the probe's CHEAP tail --
		// a method call on an object we already hold -- instead of the
		// scene-wide FindObjectsOfType, which the repo measured at 8.4 ms
		// average and 135 ms PEAK. The peak is the hitch a player feels, and
		// this is not the path that needs it: the application was cached when
		// PrepareGameJob completed.
		// The player's profile comes along because it is the only source that
		// reaches a profile in a raid.
		eft_api::probe_handbook(game_state::handbook_app_hint, "gameworld_update", profile);
		// The handbook tree is dumped by the probe itself. The loot cross-tab needs
		// the item db too, and that arrives at raid level init -- often AFTER the
		// handbook was found in the hideout -- so it fires here, on the first frame
		// where both exist. One shot; the call is a bool once it has run.
		eft_api::log_handbook_loot_crosstab_if_ready();
	}
	if (loot_request_.pending && loot_batch_phase_ == loot_batch_phase::idle)
	{
		// Zoned 2026-10-12. This block was 194 lines with no zone anywhere inside it,
		// which is the state fireport_resolve was in before eleven zones were added:
		// the whole cost lands on `frame::module` and cannot be split.
		//
		// IT IS GATED, and that is the reason to instrument it rather than ignore it.
		// `loot_request_.pending` is set by an action, so this block is free on most frames
		// and expensive on the frames it runs -- the bimodal shape that made
		// fireport_resolve read as 1.44 us/call for 3.5 minutes and 37,343 us/call for
		// 6, and whose aggregate mean was two populations averaged.
		//
		// The parent zone now covers only the press frame: scan, sort and state init.
		// :merge and :place moved into run_loot_batch_step and run on later frames
		// under the same names, so profiler history stays comparable.
		//
		// Braces because TA_ZONE_N is a bare local named `ta_zone` -- two in one scope
		// is C2374, and MSBuild reports it against an innocent line.
		{
			TA_ZONE_N("world::loot_to_me");
		}
		// The press is CONSUMED here, and its filter is copied into the
		// batch's own -- so the running batch's filter and the pending
		// press's filter are never the same variable, and a press that
		// arrives mid-batch is DEFERRED (the flag survives) rather than
		// dropped.
		loot_request_.pending = false;
		const int loot_filter = loot_request_.filter;
		loot_request_.filter = 0;

		// The LOOSE walk's answer to "did any of the world's loose loot match the
		// quest set?", which is the one measurement the sidequest question has been
		// missing. Counters are MEMBERS: the scan is here, in gameworld_update, and the
		// line that reports them is in run_loot_batch_step on a later frame.
		//
		// The container probe below answers this for CRATE contents and has answered it
		// faithfully for three days: `in-set 0` across 1,200-1,400 boxes every press.
		// True, and the wrong population -- sidequest handover items lie on the floor.
		//
		// `seen` says the walk ran, `in-set` says whether our ids met anything, and
		// `empty-id == seen` would name the id read as the broken part instead of the
		// set. `seen N in-set 0 of set-size 16` with empty-id 0 then means the raid held
		// none of them, which is a statement about the map -- and that is the sentence
		// nobody could write before.
		loot_batch_quest_seen_ = 0;
		loot_batch_quest_in_set_ = 0;
		loot_batch_quest_empty_ids_ = 0;
		loot_batch_quest_sample_.clear();
		// AND THE QUEST-MATCHED COUNT, which the report prints whenever it is
		// non-zero. Left from the previous press it is a lie with a number in
		// it: the 2026-10-22 18:31 log shows a filter-1 report reading
		// "moved 0 items, quest-matched 3" where the 3 was the previous
		// press's, because the QuestItemsList walk had been skipped and the
		// count had nobody to reset it.
		loot_batch_quest_matched_ = 0;
		// The quest press's handbook scope, moved to the batch so the report
		// can name it. A scope that stayed in loot_request_ could be cleared
		// by an unrelated batch finishing between the click and this press.
		loot_batch_handbook_scope_ = std::move(loot_request_.handbook_scope);
		loot_request_.handbook_scope.clear();

		// player position (ring centre)
		Il2CppObject* mp_go = unity::component_get_game_object(main_player.get_instance());
		Il2CppObject* mp_tr = mp_go ? unity::gameobject_get_transform(mp_go) : nullptr;
		Il2CppObject* loot_hydra_obj = game_world_instance.get_field<Il2CppObject*>("LootItems");
		Il2CppObjectInstance loot_hydra(loot_hydra_obj);
		unity::list* loot_list = loot_hydra.get_field<unity::list*>("_iteration");

		// Entry failure falls through instead of `return`ing out of gameworld_update:
		// kill_all / tp_all / tp_one share this function, and a failed transform read
		// used to silently eat whatever else was pressed in the same frame.
		if (mp_tr && loot_hydra_obj && loot_list && loot_list->m_p_list_array)
		{
			loot_batch_rings_.reset(unity::transform_get_pos(mp_tr),
				loot_circle_radius->get_value(), k_loot_ring_spacing);
			// The stack identity is as per-press as the ring cursor it rides:
			// a fresh press starts a fresh stack on the first ring slot.
			loot_batch_stack_id_.clear();
			loot_batch_stack_height_ = 0;
			loot_batch_stacked_ = 0;
			loot_batch_filter_ = loot_filter;
			loot_batch_moved_ = 0;
			loot_batch_merged_ = 0;
			loot_batch_merge_refused_ = 0;
			loot_batch_merge_skipped_ = 0;
			loot_batch_folded_ = 0;
			loot_batch_fold_refused_ = 0;
			// The place phase's skips are per press too, for the same reason the counts
			// above are: left raid-scoped they print a previous press's number beside
			// `merged 0`, and the 2026-11-09 raid shows "skipped 70/merged 0" on
			// dozens of presses that skipped nothing.
			loot_batch_skipped_merged_ = 0;
			loot_batch_skipped_dead_ = 0;
			loot_batch_skipped_nogo_ = 0;
			loot_batch_skipped_notransform_ = 0;

			Il2CppArray* loot_array = loot_list->m_p_list_array;
			const int count = static_cast<int>(loot_array->max_length);

			// Collect matching items first, then sort by template ID for grouped order.
			// Each entry carries the id read during the scan: the sort and the merge
			// group walk compare ids O(n log n) and O(n) times, and re-deriving each id
			// there is two IL2CPP boundary crossings plus a string allocation per call.
			// The scan stays synchronous in the press frame on purpose: one field read
			// plus one cached-id read per entry is the cheapest part of the old
			// single-frame pass, and batching it would buy nothing worth its state.
			loot_batch_items_.clear();
			loot_batch_items_.reserve(count);

			const auto loot_obj_elems = eft_api::il2cpp_array_range<Il2CppObject*>(loot_array);
			for (int i = 0; i < count; ++i)
			{
				// One managed read per entry: `_item` plus the template id, exactly once,
				// whether or not a filter needs them -- filter 0 sorts and merges by id too.
				TA_ZONE_N("world::loot_to_me:scan");
			    Il2CppObject* loot_obj = loot_obj_elems[i];
				if (!loot_obj) continue;
				Il2CppObjectInstance loot_instance(loot_obj);
				Il2CppObject* item_obj = loot_instance.get_field<Il2CppObject*>("_item");
				std::string template_id = item_obj
					? eft_api::try_get_item_template_id(item_obj)
					: std::string{};
				// The loose twin of the container probe, counted BEFORE the match so a
				// zero-match run still reports what it walked. Gated on the quest filter
				// for the same reason: three integers and a bounded vector, but not on
				// every press of every filter.
				if (loot_filter == 1)
				{
					++loot_batch_quest_seen_;
					if (template_id.empty()) ++loot_batch_quest_empty_ids_;
					else if (eft_api::is_active_quest_item_id(template_id))
						++loot_batch_quest_in_set_;
					else if (loot_batch_quest_sample_.size() < 5)
						loot_batch_quest_sample_.push_back(template_id);
				}
				if (!loot_item_matches(item_obj, template_id, loot_filter, false,
					main_player.get_instance(), loot_obj)) continue;
				loot_batch_items_.push_back({loot_obj, std::move(template_id)});
			}

			// Sort by template ID (ascending)
			//
			// THE HYPOTHESIS THE 2026-10-12 ZONE WAS BUILT TO TEST, NOW APPLIED. The
			// comparator used to call get_template_id twice per comparison -- two IL2CPP
			// boundary crossings each -- which is thousands of managed reads per sort on
			// a dense raid, re-deriving values the scan had read one loop earlier. That
			// is the same shape as the camera finding in tools/tracy/README.md (154,544
			// resolutions for 22,431 picks): calling it less fixed it, not making the
			// call cheaper. The id now rides alongside the pointer, so this zone measures
			// a plain string sort; if it still reads large next to scan, the sort itself
			// is the next suspect.
			{
				TA_ZONE_N("world::loot_to_me:sort");
				std::sort(loot_batch_items_.begin(), loot_batch_items_.end(),
					[](const loot_batch_entry& a, const loot_batch_entry& b)
					{ return a.template_id < b.template_id; });
			}

			loot_batch_merged_away_.assign(loot_batch_items_.size(), 0);
			loot_batch_cursor_ = 0;
			loot_batch_group_cursor_ = 0;
			loot_batch_carrier_cursor_ = 0;
			loot_batch_phase_ = loot_batch_phase::merge_loose;
		}
	}

	// The batcher, and the whole reason the press no longer locks the game: the
	// merge phase is one full managed ItemAddress.Add per absorbed stack, and a
	// currency pile is hundreds of them -- the exact unit the old single-frame pass
	// spent its multi-second freeze on. run_loot_batch_step spends at most ~3 ms of
	// those calls per frame and resumes where it stopped. The first slice runs on
	// the press frame itself, so a small raid still finishes instantly; a press that
	// lands mid-batch leaves the flag set and starts the frame after the current
	// batch finishes.
	if (loot_batch_phase_ != loot_batch_phase::idle)
	{
		run_loot_batch_step(game_world_instance, main_player);
	}

	if (queue_kill_all)
	{
		queue_kill_all = false;
		kill_all_players(game_world_instance);
	}

	if (queue_tp_all)
	{
		queue_tp_all = false;
		tp_all_players(game_world_instance, main_player);
	}

	if (queue_tp_one)
	{
		queue_tp_one = false;
		tp_one_player(game_world_instance, main_player);
	}

	if (!game_state::is_in_raid)
	{
		{
			std::lock_guard<std::mutex> lock(game_delay_mutex_);
			pending_spawns_.clear();
		}
		clear_game_delay_snapshot();
		cached_spawner_.reset();
		empty_poll_streak_ = 0;
		// The batch's pointers are LootItems of a raid that no longer exists. A
		// mid-batch raid exit without this would resume the step next raid against
		// freed objects.
		//
		// MOVED TO application_update(), AND THIS BLOCK IS UNREACHABLE. The
		// gameworld_update dispatch sits after the `if (!game_state::is_in_raid)
		// return;` gate in common_hooks.cpp:455, so nothing in gameworld_update runs
		// again once the raid ends -- which is why the reset has to live in
		// application_update, where it is. See WorldModule::application_update().
		loot_batch_phase_ = loot_batch_phase::idle;
		loot_batch_items_.clear();
		loot_batch_merged_away_.clear();
		loot_batch_cursor_ = 0;
		loot_batch_group_cursor_ = 0;
		loot_batch_carrier_cursor_ = 0;
	}
	else
	{
		const ULONGLONG now = GetTickCount64();
		prune_pending_spawns(now);

		// Game delay poll only when toggle is on (slower = less flicker from mid-frame lists).
		if (show_game_delayed->get_value() && now - last_queue_poll_ms_ >= 1000)
		{
			last_queue_poll_ms_ = now;
			refresh_game_spawn_queue();
		}
		else if (!show_game_delayed->get_value())
		{
			clear_game_delay_snapshot();
			empty_poll_streak_ = 0;
		}
	}

	if (queue_spawn_bot)
	{
		queue_spawn_bot = false;
		const int type_idx = spawn_bot_type->get_value();
		const int count = spawn_bot_count->get_value();
		const int difficulty = spawn_bot_difficulty->get_value(); // 0..3 = BotDifficulty
		if (try_spawn_bot_by_type(type_idx, count, difficulty))
		{
			pending_spawn_entry e{};
			e.label = role_label(type_idx);
			e.role = spawn_bot_types_[type_idx].role;
			e.count = count;
			e.difficulty = difficulty;
			e.request_ms = GetTickCount64();
			std::lock_guard<std::mutex> lock(game_delay_mutex_);
			pending_spawns_.push_back(e);
			if (pending_spawns_.size() > 24)
				pending_spawns_.erase(pending_spawns_.begin());
		}
		else
			logger::warn("Spawn Bot: failed (need local raid / bots controller ready)");
	}
}


// THE HIDEOUT FILTER MOVES WHAT IT MATCHES, WHOLE STACKS AND ALL.
//
// There used to be a stack budget here, derived from "how many more the hideout
// wants", and it fought the button's own promise: the player pressed "take all
// of this item" and got exactly as many as the requirement said, with the
// preview counter then climbing past that number on the next press. The count
// is shown on the ESP row as information ("need 7"); it is not a limit on what
// the teleport takes.


bool WorldModule::loot_item_matches(Il2CppObject* item_obj, const std::string& template_id,
	const int loot_filter, const bool force_quest, Il2CppObject* main_player,
	Il2CppObject* loot_obj) const
{
	// THE DEV/TEST GATE, BEFORE the filter, and that placement is a fix rather
	// than a tidy-up.
	//
	// The gate lives in LootTeleportModule::matches_filter, whose comment says it
	// has to hold "for EVERY filter option, including 0 (all loot)". It did not:
	// this function returned true for filter 0 before consulting the matcher at
	// all, so "Teleport All Loot" moved developer templates the other filters
	// refuse. Measured against the comment, not the log -- the log never had a
	// line that could have shown it, which is the second half of this change.
	//
	// The DECISION is still game_items::is_dev_item_id and nothing else; this is
	// the same predicate asked at the one place that can count the answer. The
	// matcher cannot report a refusal -- it answers true/false -- and the preview
	// asks it once per item per filter on every world update, so a counter kept
	// there would count frames instead of items.
	if (game_items::is_dev_item_id(template_id))
	{
		++loot_batch_dev_refused_;
		if (loot_batch_dev_refused_sample_.size() < 6)
			loot_batch_dev_refused_sample_.push_back(template_id);
		return false;
	}
	// THE GHOST GATE, before the filter-0 short-circuit and for the same reason
	// as the dev gate above: "do not touch this" must hold for EVERY filter
	// option, including 0 (all loot). A ghost is a quest-DESIGNATED item no
	// started quest names any more -- the leftovers of finished or
	// awaiting-turn-in quests, which the game keeps in the world without
	// rendering them (eft_api::is_unwanted_quest_item; the same rule the ESP
	// hides on).
	//
	// THE SPAWNED-SET TEST IS GONE (2026-11-03, evening). It required a hit in
	// g_spawned_quest_item_ids, and the raid log for the report that produced
	// this fix never printed a spawned-set line at all -- the set was empty, so
	// the gate refused nothing while the card counted every ghost on the map.
	// What stays forbidden is the GLOBAL quest_targets fallback that the first
	// predicate carried: it branded money and other common loot as ghosts --
	// the 2026-11-03 "Деньги" press moved nothing while refusing 581 piles. The
	// current rule has no other way to say yes: the item must carry the game's
	// own QuestItem designation.
	//
	// Counted, because a gate that answers before the predicate runs is
	// otherwise indistinguishable from "did not match".
	if (eft_api::is_unwanted_quest_item(template_id, item_obj))
	{
		++loot_batch_ghost_refused_;
		return false;
	}
	// THE KNOWN RIGGED-SPAWN GATE, before the filter-0 short-circuit and for the
	// same reason as the two above: "do not touch this" must hold for EVERY filter
	// option, including 0 (all loot). The bait is authored to be picked up by a
	// reach cheat -- dragging it across the map is the same act, so it is refused
	// here rather than left to a filter that might match it.
	//
	// is_candidate() first: it is a string compare, and only the bait template
	// pays the transform read behind it. See loot_is_rigged_spawn.
	if (loot_obj && honeypot_spawns::is_candidate(template_id)
		&& loot_is_rigged_spawn(loot_obj))
	{
		++loot_batch_honeypot_refused_;
		return false;
	}
	if (loot_filter == 0) return true;
	if (!loot_teleport_filter_matcher_) return false;

	// "Quest-required", not "template-flagged as quest". See
	// eft_api::is_quest_required_item: Item.QuestItem is virtual and
	// CompletableItem overrides it, so the template field is false for quest
	// KEYS -- which is why they were skipped as loose loot even though the
	// player's started quests name them.
	const bool is_quest = force_quest || eft_api::is_quest_required_item(template_id, item_obj);
	if (!loot_teleport_filter_matcher_(
		loot_filter, template_id, {}, is_quest, main_player))
		return false;
	return true;
}

void WorldModule::run_loot_batch_step(Il2CppObjectInstance& game_world_instance,
	Il2CppObjectInstance& main_player)
{
	// A fresh deadline per call, from QPC. Two properties are load-bearing and both
	// were absent from the reverted batching attempt: the timer must restart every
	// frame (its t0 was captured once at trigger time, so the first expensive frame
	// poisoned every later `budget_left` and the machine stalled forever with its
	// buffers moved-from), and the clock must resolve below the budget itself
	// (GetTickCount64's ~15.6 ms granularity against a ~3 ms budget is a budget
	// that never expires).
	LARGE_INTEGER qpc_now{};
	QueryPerformanceCounter(&qpc_now);
	LARGE_INTEGER qpc_freq{};
	QueryPerformanceFrequency(&qpc_freq);
	const long long deadline = qpc_now.QuadPart
		+ qpc_freq.QuadPart / 1000 * k_loot_batch_budget_ms;
	const auto budget_left = [&]() {
		LARGE_INTEGER c{};
		QueryPerformanceCounter(&c);
		return c.QuadPart < deadline;
		};

	// SAME-ITEM STACKING, one decision in one place, shared by move_to_ring
	// (loose/quest placement) and next_ring_pos (container throws). The scan's
	// sort groups equal template ids and the merge phase folds stackable ones;
	// what survives is a run of identical non-stackable items. Stack them on one
	// slot: the first takes the next ring position, each later one reuses that
	// X/Z and lifts its Y by k_loot_stack_step. `template_id` rode the scan (or
	// the container candidate), so this decision costs no extra IL2CPP crossing.
	const auto stack_pos_for = [&](const std::string& template_id) -> unity::vector3 {
		const float base_y = loot_height_offset->get_value();
		if (!loot_batch_stack_id_.empty() && loot_batch_stack_id_ == template_id)
		{
			++loot_batch_stack_height_;
			++loot_batch_stacked_;
			return loot_batch_rings_.stacked_position(
				base_y + loot_batch_stack_height_ * k_loot_stack_step);
		}
		loot_batch_stack_id_ = template_id;
		loot_batch_stack_height_ = 0;
		return loot_batch_rings_.next_position(base_y);
	};

	const auto move_to_ring = [&](Il2CppObject* loot_obj, const std::string& template_id) {
		// Guarded for the same reason the container walk's is: this runs across
		// frames, so a LootItem validated when the batch was collected can have been
		// picked up or destroyed since -- and unity::component_get_game_object is a
		// managed call that null-checks and nothing else. gameobject_get_transform is
		// the same shape, so both are wrapped.
		bool go_ok = false;
		Il2CppObject* game_object = safe_component_game_object(loot_obj, go_ok);
		if (!game_object) { ++loot_batch_skipped_nogo_; return; }
		Il2CppObject* transform = nullptr;
		__try {
			transform = unity::gameobject_get_transform(game_object);
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			++loot_batch_skipped_notransform_;
			return;
		}
		if (!transform) { ++loot_batch_skipped_notransform_; return; }

		// Stacked placement is the shared decision in stack_pos_for above.
		const unity::vector3 pos = stack_pos_for(template_id);
		unity::transform_set_pos(transform, pos);
		// The ring is the teleporter's contract: items land in a circle around
		// the player at the chosen +-height, NOT on whatever floor is under
		// them. A moved LootItem's body is left alone by transform_set_pos, so
		// freezing it here makes that contract explicit instead of relying on
		// the body happening to be asleep.
		loot_physics::freeze(loot_obj);
		++loot_batch_moved_;
		};

	// The same ring walk WITHOUT moving anything, for the container pass: a
	// container item is a bare Item with no LootItem and no transform to reposition,
	// so what it needs is the coordinate to hand to GameWorld.ThrowItem. Sharing the
	// ring members with move_to_ring is the point -- container items continue the
	// rings the loose loot started instead of landing on top of them.
	const auto next_ring_pos = [&](const std::string& template_id) -> unity::vector3 {
		return stack_pos_for(template_id);
	};

	if (loot_batch_phase_ == loot_batch_phase::merge_loose)
	{
		TA_ZONE_N("world::loot_to_me:merge");
		const size_t n = loot_batch_items_.size();
		while (loot_batch_cursor_ < n)
		{
			const size_t group_start = loot_batch_cursor_;
			size_t group_end = group_start + 1;
			while (group_end < n
				&& loot_batch_items_[group_end].template_id == loot_batch_items_[group_start].template_id)
				++group_end;

			// StackMaxSize is 1 for the overwhelming majority of templates, so this
			// is the gate that makes the whole thing a no-op for ordinary gear. A
			// single-item group cannot merge with anything either way. The validity
			// re-check is cross-frame: the carrier was read during the press-frame
			// scan and may have been picked up or despawned since.
			// The carrier rotates within the group: when it fills, the refused stack
			// becomes the next carrier (the else branch below), so a pile taller than
			// StackMaxSize lands as full carriers plus one remainder instead of a tail
			// of separate stacks -- the move the container pass makes with `i = next`.
			// Resumed from carrier_cursor_ so a mid-group budget stop keeps the carrier
			// it had rotated to, and the validity gate tests that carrier, not the head.
			size_t carrier_idx = loot_batch_carrier_cursor_ > group_start
				? loot_batch_carrier_cursor_ : group_start;
			if (group_end - group_start > 1
				&& eft_api::is_il2cpp_object_likely_valid(loot_batch_items_[carrier_idx].loot))
			{
				Il2CppObjectInstance carrier_instance(loot_batch_items_[carrier_idx].loot);
				Il2CppObject* carrier_item = carrier_instance.get_field<Il2CppObject*>("_item");
				const int stack_max = eft_api::try_get_item_stack_max(carrier_item);

				if (stack_max > 1)
				{
					size_t k = loot_batch_group_cursor_ > group_start
						? loot_batch_group_cursor_ : (group_start + 1);
					bool explained = false;
					for (; k < group_end; ++k)
					{
						if (!eft_api::is_il2cpp_object_likely_valid(loot_batch_items_[k].loot)) {
							++loot_batch_merge_skipped_;
							continue;
						}
						Il2CppObjectInstance extra_instance(loot_batch_items_[k].loot);
						Il2CppObject* extra_item = extra_instance.get_field<Il2CppObject*>("_item");
						bool go_resolved = false;
						Il2CppObject* extra_go = safe_component_game_object(loot_batch_items_[k].loot, go_resolved);
						// NOT MERGED WITHOUT A SHELL TO REAP. Merge moves the units and
						// leaves the source's LootItem where it is, so a source whose
						// GameObject cannot be resolved would become an empty pile the
						// player can still see -- the ghost. Counted apart from a
						// refusal, because the fix is different: this one never asked.
						if (!extra_go) {
							++loot_batch_merge_skipped_;
							continue;
						}
						// Read BEFORE the call: Merge mutates the carrier, so a
						// post-mortem of why it refused has nothing left to read.
						const int carrier_count = eft_api::try_get_item_stack_count(carrier_item);
						const int source_count = eft_api::try_get_item_stack_count(extra_item);
						const int carrier_max = eft_api::try_get_item_stack_max(carrier_item);
						if (eft_api::merge_item_into(carrier_item, extra_item) > 0
							&& eft_api::try_get_item_stack_count(extra_item) == 0)
						{
							loot_batch_merged_away_[k] = 1;
							++loot_batch_merged_;
							// Success events may already have unregistered and pooled this LootItem.
							reap_outcome outcome{};
							reap_merged_shell(game_world_instance.get_instance(), loot_batch_items_[k].loot,
								extra_item, extra_go, nullptr, outcome);
							if (outcome == reap_outcome::destroyed
								|| outcome == reap_outcome::hidden) {
								++loot_tp_merged_shells_reaped_;
							} else {
								++loot_tp_merged_reap_failures_[static_cast<size_t>(outcome)];
							}
						}
						else
						{
							// The carrier would not take this stack. It stays where it
							// is -- nothing is lost -- but the report used to say
							// nothing at all about it, which is how "some stacks
							// weren't merged" arrived with no number beside it.
							//
							// ONE line per group, not per stack: a group of forty
							// equal stacks would otherwise drown the log. The numbers
							// separate the two causes -- a stack that does not fit
							// under StackMaxSize, and a stack that fits but which the
							// game's Merge refused anyway.
							++loot_batch_merge_refused_;
							if (!explained)
							{
								explained = true;
								const bool fits = carrier_count > 0 && source_count > 0
									&& static_cast<int64_t>(carrier_count) + source_count
										<= carrier_max;
								logger::info("Loot Teleporter loose merge: '"
									+ loot_batch_items_[group_start].template_id
									+ "' could not take a stack of " + std::to_string(source_count)
									+ " into a carrier of " + std::to_string(carrier_count) + "/"
									+ std::to_string(carrier_max)
									+ (fits ? " -- it fits, so the game refused the merge"
										: " -- the stack does not fit"));
							}
							// The refused stack still holds all its units (Merge is
							// all-or-nothing), so make it the next carrier and keep
							// folding the tail into it. A fixed carrier here is what
							// stranded every overflow stack as its own separate pile.
							carrier_idx = k;
							carrier_item = extra_item;
						}
						if (!budget_left())
						{
							// Resume INSIDE the group: a currency pile is hundreds of
							// Add calls, and stopping between groups would still hand
							// the game one locked frame per pile. Carry the rotated
							// carrier too, or the resume would fold into the full head.
							loot_batch_group_cursor_ = k + 1;
							loot_batch_carrier_cursor_ = carrier_idx;
							return;
						}
					}
				}
			}
			else if (group_end - group_start > 1)
			{
				// The carrier died between the press-frame scan and here, so not one
				// stack in this group was even attempted. Without this count the group
				// looked exactly like one that had nothing to merge -- the same hole
				// the per-stack counters above close.
				loot_batch_merge_skipped_ += static_cast<int>(group_end - group_start);
			}

			// Advance per completed group, INSIDE the loop. The reverted attempt
			// updated its cursor only on budget expiry, so a group that finished
			// under budget was re-collected forever and the phase never advanced.
			loot_batch_cursor_ = group_end;
			loot_batch_group_cursor_ = 0;
			loot_batch_carrier_cursor_ = 0;
			if (!budget_left()) return;
		}
		loot_batch_phase_ = loot_batch_phase::place_loose;
		loot_batch_cursor_ = 0;
	}

	if (loot_batch_phase_ == loot_batch_phase::place_loose)
	{
		TA_ZONE_N("world::loot_to_me:place");
		const size_t n = loot_batch_items_.size();
		while (loot_batch_cursor_ < n)
		{
			// An absorbed stack keeps its LootItem SHELL until the game tears it
			// down, and whether it does so on this path is exactly what this
			// prototype has not yet proven. Moving it would park an empty pile in
			// the ring, so it is skipped -- the shell is then invisible either way,
			// which is the safer of the two ways to be wrong.
			const size_t i = loot_batch_cursor_;
			++loot_batch_cursor_;
			if (loot_batch_merged_away_[i]) { ++loot_batch_skipped_merged_; continue; }
			if (!eft_api::is_il2cpp_object_likely_valid(loot_batch_items_[i].loot))
			    { ++loot_batch_skipped_dead_; continue; }
			move_to_ring(loot_batch_items_[i].loot, loot_batch_items_[i].template_id);
			if (!budget_left()) return;
		}
		loot_batch_phase_ = loot_batch_phase::finish;
	}

	if (loot_batch_phase_ == loot_batch_phase::finish)
	{
		// The post-placement work stays synchronous, exactly as it was before the
		// batcher: the quest walk is a small hashset, and the container pass is gated
		// on its own default-OFF checkbox whose dominant cost (FindObjectsOfType,
		// 85.8 ms average) is one atomic IL2CPP call -- measured in EspModule.cpp's
		// container-scan comment as 97.4% of that pass and impossible to chunk.

		// QuestItemsList is independent of LootItems in EFT. Only the quest-only
		// action touches it, avoiding unexpected movement of objective objects.
		if (loot_batch_filter_ == 1)
		{
			// A SECOND independent walk of a second managed collection, with its own
			// sort. Zoned separately from the LootItems path above because they are
			// different collections with different sizes, and averaging them is how
			// one row becomes the meaningless mean the split exists to prevent. Like
			// the loose scan, each entry carries its template id so the sort compares
			// cached strings instead of re-deriving ids through managed reads.
			TA_ZONE_N("world::loot_to_me:quest");
			auto* quest_set = game_world_instance
				.get_field<unity::hashset<Il2CppObject*>*>("QuestItemsList");
			if (quest_set && quest_set->m_p_slots)
			{
				struct quest_ref { Il2CppObject* loot; std::string template_id; };
				std::vector<quest_ref> matching_quest_items;

				// WHAT THE GAME CONSIDERS A QUEST ITEM, versus what our conditions say.
				//
				// The condition-derived set is now provably clean -- 15/15 known item
				// templates on 2026-10-18 -- and the container probe then found NONE of
				// those 15 among 869 items. Meanwhile this list moves 17 items, because
				// the walk below passes force_quest=TRUE and matches the game's own
				// collection without testing it against anything.
				//
				// So there are two collections, they are not compared to each other
				// anywhere, and "the sidequest items are not teleported" is exactly what
				// a divergence between them looks like. This measures the divergence:
				// how many the game lists, how many our set knows, and the ids in the
				// game list our set does NOT -- which is the missing set, by name.
				//
				// Sample, not a dump: a raid can list hundreds and the log line is read
				// by a human looking for a difference.
				int qil_total = 0;
				int qil_in_set = 0;
				std::vector<std::string> qil_not_in_set;
				// Are the ids the game listed real item TEMPLATES? The same membership
				// test the condition collector uses to accept a target, so the two
				// readings are comparable.
				//
				// Added 2026-10-19 because "our condition set knows 0" alone does not say
				// what to do next. There are two worlds and they need opposite fixes:
				//
				//   templates-known 2 -> these are ordinary items the condition walk
				//     simply failed to name, so the walk is incomplete and merging the
				//     game's list into the set is a patch over a hole worth finding.
				//   templates-known 0 -> the game is listing something that is not an
				//     item at all, and putting those ids in a set compared against
				//     template ids would be the same class of mistake as the 360.
				//
				// One db lookup per listed quest item, on a press that already reads
				// each one's template id through a managed call.
				int qil_known_templates = 0;
				std::vector<std::string> qil_not_a_template;
				const game_items::db_snapshot_ptr qil_db = game_items::snapshot();
				const bool qil_db_usable = qil_db && !qil_db->entries.empty();

				auto* slots = quest_set->get_slots();
				for (int i = 0; i < quest_set->m_i_last_index; ++i)
				{
					if (slots[i].m_i_hash_code < 0) continue;
					Il2CppObject* loot_obj = slots[i].m_t_value;
					if (!loot_obj) continue;
					Il2CppObjectInstance loot_instance(loot_obj);
					Il2CppObject* item_obj = loot_instance.get_field<Il2CppObject*>("_item");
					std::string template_id = item_obj
						? eft_api::try_get_item_template_id(item_obj)
						: std::string{};
					++qil_total;
					if (qil_db_usable && !template_id.empty()
						&& qil_db->index.find(template_id) != qil_db->index.end())
						++qil_known_templates;
					else if (qil_not_a_template.size() < 6)
						qil_not_a_template.push_back(template_id);
					if (!template_id.empty()
						&& eft_api::is_active_quest_item_id(template_id)) ++qil_in_set;
					else if (qil_not_in_set.size() < 10) qil_not_in_set.push_back(template_id);
					if (!loot_item_matches(item_obj, template_id, loot_batch_filter_, true,
						main_player.get_instance(), loot_obj)) continue;
					matching_quest_items.push_back({loot_obj, std::move(template_id)});
				}

				// UNCONDITIONAL, since 2026-10-19.
				//
				// It was `if (qil_total > 0)`, which made "the game lists no quest items"
				// and "the walk never ran" print the same thing -- namely nothing. A raid
				// on 2026-10-19 lost the one line that names the missing ids by name
				// exactly because the list was empty, which is the raid where a reader
				// most wants to be told "empty" rather than left to infer it from a
				// neighbouring line's silence.
				//
				// The cost is one line per quest-filter press, and the `0, 0` reading is
				// genuinely informative: it is the only evidence that the walk reached a
				// live collection and found it empty, as opposed to a null field, a
				// missing hashset or a condition that never matched.
				{
					std::string names;
					for (size_t i = 0; i < qil_not_in_set.size(); ++i)
						names += (i ? "," : "") + qil_not_in_set[i];
					logger::info("Loot Teleporter QuestItemsList: game lists " + std::to_string(qil_total)
						+ ", our condition set knows " + std::to_string(qil_in_set)
						+ ", set-size " + std::to_string(eft_api::active_quest_item_id_count())
						+ "; in-list but NOT in our set ["
						+ (names.empty() ? std::string("none") : names) + "]"
						+ ", known templates " + std::to_string(qil_known_templates)
						+ (qil_not_a_template.empty() ? std::string{}
							: ", NOT templates [" + [&] {
								std::string t;
								for (size_t i = 0; i < qil_not_a_template.size(); ++i)
									t += (i ? "," : "") + qil_not_a_template[i];
								return t;
							}() + "]")
						// THE NAME OF THE MISSING ITEM, which is the whole question.
						//
						// "our condition set knows 0" says the game's quest item is not in
						// our set; it does not say what the item IS. The player asked for
						// exactly that -- "maybe needs try_get_localized to understand what
						// items it actually is" -- and the answer is a string the game
						// already has: try_get_item_short_name_for_template_id, the same
						// localization path EspModule uses for every item label.
						//
						// With the name in hand the missing item can be identified, and
						// therefore the CONDITION that should have named it can be found.
						// An id alone cannot be looked up by a human.
						+ [&] {
							std::string named;
							for (size_t i = 0; i < qil_not_in_set.size(); ++i) {
								const std::string nm =
									eft_api::try_get_item_short_name_for_template_id(qil_not_in_set[i]);
								named += (named.empty() ? "" : ", ") + qil_not_in_set[i]
									+ "=" + (nm.empty() ? std::string("(no name)") : nm);
							}
							return named.empty() ? std::string{}
								: ", missing names [" + named + "]";
						}());
				}

				// Sort by template ID (ascending) -- cached ids, no managed reads
				std::sort(matching_quest_items.begin(), matching_quest_items.end(),
					[](const quest_ref& a, const quest_ref& b) { return a.template_id < b.template_id; });

				// THE COUNT, and it is the one thing that separates "the walk found
				// nothing" from "the walk found six and moved none" -- which are
				// the same line otherwise, and the second is a bug in the mover.
				loot_batch_quest_matched_ = static_cast<int>(matching_quest_items.size());
				for (const quest_ref& qr : matching_quest_items)
				{
					move_to_ring(qr.loot, qr.template_id);
				}
			}
			else
			{
				// THE SKIP IS NOW A LINE. The "unconditional" QuestItemsList
				// report above is unconditional INSIDE this gate, so a hashset
				// with no slots printed nothing -- and IL2CPP does not allocate
				// a HashSet's slots until the first Add, so an EMPTY game-side
				// list is exactly that state. The 2026-10-22 18:21/18:31 quest
				// presses show the hole: no QuestItemsList line at all, beside
				// a stale "quest-matched 3" that the skipped walk could not
				// reset. "The game lists no quest items" and "the walk never
				// ran" finally print different things.
				logger::info("Loot Teleporter QuestItemsList: not readable -- "
					"the game's quest item list is empty (unallocated) or the "
					"field did not resolve");
			}
		}

		// Containers. Gated on its own checkbox, default OFF. The quest-only action
		// used to skip containers and walk QuestItemsList instead, but quest keys can
		// also sit inside containers (crates, dead scavs, etc.) -- so containers are
		// searched for every filter now. Quest items in containers are identified by
		// the same is_quest_required_item check as loose items -- force_quest=false
		// here because a container item is not automatically a quest item just
		// because it's in a container.
		//
		// Zoned inside teleport_container_loot rather than here, split four ways
		// (find / collect / sort / move), because those four have wildly different
		// costs and one aggregate number over them is the meaningless mean the split
		// exists to prevent.
		if (loot_tp_from_containers->get_value())
		{
			// Quest-filter probe counters. UNBOUNDED, and that is a correction.
			//
			// The first version capped at 400 candidates, which made it useless for the
			// question it was written to answer. It reported `seen 400 in-set 0` twice, and
			// the honest reading of that is "none of the FIRST 400 items" -- quest items are
			// rare, and the first 400 items a container walk meets are ammo, food and
			// magazines. It cannot distinguish "no quest items in this raid" from "no quest
			// items in the first 400", which is the whole distinction.
			//
			// The cost is one hash lookup per candidate -- `is_active_quest_item_id` is
			// `unordered_set::count`, the walk already paid a managed string read for the
			// id on the line above, and the pass is bounded by kContainerPassBudgetMs
			// either way. A few thousand of them is nothing next to that budget, so an
			// arbitrary cap protected against a cost that does not exist and destroyed the
			// measurement's value. Bounded by the pass's own item cap instead.

			int container_quest_probe = 0;
			int container_quest_seen = 0;
			int container_quest_in_set = 0;
			int container_quest_empty_ids = 0;
			std::vector<std::string> container_quest_sample;
			const auto container_item_matches = [&](Il2CppObject* item_obj) {
				const std::string template_id = item_obj
					? eft_api::try_get_item_template_id(item_obj)
					: std::string{};
				// The quest filter's container-side measurement. 2026-10-18 14:1x
				// measured `filter 1/quest: 0 moved / 0 matched / 1197 of 1197 boxes`
				// while the loose pass moved 35 and the active-quest set held 214 ids --
				// and nothing on disk could distinguish "this raid's crates happen to hold
				// none of them" from "the test is failing inside the container walk".
				//
				// These counts ARE that distinction. `empty-id` in particular:
				// try_get_item_template_id returning nothing inside a container would make
				// every candidate unfindable by membership, and would produce exactly the
				// measured 0 while the set itself is perfectly healthy.
				if (loot_batch_filter_ == 1)
				{
					++container_quest_probe;
					++container_quest_seen;
					if (template_id.empty()) ++container_quest_empty_ids;
					else if (eft_api::is_active_quest_item_id(template_id))
						++container_quest_in_set;
					else if (container_quest_sample.size() < 5)
						container_quest_sample.push_back(template_id);
				}
				return loot_item_matches(item_obj, template_id, loot_batch_filter_, false,
					main_player.get_instance());
				};

			// The piles this pass throws, for fold_thrown_piles below. Local, not a
			// member: the fold runs in the same frame as the pass that filled it, so
			// the vector has no life beyond this block and nothing can read it stale.
			std::vector<loot_batch_entry> thrown_piles;
			const container_loot_stats cs = teleport_container_loot(
				game_world_instance, main_player, container_item_matches,
				next_ring_pos, loot_tp_container_cap->get_value(),
				[&thrown_piles](const std::string& template_id, Il2CppObject* loot) {
					thrown_piles.push_back({loot, template_id});
				});

			// THE MERGE THE PHASE ORDER SKIPPED. merge_loose and place_loose have both
			// finished by the time this pass throws anything, so a crate's currency
			// never met the currency already lying on the ground -- the same template,
			// both under StackMaxSize, left as two piles. This folds each thrown pile
			// into a ground pile of the same template; see fold_thrown_piles.
			fold_thrown_piles(game_world_instance.get_instance(), thrown_piles);

			// The quest-side measurement, once per press, beside the container report it
			// explains. `set-size` is here so `in-set 0` is readable on its own:
			// a set of 0 means the collector produced nothing and the walk is
			// blameless; a set of 285 with `in-set 0` means the walk met items and none
			// of them were quest items, which is a statement about the raid rather than
			// about this code. `empty-id == seen` would name the id read as the broken
			// part instead.
			if (loot_batch_filter_ == 1 && container_quest_seen > 0)
			{
				std::string qsample;
				for (size_t i = 0; i < container_quest_sample.size(); ++i)
					qsample += (i ? "," : "") + container_quest_sample[i];
				logger::info("Loot Teleporter quest probe: seen "
					+ std::to_string(container_quest_seen)
					+ " in-set " + std::to_string(container_quest_in_set)
					+ " of set-size "
					+ std::to_string(eft_api::active_quest_item_id_count())
					+ ", empty-id " + std::to_string(container_quest_empty_ids)
					+ " not-in-set " + std::to_string(container_quest_seen
						- container_quest_in_set - container_quest_empty_ids)
					+ " sample=[" + (qsample.empty() ? std::string("none") : qsample) + "]");
			}

			// ONE summary line per batch, carrying every counter, so the first in-game
			// run is a measurement rather than a silence to be reconstructed from a
			// timestamp gap. The reverted pass logged nothing at all from inside itself,
			// which is the entire reason its failure had to be diagnosed from a 19.9 s
			// hole in the log with a crash-probe note after it.
			//
			// Published as counters, not as this string. There is no fence here, so the
			// card can still catch a mixed set for one frame -- the same benign staleness
			// loot_teleport_preview_counts_ already accepts, and the reason the struct is
			// POD rather than a string (WorldModule.h). The flag exists only to tell "never
			// run" apart from "ran and moved nothing"; it is not a publish barrier.
			loot_tp_container_stats_ = cs;
			loot_tp_container_has_run_ = true;
			// The filter index, on every line. See teleport_filter_name: the 12:07-12:20
			// log had six consecutive "0 matched" presses that were unattributable
			// because nothing recorded WHICH filter ran. A zero-match run is the most
			// diagnostic line this pass can emit, so it names its own inputs.
			logger::info("Loot Teleporter containers [filter "
				+ std::to_string(loot_batch_filter_) + "/"
				+ item_categories::teleport_filter_name(loot_batch_filter_)
				+ "]: " + format_container_report(cs));
			loot_batch_moved_ += cs.thrown;
		}

		logger::info("Loot Teleporter [filter " + std::to_string(loot_batch_filter_)
			+ "/" + item_categories::teleport_filter_name(loot_batch_filter_)
			// THE HANDBOOK SCOPE, ON THE LINE, for the ONE filter it restricts.
			//
			// Filter 6 is the handbook-category teleport, so the picked category is
			// part of its identity and the report says which one it moved. Filter 1
			// used to compose with the same dropdown, which read as "quest teleport
			// stops working after some time" -- deliberately at the time, but the
			// dropdown is a mode with no visible reset, so the restriction was
			// indistinguishable from a break. That composition is gone
			// (item_categories.h case 1); the scope is now named only where it is
			// actually applied, so the line can never claim a restriction the
			// predicate did not make.
			+ (loot_batch_filter_ == 6 && !loot_batch_handbook_scope_.empty()
				? ", scoped to handbook category \"" + loot_batch_handbook_scope_ + "\""
				: std::string{})
			+ "]: moved " + std::to_string(loot_batch_moved_)
			+ " items into rings"
			+ (loot_batch_stacked_ > 0
			    ? ", stacked " + std::to_string(loot_batch_stacked_)
			    : std::string{})
			+ (loot_batch_quest_matched_ > 0
			    ? ", quest-matched " + std::to_string(loot_batch_quest_matched_)
			    : std::string{})
			+ ((loot_batch_skipped_merged_ + loot_batch_skipped_dead_
			    + loot_batch_skipped_nogo_ + loot_batch_skipped_notransform_) > 0
			    ? ", skipped " + std::to_string(loot_batch_skipped_merged_) + "/merged "
			        + std::to_string(loot_batch_skipped_dead_) + "/dead "
			        + std::to_string(loot_batch_skipped_nogo_) + "/no-go "
			        + std::to_string(loot_batch_skipped_notransform_) + "/no-transform"
			    : std::string{})
			+ (loot_batch_merged_ > 0
				? ", merged " + std::to_string(loot_batch_merged_) + " loose stack(s)"
				: std::string{})
			// THE DEV/TEST GATE'S REFUSALS, with the first few NAMED.
			//
			// A refusal here is the one cause of "the press matched nothing" that
			// used to be invisible: the gate answers before the predicate runs, so
			// a swallowed item is indistinguishable from an item that did not
			// match, and no other line in the report can see it. The names are
			// there because the count alone cannot be judged -- the markers in
			// module/dev_items.h are a judgement call, and a real item caught by
			// one is a defect that only a name can reveal.
			+ (loot_batch_dev_refused_ > 0
				? ", dev-refused " + std::to_string(loot_batch_dev_refused_) + " item(s)"
					+ [&] {
						std::string named;
						for (const std::string& id : loot_batch_dev_refused_sample_) {
							const std::string nm =
								eft_api::try_get_item_short_name_for_template_id(id);
							named += (named.empty() ? "" : ", ") + id
								+ "=" + (nm.empty() ? std::string("(no name)") : nm);
						}
						return named.empty() ? std::string{}
							: " [" + named + "]";
					}()
				: std::string{})
			+ (loot_batch_ghost_refused_ > 0
				? ", ghost-refused " + std::to_string(loot_batch_ghost_refused_) + " item(s)"
				: std::string{})
			// Named like the dev refusals above, because a count alone cannot be
			// judged: the table in module/honeypot_spawns.h is a judgement call,
			// and a real item caught by it is a defect only a name can reveal.
			+ (loot_batch_honeypot_refused_ > 0
				? ", rigged-spawn-refused " + std::to_string(loot_batch_honeypot_refused_) + " item(s)"
				: std::string{})
			// The stacks the merge LEFT BEHIND, named. A refused stack is still on
			// the ground where it was -- nothing is lost -- but without this the
			// summary could not distinguish "there was nothing to merge" from
			// "there was and it did not merge", which is the whole of the
			// "some stacks weren't merged" report.
			+ (loot_batch_merge_refused_ > 0
				? ", merge-refused " + std::to_string(loot_batch_merge_refused_) + " stack(s)"
				: std::string{})
			+ (loot_batch_merge_skipped_ > 0
				? ", merge-skipped " + std::to_string(loot_batch_merge_skipped_) + " stack(s)"
				: std::string{})
			// The container pass's piles that met a same-template ground pile, and
			// those it could not merge into one. Without these two the phase-order
			// fix's effect would be visible only as a smaller pile count in the game.
			+ (loot_batch_folded_ > 0
				? ", folded " + std::to_string(loot_batch_folded_) + " container pile(s)"
				: std::string{})
			+ (loot_batch_fold_refused_ > 0
				? ", fold-refused " + std::to_string(loot_batch_fold_refused_) + " pile(s)"
				: std::string{})
			// The reap of the merged-away LootItems, which is the loose path's
			// SHELLS-UNREAPED analogue -- and the one that can actually work, because
			// a LootItem IS a Component.
			//
			// "shells-reaped N" is the falsifier the handoff asks for: a reap that
			// works shows a non-zero N here, where the container path's identical
			// counter could only ever have been zero.
			+ (loot_tp_merged_shells_reaped_ > 0
				? ", shells-reaped " + std::to_string(loot_tp_merged_shells_reaped_)
				: std::string{})
			+ [&] {
				// The failure breakdown, only when something failed.
				std::string f;
				for (int i = 0; i <= static_cast<int>(reap_outcome::fallback_setactive_faulted); ++i) {
					if (loot_tp_merged_reap_failures_[static_cast<size_t>(i)] <= 0) continue;
					f += (f.empty() ? "" : "/")
						+ std::string(reap_outcome_name(static_cast<reap_outcome>(i)))
						+ "=" + std::to_string(loot_tp_merged_reap_failures_[static_cast<size_t>(i)]);
				}
				return f.empty() ? std::string{} : ", shells-unreaped [" + f + "]";
			}());

		// The loose walk's probe, beside the line it explains. `moved N` alone cannot
		// separate "the set is empty" from "the set is healthy and the raid held none of
		// it", which are the two readings the sidequest report has been stuck between
		// since 2026-10-18. `set-size` is here for the same reason it is on the
		// container probe.
		if (loot_batch_filter_ == 1 && loot_batch_quest_seen_ > 0)
		{
			std::string lsample;
			for (size_t i = 0; i < loot_batch_quest_sample_.size(); ++i)
				lsample += (i ? "," : "") + loot_batch_quest_sample_[i];
			logger::info("Loot Teleporter loose quest probe: seen "
				+ std::to_string(loot_batch_quest_seen_)
				+ " in-set " + std::to_string(loot_batch_quest_in_set_)
				+ " of set-size "
				+ std::to_string(eft_api::active_quest_item_id_count())
				+ ", empty-id " + std::to_string(loot_batch_quest_empty_ids_)
				+ " not-in-set "
				+ std::to_string(loot_batch_quest_seen_ - loot_batch_quest_in_set_
					- loot_batch_quest_empty_ids_)
				+ " sample=[" + lsample + "]");
		}

		loot_batch_items_.clear();
		loot_batch_merged_away_.clear();
		loot_batch_cursor_ = 0;
		loot_batch_group_cursor_ = 0;
		loot_batch_carrier_cursor_ = 0;
		loot_batch_handbook_scope_.clear();
		loot_batch_phase_ = loot_batch_phase::idle;
	}
}

void WorldModule::fold_thrown_piles(Il2CppObject* game_world,
	const std::vector<loot_batch_entry>& thrown_piles) {
	// NOT `|| loot_batch_items_.empty()`: the carriers below are the piles this pass
	// itself throws, so a raid with nothing loose on the ground still folds its
	// container piles into each other.
	if (thrown_piles.empty()) return;

	// THE CARRIERS THIS PASS CREATED, and the reason one press is enough.
	//
	// The candidate walk below sees only the piles that were already on the ground
	// when the press was scanned. A pile thrown HERE is a ground pile in its own
	// right, and with a fixed candidate set a single near-full pile refuses every
	// container pile of that template: the 2026-11-09 log has 71 rouble piles of
	// 5k-13k all refused into one 996989/1000000 pile and left as 71 separate
	// stacks, which the NEXT press then merged 69 of. Rotating the target the way
	// the loose merge rotates its carrier is what makes one press enough.
	//
	// Newest first: after a carrier fills, the piles that follow it are refused by
	// it and the newest one is small again, so the newest is the one most likely to
	// have room. That is also what keeps the number of carriers down to what the
	// units cannot avoid.
	struct fold_carrier
	{
		std::string template_id;
		Il2CppObject* item;
	};
	std::vector<fold_carrier> carriers;
	carriers.reserve(thrown_piles.size());

	for (const loot_batch_entry& thrown : thrown_piles)
	{
		if (!thrown.loot || thrown.template_id.empty()) continue;

		// THE SHELL FIRST, for the same reason the loose merge does it first: Merge
		// moves the units and leaves the source LootItem where it is, so a pile folded
		// without a resolvable GameObject becomes an empty pile the player can still
		// see. Counted with the loose path's skip, because it is the same refusal.
		bool go_resolved = false;
		Il2CppObject* thrown_go = safe_component_game_object(thrown.loot, go_resolved);
		if (!thrown_go) {
			++loot_batch_merge_skipped_;
			continue;
		}
		Il2CppObject* thrown_item = Il2CppObjectInstance(thrown.loot)
			.get_field<Il2CppObject*>("_item");
		if (!eft_api::is_il2cpp_object_likely_valid(thrown_item)) {
			++loot_batch_merge_skipped_;
			continue;
		}
		const int thrown_count = eft_api::try_get_item_stack_count(thrown_item);
		if (thrown_count <= 0) continue;

		// A TEMPLATE THAT DOES NOT STACK HAS NOTHING TO FOLD INTO. StackMaxSize is 1
		// for the overwhelming majority of templates -- which is exactly why the
		// container pass already names those same piles "nonstackable-individually",
		// so the count is not lost by skipping here.
		//
		// A pile of 1 can never enter a pile of 1/1: the walk below could only ever
		// collect one refusal and one INFO line per pile. The 2026-11-12 log is 1891
		// lines of "could not take a pile of 1 into a pile of 1/1 -- the stack does
		// not fit" and nothing else from this pass, all of them that impossibility.
		//
		// Skipping here rather than inside fold_into also keeps such a pile out of
		// `carriers`: it could never receive a pile either, so offering it as a later
		// target would only reintroduce the same refusal.
		if (eft_api::try_get_item_stack_max(thrown_item) <= 1) continue;

		// The batch is sorted by template id, so the same-template piles are one
		// contiguous range.
		const auto first = std::lower_bound(loot_batch_items_.begin(), loot_batch_items_.end(),
			thrown.template_id,
			[](const loot_batch_entry& entry, const std::string& id)
			{ return entry.template_id < id; });

		// EVERY candidate in turn, not just the first: a full pile can sit in front of
		// one with room, and stopping at the first refusal would leave exactly the
		// stack this fold exists to remove.
		bool folded = false;
		// Set when a merge moved part of the pile and left units behind. That is not a
		// fold -- the remainder stays this pile's -- and the remainder must NOT be
		// pushed into a second target, so it stops the walk instead of retrying.
		bool stopped = false;
		// The numbers belong to the pile that refused this one LAST, which with
		// rotation is not the first ground pile -- naming the first would be a number
		// about a pile this stack never had to fit in.
		bool attempted = false;
		int last_count = 0;
		int last_max = 0;
		// One merge attempt, shared by the ground piles and the carriers below: the
		// "left units behind is not a fold" rule must not be written twice and drift.
		const auto fold_into = [&](Il2CppObject* target_item) {
			attempted = true;
			if (eft_api::merge_item_into(target_item, thrown_item) <= 0) {
				last_count = eft_api::try_get_item_stack_count(target_item);
				last_max = eft_api::try_get_item_stack_max(target_item);
				return false;
			}
			if (eft_api::try_get_item_stack_count(thrown_item) != 0) { stopped = true; return false; }
			++loot_batch_folded_;
			reap_outcome outcome{};
			reap_merged_shell(game_world, thrown.loot, thrown_item, thrown_go, nullptr, outcome);
			if (outcome == reap_outcome::destroyed || outcome == reap_outcome::hidden) {
				++loot_tp_merged_shells_reaped_;
			} else {
				++loot_tp_merged_reap_failures_[static_cast<size_t>(outcome)];
			}
			return true;
		};
		for (auto it = first; it != loot_batch_items_.end()
			&& it->template_id == thrown.template_id; ++it)
		{
			const size_t index = static_cast<size_t>(it - loot_batch_items_.begin());
			// An absorbed shell is gone (or emptied) -- merging into it would move the
			// units into a pile that is not in the world any more.
			if (loot_batch_merged_away_[index]) continue;
			if (it->loot == thrown.loot) continue;
			if (!eft_api::is_il2cpp_object_likely_valid(it->loot)) continue;
			Il2CppObject* ground_item = Il2CppObjectInstance(it->loot)
				.get_field<Il2CppObject*>("_item");
			if (!eft_api::is_il2cpp_object_likely_valid(ground_item)) continue;

			if (fold_into(ground_item)) { folded = true; break; }
			if (stopped) break;
		}
		// THEN THE PILES THIS PASS ALREADY THREW. Each one is a ground pile now, and
		// the newest is the one most likely to have room: it is either one the ground
		// piles refused (so it still holds everything it was thrown with) or one the
		// previous pile was folded into.
		if (!folded && !stopped)
		{
			for (auto it = carriers.rbegin(); it != carriers.rend(); ++it)
			{
				if (it->template_id != thrown.template_id) continue;
				if (!eft_api::is_il2cpp_object_likely_valid(it->item)) continue;
				if (fold_into(it->item)) { folded = true; break; }
				if (stopped) break;
			}
		}
		if (!folded)
		{
			// It keeps its units and stays in the world, so it is the next target for
			// this template even though no ground pile would take it.
			carriers.push_back({thrown.template_id, thrown_item});
		}
		if (attempted && !folded) {
			// One line per pile that had to stay, with the numbers that separate the two
			// causes: a pile that does not fit under StackMaxSize, and one that fits but
			// which the game's Merge refused anyway. These are the last target's numbers,
			// not the first ground pile's.
			++loot_batch_fold_refused_;
			const bool fits = last_count > 0 && thrown_count > 0
				&& static_cast<int64_t>(last_count) + thrown_count <= last_max;
			logger::info("Loot Teleporter container fold: '" + thrown.template_id
				+ "' could not take a pile of " + std::to_string(thrown_count)
				+ " into a pile of " + std::to_string(last_count) + "/"
				+ std::to_string(last_max)
				+ (fits ? " -- it fits, so the game refused the merge"
					: " -- the stack does not fit"));
		}
	}
}


Il2CppObject* WorldModule::try_get_local_game() {
	static const Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
	if (!img) return nullptr;
	Il2CppObject* type = il2utils::get_system_type(img, "EFT", "LocalGame");
	if (!type) return nullptr;
	Il2CppObject* local = unity::find_object_of_type(type);
	return eft_api::is_il2cpp_object_likely_valid(local) ? local : nullptr;
}

Il2CppObject* WorldModule::try_get_bots_controller(Il2CppObject* local_game) {
	if (!local_game || !local_game->klass) return nullptr;

	// Public get_BotsController on LocalGame / base (IBotGame).
	for (Il2CppClass* k = local_game->klass; k; k = k->parent)
	{
		if (const MethodInfo* mi = il2utils::resolve_method(k, "get_BotsController", 0))
		{
			if (!mi->methodPointer) continue;
			using fn_t = Il2CppObject * (*)(Il2CppObject*, const MethodInfo*);
			Il2CppObject* bc = reinterpret_cast<fn_t>(mi->methodPointer)(local_game, mi);
			if (eft_api::is_il2cpp_object_likely_valid(bc))
				return bc;
		}
	}

	// Fallback: BaseLocalGame has protected field "BotsController".
	static const char* field_names[] = {
		"BotsController",
		"<BotsController>k__BackingField",
		"_botsController",
	};
	for (const char* fn : field_names)
	{
		if (FieldInfo* f = il2utils::resolve_field(local_game->klass, fn))
		{
			if (f->offset <= 0) continue;
			Il2CppObject* bc = *reinterpret_cast<Il2CppObject**>(
				reinterpret_cast<uintptr_t>(local_game) + f->offset);
			if (eft_api::is_il2cpp_object_likely_valid(bc))
				return bc;
		}
	}
	return nullptr;
}

Il2CppObject* WorldModule::try_get_bot_spawner(Il2CppObject* bots_controller) {
	if (!bots_controller || !bots_controller->klass) return nullptr;
	const MethodInfo* mi = il2utils::resolve_method(
		bots_controller->klass, "GetSpawner", 0);
	if (!mi || !mi->methodPointer) return nullptr;
	using fn_t = Il2CppObject * (*)(Il2CppObject*, const MethodInfo*);
	Il2CppObject* spawner = reinterpret_cast<fn_t>(mi->methodPointer)(bots_controller, mi);
	return eft_api::is_il2cpp_object_likely_valid(spawner) ? spawner : nullptr;
}

Il2CppObject* WorldModule::resolve_cached_spawner() {
	Il2CppObject* local_game = try_get_local_game();
	if (!local_game) return nullptr;
	Il2CppObject* bots_controller = try_get_bots_controller(local_game);
	if (!bots_controller) return nullptr;
	Il2CppObject* spawner = try_get_bot_spawner(bots_controller);
	return (spawner && spawner->klass) ? spawner : nullptr;
}

Il2CppObject* WorldModule::try_create_bot_spawn_params(const int trigger_type) {
	static const Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
	if (!img) return nullptr;

	// Dump: public class BotSpawnParams (global namespace)
	const Il2CppClass* klass = il2utils::resolve_class(img, "", "BotSpawnParams");
	if (!klass) return nullptr;

	// Observe-only: never re-init a class the game has not already initialised.
	// il2cpp_runtime_class_init runs Class::Init, which recursively initialises
	// klass->parent and faults when a parent has been GC-freed to -1 mid-raid.
	// object_new below needs the class initialised (method table and size), so
	// skip and retry later when the game has not done so yet.
	if (!il2cpp::il2cpp_class_initialized(klass))
		return nullptr;
	Il2CppObject* params = il2cpp::il2cpp_object_new(klass);
	if (!params) return nullptr;

	// .ctor()
	if (const MethodInfo* ctor = il2utils::resolve_method(klass, ".ctor", 0))
	{
		if (ctor->methodPointer)
		{
			using ctor_t = void (*)(Il2CppObject*, const MethodInfo*);
			reinterpret_cast<ctor_t>(ctor->methodPointer)(params, ctor);
		}
	}

	// Id_spawn = ""
	if (FieldInfo* id_field = il2utils::resolve_field(klass, "Id_spawn"))
	{
		il2utils::try_write_field(params, id_field, eft_api::cached_string(""));  // ABI-ATTR(D): resolve_field()->offset write — hardened via try_write_field
	}

	// TriggerType: none=0, botEvent=3 (infected)
	if (const MethodInfo* set_tt = il2utils::resolve_method(klass, "set_TriggerType", 1))
	{
		if (set_tt->methodPointer)
		{
			using set_t = void (*)(Il2CppObject*, int, const MethodInfo*);
			reinterpret_cast<set_t>(set_tt->methodPointer)(params, trigger_type, set_tt);
		}
	}
	else if (FieldInfo* tt_field = il2utils::resolve_field(klass, "<TriggerType>k__BackingField"))
	{
		il2utils::try_write_field(params, tt_field, trigger_type);  // ABI-ATTR(D): resolve_field()->offset write — hardened via try_write_field
	}

	return params;
}

bool WorldModule::try_spawn_bot_by_type(const int type_index, int count, int difficulty) {
	if (type_index < 0 || static_cast<size_t>(type_index) >= spawn_bot_type_count_) return false;
	if (count < 1) count = 1;
	if (count > 8) count = 8;
	if (difficulty < 0) difficulty = 0;
	if (difficulty > 3) difficulty = 3;

	const int role = spawn_bot_types_[type_index].role;
	const int trigger = eft_api::is_infected_role(role) ? 3 : 0; // botEvent : none

	Il2CppObject* local_game = try_get_local_game();
	if (!local_game)
	{
		logger::warn("Spawn Bot: LocalGame not found (online/client-only?)");
		return false;
	}

	Il2CppObject* bots_controller = try_get_bots_controller(local_game);
	if (!bots_controller)
	{
		logger::warn("Spawn Bot: BotsController null");
		return false;
	}

	Il2CppObject* spawner = try_get_bot_spawner(bots_controller);
	if (!spawner || !spawner->klass)
	{
		logger::warn("Spawn Bot: GetSpawner failed");
		return false;
	}

	Il2CppObject* params = try_create_bot_spawn_params(trigger);
	if (!params)
	{
		logger::warn("Spawn Bot: BotSpawnParams create failed");
		return false;
	}

	// Task SpawnBotByTypeForce(int count, WildSpawnType botType, BotDifficulty dif, BotSpawnParams spawnParams)
	const MethodInfo* mi = il2utils::resolve_method(
		spawner->klass, "SpawnBotByTypeForce", 4);
	if (!mi || !mi->methodPointer)
	{
		// Walk parents — method is on abstract BotSpawner
		for (Il2CppClass* k = spawner->klass; k && (!mi || !mi->methodPointer); k = k->parent)
		{
			mi = il2utils::resolve_method(k, "SpawnBotByTypeForce", 4);
		}
	}
	if (!mi || !mi->methodPointer)
	{
		logger::warn("SpawnBotByTypeForce not found");
		return false;
	}

	using spawn_fn = void (*)(Il2CppObject*, int, int, int, Il2CppObject*, const MethodInfo*);
	reinterpret_cast<spawn_fn>(mi->methodPointer)(spawner, count, role, difficulty, params, mi);
	return true;
}

const char* WorldModule::role_label(const int type_index) {
	if (type_index < 0 || static_cast<size_t>(type_index) >= spawn_bot_type_count_) return "Unknown";
	return spawn_bot_types_[type_index].label;
}

const char* WorldModule::difficulty_label(const int d) {
	switch (d)
	{
	case 0: return "Easy";
	case 1: return "Normal";
	case 2: return "Hard";
	case 3: return "Impossible";
	default: return "Unknown";
	}
}

float WorldModule::try_unity_time() {
	static const Il2CppImage* img = il2utils::resolve_image("UnityEngine.CoreModule.dll");
	if (!img) return 0.f;
	const Il2CppClass* time_class = il2utils::resolve_class(img, "UnityEngine", "Time");
	if (!time_class) return 0.f;
	const MethodInfo* get_time = il2utils::resolve_method(time_class, "get_time", 0);
	if (!get_time || !get_time->methodPointer) return 0.f;
	return il2utils::bind_method<float (*)(const MethodInfo*)>(get_time)(get_time);
}

void WorldModule::prune_pending_spawns(const ULONGLONG now) {
	std::lock_guard<std::mutex> lock(game_delay_mutex_);
	while (!pending_spawns_.empty() && now - pending_spawns_.front().request_ms > k_pending_max_age_ms)
		pending_spawns_.erase(pending_spawns_.begin());
}

void WorldModule::clear_game_delay_snapshot() {
	std::lock_guard<std::mutex> lock(game_delay_mutex_);
	game_delay_lines_.clear();
	game_bots_delayed_ = 0;
	game_in_spawn_process_ = 0;
	game_wait_count_ = 0;
}

void WorldModule::commit_game_delay_snapshot(
	const bool ok,
	const int wait_count,
	const int bots_delayed,
	const int in_process,
	std::vector<game_delay_entry>&& lines) {
	std::lock_guard<std::mutex> lock(game_delay_mutex_);
	if (!ok)
	{
		++empty_poll_streak_;
		if (empty_poll_streak_ >= 3)
		{
			game_delay_lines_.clear();
			game_bots_delayed_ = 0;
			game_in_spawn_process_ = 0;
			game_wait_count_ = 0;
		}
		return;
	}
	empty_poll_streak_ = 0;
	game_wait_count_ = wait_count;
	game_bots_delayed_ = bots_delayed;
	game_in_spawn_process_ = in_process;
	game_delay_lines_ = std::move(lines);
}

// The game's own delayed-wave queue, read off the live BotSpawner:
//
//   LocalGame -> BotsController -> GetSpawner()
//     -> BotSpawner.SpawnDelaysService     (field, 1.3.0.0.48484: 0x40)
//          -> get_WaitCount()              waves the service is still holding
//          -> get_DelaysModels() -> per ISpawnDelayModel:
//               get_Count() / get_CreatedTime() / ToString() / ZoneName()
//     -> BotSpawner.get_BotsDelayed(), BotSpawner._inSpawnProcess (0x7C)
//
// The split of module/impl/WorldModule into a .cpp (ecc4b2b01) replaced this
// body with a placeholder that cleared the snapshot, so "Show Game Spawn
// Delays" drew an empty box and the checkbox did nothing. This is the body it
// lost, with the field names re-checked against the 1.3.0.0.48484 dump.
//
// Every lookup fails closed and is resolved once per model class, not per
// model: a renamed member leaves the row empty instead of guessing at an
// offset.
void WorldModule::refresh_game_spawn_queue() {
	TA_ZONE_N("world::spawn_queue_poll");

	int wait_count = 0;
	int bots_delayed = 0;
	int in_process = 0;
	std::vector<game_delay_entry> lines;

	// get_or_resolve() returns the weakly-linked BotSpawner, or re-resolves (and
	// re-links) it when the GC collected it -- never a stale recycled pointer.
	Il2CppObject* spawner = cached_spawner_.get_or_resolve();
	if (!spawner || !spawner->klass)
	{
		commit_game_delay_snapshot(false, 0, 0, 0, {});
		return;
	}

	// The counters live on BotSpawner itself: get_BotsDelayed is a public
	// property, _inSpawnProcess a private int field.
	for (Il2CppClass* k = spawner->klass; k; k = k->parent)
	{
		if (const MethodInfo* mi = il2utils::resolve_method(k, "get_BotsDelayed", 0))
		{
			if (mi->methodPointer)
			{
				using fn_t = int (*)(Il2CppObject*, const MethodInfo*);
				bots_delayed = reinterpret_cast<fn_t>(mi->methodPointer)(spawner, mi);
				break;
			}
		}
	}
	if (FieldInfo* f = il2utils::resolve_field(spawner->klass, "_inSpawnProcess"))
	{
		if (f->offset > 0)
			in_process = *reinterpret_cast<int*>(
				reinterpret_cast<uintptr_t>(spawner) + f->offset);
	}

	Il2CppObject* delays_service = nullptr;
	if (FieldInfo* f = il2utils::resolve_field(spawner->klass, "SpawnDelaysService"))
	{
		if (f->offset > 0)
			delays_service = *reinterpret_cast<Il2CppObject**>(
				reinterpret_cast<uintptr_t>(spawner) + f->offset);
	}
	if (!eft_api::is_il2cpp_object_likely_valid(delays_service) || !delays_service->klass)
	{
		// A missing service is a valid "nothing queued" answer, not a failed
		// poll: the counters above are still real.
		commit_game_delay_snapshot(true, 0, bots_delayed, in_process, {});
		return;
	}

	if (const MethodInfo* mi = il2utils::resolve_method(delays_service->klass, "get_WaitCount", 0))
	{
		if (mi->methodPointer)
		{
			using fn_t = int (*)(Il2CppObject*, const MethodInfo*);
			wait_count = reinterpret_cast<fn_t>(mi->methodPointer)(delays_service, mi);
		}
	}

	// get_DelaysModels is a compiler-generated auto-property: its backing field
	// is at 0x28 (dump.cs:247747). The old code called the managed getter and only
	// fell back to a name-resolved field read when that call returned null; one
	// direct field read replaces both paths. delays_service was checked above.
	Il2CppObject* list_obj = *reinterpret_cast<Il2CppObject**>(
		reinterpret_cast<uintptr_t>(delays_service)
		+ game_structs::SpawnDelaysService::delays_models);

	// The list's own size is steadier than WaitCount, which moves while the
	// service is mid-CheckDelays; the two are reconciled below.
	if (eft_api::is_il2cpp_object_likely_valid(list_obj))
	{
		std::vector<Il2CppObject*> models;
		eft_api::append_list_items(list_obj, models, 32);
		const float now_t = try_unity_time();

		// ToString/ZoneName live on SpawnDelayModel<T>, a generic base: resolve
		// through the parents and cache nothing here, because the poll runs at
		// 1 Hz and resolve_method is already memoised per (class, name, arity).
		// (Count/CreatedTime below are direct field reads, not resolves.)
		const auto resolve_mi = [](Il2CppClass* klass, const char* name, int args) -> const MethodInfo* {
			for (Il2CppClass* k = klass; k; k = k->parent)
			{
				if (const MethodInfo* mi = il2utils::resolve_method(k, name, args))
				{
					if (mi->methodPointer) return mi;
				}
			}
			return nullptr;
		};

		int sum_counts = 0;
		for (Il2CppObject* model : models)
		{
			if (!model || !model->klass) continue;

			game_delay_entry entry{};

			// get_Count / get_CreatedTime are pure field returns on the generic
			// base (PDB: mov eax,[rcx+20h] / movss xmm0,[rcx+34h]): read the
			// fields directly. model was null/klass-checked above; base-class
			// offsets are inheritance-fixed across instantiations.
			entry.count = *reinterpret_cast<const int*>(
				reinterpret_cast<uintptr_t>(model)
				+ game_structs::SpawnDelayModel::count);
			sum_counts += (entry.count > 0 ? entry.count : 1);

			entry.created_time = *reinterpret_cast<const float*>(
				reinterpret_cast<uintptr_t>(model)
				+ game_structs::SpawnDelayModel::created_time);
			if (now_t > 0.f && entry.created_time > 0.f)
				entry.waited_s = (std::max)(0.f, now_t - entry.created_time);

			// ToString() is the game's own one-line summary (role, zone, count);
			// ZoneName() is only the fallback for a class that lacks it.
			if (const MethodInfo* mi = resolve_mi(model->klass, "ToString", 0))
			{
				using fn_t = Il2CppString* (*)(Il2CppObject*, const MethodInfo*);
				if (Il2CppString* s = reinterpret_cast<fn_t>(mi->methodPointer)(model, mi))
					entry.text = eft_api::to_display_utf8(il2utils::conv_wstring(s));
			}
			if (entry.text.empty())
			{
				std::string zone;
				if (const MethodInfo* mi = resolve_mi(model->klass, "ZoneName", 0))
				{
					using fn_t = Il2CppString* (*)(Il2CppObject*, const MethodInfo*);
					if (Il2CppString* s = reinterpret_cast<fn_t>(mi->methodPointer)(model, mi))
						zone = eft_api::to_display_utf8(il2utils::conv_wstring(s));
				}
				entry.text = "x" + std::to_string(entry.count > 0 ? entry.count : 1);
				if (!zone.empty())
					entry.text += " @" + zone;
			}

			// The card is a fixed-width child; one pathological ToString must not
			// decide the window's width.
			if (entry.text.size() > 96)
				entry.text = entry.text.substr(0, 93) + "...";

			lines.push_back(std::move(entry));
		}

		// WaitCount can spike while CheckDelays rebuilds its lists; when it
		// disagrees with the models by 3x either way, the models are what the
		// card can actually show, so they win.
		if (sum_counts > 0
			&& (wait_count == 0 || wait_count > sum_counts * 3 || wait_count < sum_counts / 3))
			wait_count = sum_counts;
		else if (wait_count == 0 && !lines.empty())
			wait_count = sum_counts > 0 ? sum_counts : static_cast<int>(lines.size());
	}

	commit_game_delay_snapshot(true, wait_count, bots_delayed, in_process, std::move(lines));
}

void WorldModule::draw_spawn_queue_info() {
	// Render thread. Take a copy under the lock and draw outside it: the poll
	// runs on the game thread and replaces these vectors once a second.
	std::vector<pending_spawn_entry> pending;
	std::vector<game_delay_entry> lines;
	int wait_count = 0;
	int bots_delayed = 0;
	int in_process = 0;
	{
		std::lock_guard<std::mutex> lock(game_delay_mutex_);
		pending = pending_spawns_;
		lines = game_delay_lines_;
		wait_count = game_wait_count_;
		bots_delayed = game_bots_delayed_;
		in_process = game_in_spawn_process_;
	}

	ImGui::Dummy(ImVec2(0, 4.f));
	ImGui::Separator();

	const float wrap_w = ImGui::GetContentRegionAvail().x;
	if (wrap_w < 1.f) return;

	// Scrollable box so long ToString() lines don't blow the menu width/height.
	const float child_h = ImGui::GetTextLineHeightWithSpacing() * 14.f;
	ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + wrap_w - 8.f);
	ImGui::BeginChild("##spawn_queues_child", ImVec2(wrap_w, child_h), true);

	ImGui::TextUnformatted(i18n::tr("spawn_queues_title").c_str());

	// --- our requests ---
	ImGui::TextColored(ImVec4(0.75f, 0.9f, 1.f, 1.f),
		i18n::tr("spawn_requested_ours_fmt").c_str(), static_cast<int>(pending.size()));
	ImGui::TextDisabled(i18n::tr("drops_after_fmt").c_str(),
		static_cast<int>(k_pending_max_age_ms / 1000ull));
	if (pending.empty())
	{
		ImGui::TextDisabled(i18n::tr("none_label").c_str());
	}
	else
	{
		const ULONGLONG now = GetTickCount64();
		const int show = (std::min)(static_cast<int>(pending.size()), 12);
		for (int i = static_cast<int>(pending.size()) - show; i < static_cast<int>(pending.size()); ++i)
		{
			const auto& entry = pending[static_cast<size_t>(i)];
			const int age_s = static_cast<int>((now - entry.request_ms) / 1000ull);
			ImGui::TextWrapped("\u2022 %s x%d [%s]  %ds ago",
				entry.label.c_str(), entry.count, difficulty_label(entry.difficulty), age_s);
		}
	}

	// --- the game's delayed-wave queue (optional) ---
	if (show_game_delayed->get_value())
	{
		ImGui::Dummy(ImVec2(0, 4.f));
		ImGui::TextColored(ImVec4(1.f, 0.85f, 0.45f, 1.f), "%s",
			i18n::tr("spawn_game_delayed_label").c_str());
		ImGui::TextWrapped("wait=%d  botsDelayed=%d  inProcess=%d",
			wait_count, bots_delayed, in_process);

		if (lines.empty())
		{
			ImGui::TextDisabled(i18n::tr("spawn_game_delayed_empty").c_str());
		}
		else
		{
			const int show = (std::min)(static_cast<int>(lines.size()), 12);
			for (int i = 0; i < show; ++i)
			{
				const auto& entry = lines[static_cast<size_t>(i)];
				if (entry.waited_s > 0.05f)
					ImGui::TextWrapped("%s  waited %.0fs", entry.text.c_str(), entry.waited_s);
				else
					ImGui::TextWrapped("%s", entry.text.c_str());
			}
		}
		ImGui::TextDisabled(i18n::tr("no_exact_eta").c_str());
	}

	ImGui::EndChild();
	ImGui::PopTextWrapPos();
}
