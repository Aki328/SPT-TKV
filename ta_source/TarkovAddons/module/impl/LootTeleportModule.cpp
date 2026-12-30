#include "common.h"
#include "LootTeleportModule.h"

LootTeleportModule::LootTeleportModule(WorldModule* world) : Module("Loot Teleporter", Teleport, "loot_tp_sec"), world_(world),
loot_selected_item_(conf(new ItemSearchValue("ltp_item_search_txt", nullptr, /*hide_quest_items=*/true, /*multi=*/true))),
loot_category_filter_(conf(new SelectValue(0, {
												  "loot_category_all_sel",
												  "loot_category_valuables_sel",
												  "loot_category_barter_sel",
												  "loot_category_medical_sel",
												  "loot_category_food_sel",
												  "loot_category_ammo_sel",
												  "loot_category_weapons_sel",
												  "loot_category_armor_sel",
												  "loot_category_keys_sel",
	},
	"ltp_category_sel"))),
	loot_handbook_category_(conf(new HandbookCategorySelectValue("ltp_handbook_category_sel"))),
	// THE SIDEQUEST PICKER: the player's own quests that name items, by name.
	loot_sidequest_(conf(new SidequestSelectValue("ltp_sidequest_sel"))),
	loot_wl_filter_(conf(new SelectValue(0, {
													 "ltp_wlgroup_all_sel",
													 "ltp_wlgroup_quests_sel",
													 "ltp_wlgroup_hideout_sel",
													 "ltp_wlgroup_trading_sel",
													 "ltp_wlgroup_equipment_sel",
													 "ltp_wlgroup_other_sel",
		},
		"ltp_wlgroup_sel"))),
	// THE QUEST BUTTON CARRIES NO HANDBOOK SCOPE, and that is the fix for "the
	// quest teleport stops working after some time". It used to hand the
	// dropdown's label to the press so the report could name the restriction --
	// a diagnosis of the defect rather than a cure. The composition is gone from
	// the predicate now (item_categories.h case 1), so there is no scope to name:
	// a quest press moves every active quest item in the raid, whatever the
	// dropdown happens to be showing.
		teleport_quest_loot_(conf(new CountedActionRowValue([this] {
	if (world_) world_->loot_to_me_impl(1);
			},
			"loot_tp_quest_btn", [this] {
				return world_->get_loot_teleport_preview_count(1);
			}))),
	teleport_category_loot_(conf(new CountedActionRowValue([this] {
	if (world_) world_->loot_to_me_impl(4);
		},
		"loot_tp_category_btn", [this] {
			return world_->get_loot_teleport_preview_count(4);
		}))),
	// The HANDBOOK CATEGORY button: filter 6, the game's own 90 categories.
	//
	// IT hands its label to the press, because filter 6 is now the ONLY filter
	// the handbook dropdown restricts -- the quest filter used to compose with it
	// as well, and that silent combination is what made a leftover category look
	// like a broken quest teleport.
	teleport_hbcat_loot_(conf(new CountedActionRowValue([this] {
	if (world_) world_->loot_to_me_impl(6, loot_handbook_category_->get_selected_label());
		},
		"loot_tp_hbcat_btn", [this] {
			return world_->get_loot_teleport_preview_count(6);
		}))),
	// THE SIDEQUEST button: filter 7, the items of ONE picked sidequest.
	//
	// Filter 1 is every quest item in the raid; this is the one the player
	// chose by name, so chasing one sidequest does not drag the other thirty
	// in with it.
	teleport_sidequest_loot_(conf(new CountedActionRowValue([this] {
	if (world_) world_->loot_to_me_impl(7);
		},
		"loot_tp_sidequest_btn", [this] {
			return world_->get_loot_teleport_preview_count(7);
		}))),
	teleport_wishlist_loot_(conf(new CountedActionRowValue([this] {
	if (world_) world_->loot_to_me_impl(5);
		},
		"loot_tp_wishlist_btn", [this] {
			return world_->get_loot_teleport_preview_count(5);
		}))),
	teleport_selected_loot_(conf(new CountedActionRowValue([this] {
	if (world_) world_->loot_to_me_impl(3);
		},
		"loot_tp_selected_btn", [this] {
			return world_->get_loot_teleport_preview_count(3);
		}))) {
	if (!world_) return;
	world_->loot_circle_radius->set_hidden_in_owner_menu(true);
	world_->loot_height_offset->set_hidden_in_owner_menu(true);
	world_->loot_to_me->set_hidden_in_owner_menu(true);
	world_->loot_tp_from_containers->set_hidden_in_owner_menu(true);
	world_->loot_tp_container_cap->set_hidden_in_owner_menu(true);
	world_->set_loot_teleport_filter_matcher(
		[this](int filter, const std::string& id, const std::string& name,
			bool is_quest, Il2CppObject* player) {
				return matches_filter(filter, id, name, is_quest, player);
		});
	// Own settings are drawn manually in draw_menu_extra; keep them out of the
	// automatic card value list so they don't render twice. The four ActionRowValue
	// buttons belong to this list too -- they are conf()-registered, so menu.cpp's
	// apply() would draw them a second time under an identical ImGui ID (the label
	// is "tr(name)##module", and both draws use the same module).
	loot_selected_item_->set_hidden_in_owner_menu(true);
	loot_category_filter_->set_hidden_in_owner_menu(true);
	loot_wl_filter_->set_hidden_in_owner_menu(true);
	// The HANDBOOK CATEGORY control, drawn by hand below because it needs its
	// options rebuilt first, and hidden from the automatic pass for the same reason
	// every other control on this card is: menu.cpp's apply() would draw it a
	// SECOND time in the same frame under the same ImGui ID.
	loot_handbook_category_->set_hidden_in_owner_menu(true);
	// The SIDEQUEST picker, drawn by hand for the same reason the handbook
	// category's is: its options come from the quest book, which is published
	// by the quest source, and the automatic pass would draw it twice.
	loot_sidequest_->set_hidden_in_owner_menu(true);
	teleport_sidequest_loot_->set_hidden_in_owner_menu(true);
	teleport_quest_loot_->set_hidden_in_owner_menu(true);
	teleport_category_loot_->set_hidden_in_owner_menu(true);
	teleport_wishlist_loot_->set_hidden_in_owner_menu(true);
	teleport_selected_loot_->set_hidden_in_owner_menu(true);
	teleport_hbcat_loot_->set_hidden_in_owner_menu(true);
}





[[nodiscard]] bool LootTeleportModule::draw_menu_extra_before_values() const { return true; }

void LootTeleportModule::draw_menu_extra() {
	if (!world_) return;
	imgui_addons::status_line("Teleport preview (loose loot)", true);
	imgui_addons::status_line("All loot: " + std::to_string(world_->get_loot_teleport_preview_count(0)));
	imgui_addons::status_line("By-name loot: " + std::to_string(world_->get_loot_teleport_preview_count(3)));
	// The quest preview is the plain count now: filter 1 no longer composes with
	// the handbook dropdown, so a leftover category cannot narrow it and there is
	// no restriction to explain. The marker moved to the handbook line below,
	// which is the one line the dropdown now shapes.
	imgui_addons::status_line("Quest item loot: " + std::to_string(world_->get_loot_teleport_preview_count(1)));
	imgui_addons::status_line("Category loot: " + std::to_string(world_->get_loot_teleport_preview_count(4)));
	imgui_addons::status_line("Wishlist loot: " + std::to_string(world_->get_loot_teleport_preview_count(5)));
	// The handbook preview names its scope because THAT is the filter the
	// dropdown restricts; the label is printed beside the count so "0" is never
	// an unexplained zero.
	{
		const std::string scope = loot_handbook_category_->get_selected_label();
		imgui_addons::status_line("Handbook category loot: "
			+ std::to_string(world_->get_loot_teleport_preview_count(6))
			+ (scope.empty() ? std::string{} : "  [scoped: " + scope + "]"));
	}
	imgui_addons::status_line("Sidequest loot: " + std::to_string(world_->get_loot_teleport_preview_count(7)));
	ImGui::Separator();

	// Item-selection controls. 0=All, 1=Quest, 4=Category, 5=Wishlist, 3=By-name
	// (see matches_filter). Option 2 was the combined category-or-wishlist choice and
	// is gone: it is what made a category-only teleport pull wishlist items too.
	imgui_addons::status_line("Item selection", true);
	// THE COUNTS RIDE THE BUTTONS, because this card is long enough that the
	// preview lines above are usually scrolled out of view -- so the number
	// that says whether a press will do anything was, in practice, the one
	// number the player could not see. Each button was BOUND in the constructor
	// to the preview count for the filter it presses, and reads it when its
	// label is composed, so nothing here has to keep them in step.
	// The preview counts LOOSE loot (the block above says so); items inside
	// containers are moved only by the containers checkbox and are reported
	// after the press, not promised here.
	teleport_quest_loot_->draw();
	ImGui::Separator();
	loot_selected_item_->draw();
	teleport_selected_loot_->draw();
	ImGui::Separator();
	loot_category_filter_->draw();
	teleport_category_loot_->draw();
	ImGui::Separator();
	// THE HANDBOOK CATEGORY axis: the game's own 90 categories, against the
	// template-class taxonomy above. Its options come from the handbook, so the
	// list is rebuilt here -- the same rebuild the ESP card does, because both
	// read the same published table.
	loot_handbook_category_->rebuild_labels();
	loot_handbook_category_->draw();
	teleport_hbcat_loot_->draw();
	ImGui::Separator();
	// THE SIDEQUEST AXIS: the player's own quests that name items, by name.
	//
	// Its options are the quest book's quests and the quest TARGET table's
	// item lists, so both are published by the quest source -- the same walk
	// that reads every quest's id and status.
	// Greyed out while the quest book has not been read: a control with
	// nothing in it should look like that rather than like a broken one.
	loot_sidequest_->set_disabled(loot_sidequest_->is_empty());
	loot_sidequest_->draw();
	teleport_sidequest_loot_->draw();
	ImGui::Separator();
	loot_wl_filter_->draw();
	teleport_wishlist_loot_->draw();
	ImGui::Separator();
	world_->loot_to_me->draw();
	ImGui::Separator();

	// Where the teleported loot lands. These two sliders were hidden with no
	// card of their own to go to, so the ring radius and the height offset
	// -- which the batcher really does read (WorldModule.cpp:1954, :2177) --
	// were settings nobody could change.
	imgui_addons::status_line("Placement", true);
	world_->loot_circle_radius->draw();
	world_->loot_height_offset->draw();
	ImGui::Separator();

	// Containers get their own block rather than being folded into the four buttons
	// above, because this is the only branch of the card that mutates container
	// inventories instead of moving a transform. It is off by default for that reason,
	// and the cap is the difference between a hitch and a stall on a map holding
	// thousands of container items.
	//
	// THE SAME SWITCH COVERS ENEMY BODIES. Worn gear -- weapons, rigs, armour,
	// headwear -- is inventory state exactly like a crate's contents, so "the rig on
	// that scav" is behind this checkbox and not behind the loose-loot buttons. The
	// report names corpses separately from boxes so the two populations stay
	// distinguishable.
	//
	// A CONTAINER THAT MATCHES COMES OUT WHOLE. The walks are outermost-first: a rig
	// the filter names is taken with everything still inside it and the body keeps
	// the rest, where a filter naming one magazine takes that magazine out of the
	// rig. Under "all loot" that means top-most containers and bodies that are not
	// stripped item by item.
	//
	// The report line is what the last press actually did, straight out of
	// WorldModule's counters. There is no live preview for containers, and that is
	// deliberate: a preview would need the same scene-wide FindObjectsOfType plus a
	// per-item matcher pass that the loose-loot preview already costs 500 ms of, and
	// `matches_filter` above is not cheap per call -- it classifies the template, the
	// wishlist group and the loot kind and re-reads the multi-select every time. The
	// reverted version did exactly that every 500 ms across 733 containers.
	imgui_addons::status_line("Containers", true);
	world_->loot_tp_from_containers->draw();
	world_->loot_tp_container_cap->draw();
	imgui_addons::status_line(world_->get_loot_tp_container_report());
}

item_categories::loot LootTeleportModule::loot_kind_for_template(const std::string& template_id) const {
	return game_items::loot_kind_by_id(template_id);
}

void LootTeleportModule::clear_runtime_cache() {
	wishlist_sets_ = {};
	wishlist_sets_refresh_ms_ = 0;
}

void LootTeleportModule::ensure_wishlist_sets(Il2CppObject* profile, const bool force) {
	// Raid generation, ahead of the ready check. A new raid is a new Profile, so
	// sets built for the previous one are stale and `ready` would skip the rebuild
	// forever -- which is what "wishlist groups build only once" was: the card has
	// no EspModule dependency, so it never saw reset_raid_context() clear the sets.
	const long long raid_ms = eft_api::exfil_raid_started_ms().load(std::memory_order_relaxed);
	if (raid_ms != wishlist_sets_raid_ms_) {
		wishlist_sets_ = {};
		wishlist_sets_raid_ms_ = raid_ms;
	}
	if (wishlist_sets_.ready && !force)
		return;
	eft_api::refresh_wishlist_filter_sets(profile, wishlist_sets_);
	// Route hideout upgrade requirements into the hideout wishlist group, so
	// "Teleport Wishlist" (filter 5, hideout group) picks them up even when the
	// game's own Profile.WishlistManager does not list them.
	//
	// REFRESHED HERE, not just consumed. Until 2026-10-19 this card read a set that
	// only the hideout CARD wrote, on the hideout card's clock -- so the hideout half
	// of filter 5 was empty for the whole of every raid, and pressing it here did
	// nothing. The requirements do not change because a raid started; only this
	// reader's willingness to re-read did. Same call as EspModule's.
	production_panel_probe::refresh_hideout_required_item_ids(
		eft_api::g_hideout_required_item_ids, /*force=*/false, /*precollected=*/nullptr,
		&eft_api::g_hideout_required_item_counts);
	for (const auto& id : eft_api::g_hideout_required_item_ids)
		wishlist_sets_.add(id, item_categories::wishlist_group::hideout);
	wishlist_sets_refresh_ms_ = GetTickCount64();
}

item_categories::kind LootTeleportModule::classify_template(const std::string& template_id) const {
	return item_categories::classify_id(template_id, wishlist_sets_);
}

item_categories::wishlist_mask LootTeleportModule::wishlist_mask() const {
	// loot_wl_filter_ SelectValue indices:
	//   0 = All (admit all groups -> return 0 mask)
	//   1 = Quests   -> wishlist_group::quests (0)
	//   2 = Hideout  -> wishlist_group::hideout (1)
	//   3 = Trading  -> wishlist_group::trading (2)
	//   4 = Equipment-> wishlist_group::equipment (3)
	//   5 = Other    -> wishlist_group::other (4)
	const auto idx = loot_wl_filter_->get_value();
	if (idx == 0) return 0;
	return item_categories::group_bit(static_cast<item_categories::wishlist_group>(idx - 1));
}

bool LootTeleportModule::matches_filter(const int filter, const std::string& template_id,
	std::string name, const bool is_quest, Il2CppObject* local_player) {
	(void)name; // the shared predicate does not match on the display name

	// THE DEV/TEST REFUSAL, and it is before the shared predicate on purpose: it
	// has to hold for EVERY filter option, including 0 ("all loot"). A developer
	// template is not loot the game hands out -- some of it is flagged by the
	// server -- and moving one into the player's hands is the same ban risk as
	// spawning it, which is why the spawn path refuses it too. The markers and
	// the evidence for each are in module/dev_items.h.
	if (game_items::is_dev_item_id(template_id)) return false;

	// The predicate itself is item_categories::matches_teleport_filter, shared with
	// EspModule::matches_loot_teleport_filter. The two were verbatim copies and had
	// already drifted once -- this half had been moved onto the class taxonomy while
	// the other still substring-matched -- so the duplication was not neutral.
	//
	// What stays here is what genuinely differs per module: which ConfigValues to
	// read (ltp_* keys, deliberately not shared with the ESP card's loot_*), and the
	// lazy wishlist refresh, which needs a live Il2CppObject*.
	//
	// Deliberate difference from the ESP draw path: this card picks ONE filter
	// option, so each option decides alone -- option 2 asks category OR wishlist,
	// never "is this the selected item too". The ESP draw path
	// (EspModule::loot_ui_filter_allowed) has two independent checkboxes and applies
	// the "selected items only" gate BEFORE the category gate, so with both on it
	// shows only the selected item if it is in the category. Different UI shape,
	// different answer; not a drift.
	// Refresh the wishlist sets for every filter that READS them, not just the old
	// option 2. Option 2 was removed from this card (the combined category-or-wishlist
	// choice), so gating on it meant the sets were never built at all -- and filter 5,
	// the "Teleport Wishlist Loot" button, reads wl_group off them. Cases 2 and 5 are
	// the only two that consult the wishlist half of the shared predicate.
	if ((filter == 2 || filter == 5) && local_player && !wishlist_sets_.ready)
	{
		// get_Profile is a pure field return (`mov rax,[rcx+0AB0h]; ret`):
		// read Player._profile directly. local_player was checked above.
		Il2CppObject* profile_obj = *reinterpret_cast<Il2CppObject**>(
			reinterpret_cast<uintptr_t>(local_player)
			+ game_structs::Player::profile);
		if (profile_obj)
			ensure_wishlist_sets(profile_obj);
	}

	const std::string& selected = loot_selected_item_->get_selected_id();
	item_categories::teleport_filter_input in;
	in.is_quest = is_quest;
	in.wishlist = classify_template(template_id);
	in.wl_group = item_categories::classify_group(template_id, wishlist_sets_);
	in.wl_mask = wishlist_mask();
	in.category_kind = loot_kind_for_template(template_id);
	in.category = loot_category_filter_->get_value();
	in.selected_id = selected.c_str();
	// Multi-select: the query selects every id it matched, so "Teleport Selected
	// Loot" moves all of them. The click is kept as a single pick for a box that
	// wants one, but this card no longer depends on it -- which is the fix for
	// "it can only choose one from the list".
	if (loot_selected_item_->is_multi())
		in.selected_ids = loot_selected_item_->get_matched_ids();
	in.template_id = template_id.c_str();
	// This card TELEPORTS what it matches; the ESP card only labels it. The two
	// want opposite answers to "an item whose class the taxonomy does not
	// recognise", and the shared predicate carries the difference as an explicit
	// opt-in so it cannot drift back into one shared rule. Measured 2026-10-11 on
	// the live db: 989 of 6001 entries are unmapped (24 of 124 classes), so under
	// the permissive rule one in six loot items matched EVERY category the user
	// picked -- which is how "Teleport Category Loot To Me" came to pull
	// wishlist items along with it. Strict here; ESP keeps the default.
	in.allow_unknown_category = item_categories::kTeleportCategoryAllowsUnknown;
	// THE HANDBOOK AXIS: the selected category id and the item's own.
	//
	// The item's category comes from the game's handbook table -- the same table the
	// dropdown's options come from -- so the two cannot disagree about what an
	// "Instruments" item is.
	//
	// A CATEGORY the user has not picked still filters here, and that is the point
	// of the axis: the teleporter moves what the category says, not what the
	// template class says. An item the handbook does not know is not in the
	// selected category.
	//
	// IT IS POPULATED FOR EVERY FILTER, not just filter 6, because the QUEST
	// filter composes with it: "the quest items, from this handbook category" is a
	// question a player asks, and filter 1 answered it with "every quest item in
	// every category".
	//
	// The string is KEPT ALIVE, and that is the whole reason it is declared HERE
	// rather than inside a block: get_selected_id() returns by value, so a
	// `get_selected_id().c_str()` would leave `in` holding a pointer into a
	// destroyed temporary -- and a local in an inner block dies BEFORE the
	// predicate reads it, which is exactly what the first version did. The
	// pointer dangled into the call.
	const std::string& hb_selected = loot_handbook_category_->get_selected_id();
	in.handbook_category = hb_selected.c_str();
	in.item_handbook_category = eft_api::handbook_category_of(template_id);
	// THE SIDEQUEST AXIS: the picked quest's items, as the set the predicate
	// reads.
	//
	// The set is resolved by the PICKER, when the selection changes, and
	// published whole -- the predicate runs once per loot item on the game
	// thread, and resolving a quest's ids on every one of them would be a
	// table lookup per item.
	//
	// It is the SHARED selection, so the teleporter and the ESP card always
	// act on the same quest: a button that moves nothing because a picker on
	// another card was left empty is the failure this avoids.
	in.sidequest_ids = loot_sidequest_->get_selected_ids();
	in.is_active_quest_item = eft_api::is_active_quest_item_id(template_id);
	return item_categories::matches_teleport_filter(filter, in);
}

BotControlModule::BotControlModule(WorldModule* world) : Module("Bot Controls", BotSpawner, "bot_tp_sec"), world_(world) {
	if (!world_) return;
	ConfigValue* values[] = {
		world_->section_bot_tp_,
		world_->kill_all,
		world_->tp_all,
		world_->tp_one_mode,
		world_->tp_one,
		world_->tp_scav,
		world_->tp_boss,
		world_->tp_guard,
		world_->tp_cultist,
		world_->tp_raider,
		world_->tp_rogue,
		world_->tp_defector,
		world_->tp_black_division,
		world_->tp_pmc,
		world_->tp_infected,
	};
	for (ConfigValue* value : values)
		value->set_hidden_in_owner_menu(true);
}





void BotControlModule::draw_menu_extra() {
	if (!world_) return;
	// The list the constructor hides and the list this draws were the same
	// list minus two entries: tp_one_mode and tp_one. Both were hidden and
	// drawn nowhere, so "teleport one bot" -- the mode dropdown and the
	// button that uses it -- was a live feature (WorldModule.cpp:1216 reads
	// the mode) with no way to reach it.
	ConfigValue* values[] = {
		world_->section_bot_tp_,
		world_->kill_all,
		world_->tp_all,
		world_->tp_one_mode,
		world_->tp_one,
		world_->tp_scav,
		world_->tp_boss,
		world_->tp_guard,
		world_->tp_cultist,
		world_->tp_raider,
		world_->tp_rogue,
		world_->tp_defector,
		world_->tp_black_division,
		world_->tp_pmc,
		world_->tp_infected,
	};
	// Teleport All's label carries THE COUNT THE ROLE FILTERS SELECT, not the
	// raid's population: the same walk tp_all_players runs. The button owns
	// that binding (WorldModule's constructor), so the card draws it like any
	// other value. Kill All has no role filter and no count.
	for (ConfigValue* value : values)
		value->draw();
}
