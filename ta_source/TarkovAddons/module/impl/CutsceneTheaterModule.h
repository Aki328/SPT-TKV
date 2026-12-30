#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <imgui.h>

#include "../../config/ActionRowValue.h"
#include "../../config/CheckboxValue.h"
#include "../../config/CountedActionRowValue.h"
#include "../../config/InfoDrawValue.h"
#include "../../config/SelectValue.h"
#include "../Module.h"
#include "../ModuleCategory.h"
#include "../cutscene_api.h"
#include "../cutscene_theater_policy.h"

// Starts one of the MAP'S OWN cutscenes on demand, in the only world where the
// DLL may pretend to be the server: a local/offline raid.
//
// Everything the cutscene needs is already on disk -- the bank in the map
// scene, the TimelineAsset it points at, the directors, the subtitles. What the
// server normally supplies is the START (a CutSceneStartEvent carrying the id
// and the player list), so this module supplies exactly that and calls the same
// CutscenesServerController.StartCutscene the game uses. On a live raid that
// would be a client impersonating the authority, so there the module refuses
// and says why in the log: the gate is the point, not a limitation.
//
// PLAYBACK IS A QUEUE, not a single shot. The bank is authored in the order the
// raid plays its cutscenes (on Terminal: Final_trkv_1 at raid start, then
// Final_trkv_2, then the mutually exclusive Final_trkv_evac_* endings), and the
// END actions of entry N are what restore the camera and hand the map to entry
// N+1. Starting an arbitrary entry alone therefore skips that handover -- which
// is why the intro button plays the leading run of the bank in order, stopping
// before the first raid-ending entry (every ending carries `exit_survived` or
// `start_ending_subtitles`, and an ending is not something to chain into).
//
// The screen also has to come back. A bank entry's end actions include
// CutsceneActionOutBlackScreen, which paints EFT.UI.PreloaderUI's
// `_overlapBlackImage` opaque and then fades it out; when that fade does not
// complete the overlay stays at alpha 1 and the raid is black. Once an entry
// finishes, the module therefore waits out the intended fade, resets the
// overlay through the same PreloaderUI if it is still there, and re-measures a
// bounded number of times (the fade coroutine can re-paint what was cleared).
// A queued next entry is not started until that clear has run: starting it
// into the fade cancels the fade and leaves the screen black for the rest of
// the sequence (measured on Terminal 2026-11-22).
class CutsceneTheaterModule : public Module
{
  public:
    CutsceneTheaterModule();

    void gameworld_update(const Il2CppClass *game_world_class, Il2CppObjectInstance game_world,
        Il2CppObjectInstance main_player) override;
    void init() override;

    void prepare_menu_draw() override;

    // The settings box, not the module, is what the user sees always (the card
    // renders through apply_all); this only stops the hook paths. A playback
    // already under way stays active so its end-of-entry handover and the
    // black-overlay recovery still get their clock.
    [[nodiscard]] bool is_active() const override;

  private:
    CheckboxValue *enabled_;
    SelectValue *cutscene_select_;
    CountedActionRowValue *play_button_;
    CountedActionRowValue *play_sequence_button_;
    InfoDrawValue *status_info_;

    Il2CppObject *world_ = nullptr;
    Il2CppObject *client_ = nullptr;
    Il2CppObject *server_ = nullptr;
    Il2CppObject *bank_filled_ = nullptr;
    // Stable world identity. The raw GameWorld pointer is measured unstable
    // between frames (see ChamsModule::last_seen_world_epoch_ and
    // common_hooks.cpp::refresh_live_game_state), so a world change is detected
    // by this epoch instead -- it moves only on the boundaries that actually
    // replace a scene. Reset to 0 with the rest of the raid state in reset_raid.
    unsigned long long world_epoch_ = 0;

    bool ready_ = false;
    bool busy_ = false;
    bool api_ready_ = false;
    bool play_requested_ = false;
    bool play_sequence_requested_ = false;
    int available_ = 0;
    int sequence_length_ = 0;

    cutscene_api::methods methods_{};
    std::vector<std::string> ids_;
    std::vector<const char *> option_ptrs_;
    std::string last_reason_;

    // idle -> starting (StartCutscene returned) -> playing (the controller
    // reports the entry) -> advancing (it ended; wait out the end fade AND the
    // overlay clear) -> starting again while the queue has entries, else idle.
    enum class playback { idle, starting, playing, advancing };

    playback playback_ = playback::idle;
    std::vector<std::string> queue_;
    std::string current_id_;
    bool current_ends_raid_ = false;
    // Wall-clock deadlines (steady_clock ms, 0 = unscheduled). Frame counts
    // understate every gap the raid's update cadence actually produces.
    std::uint64_t start_grace_due_ms_ = 0;
    std::uint64_t advance_due_ms_ = 0;
    std::uint64_t unblack_due_ms_ = 0;
    // One mid-playback state sample per world: at the entry's start the alpha
    // reading is a product of the game's own fade, and at its end the overlay
    // may already be re-rendered. Six seconds in is the only moment the state
    // line describes the cutscene itself.
    std::uint64_t sample_due_ms_ = 0;
    int unblack_attempts_ = 0;
    bool skip_prompt_missing_logged_ = false;
    bool skip_issued_ = false;
    // The raid's intro plays itself once per world (see gameworld_update); a
    // refused start is retried a bounded number of times before this latches.
    bool intro_auto_done_ = false;
    int intro_auto_attempts_ = 0;
    std::uint64_t intro_auto_due_ms_ = 0;
    // Bank cutscene ids that a scene HandlerStartCutscene trigger already starts
    // when the player reaches its zone (Icebreaker_1 on rally_point_cutscene).
    // Re-resolved on each automatic-intro attempt so a late-loading trigger is seen.
    std::vector<std::string> trigger_cutscene_ids_;
    // The bank's rig lists are filled once per world, with a few retries while
    // the scene that owns the GameObjects is still loading.
    int rig_attempts_ = 0;
    std::uint64_t rig_due_ms_ = 0;

    void reset_raid();
    void refuse(const std::string &reason);
    void fill_options(Il2CppObject *bank, int count);
    void clear_options();
    void reset_playback();

    void discover_trigger_cutscenes();
    bool has_scene_trigger_cutscene(const std::string &id) const;
    std::vector<std::string> build_queue(Il2CppObject *bank, int first_index,
        bool auto_intro = false);
    void begin_playback(Il2CppObject *client, Il2CppObject *server, Il2CppObject *bank,
        Il2CppObject *main_player, std::vector<std::string> queue, const char *why);
    bool start_entry(Il2CppObject *client, Il2CppObject *server, Il2CppObject *bank,
        Il2CppObject *main_player, const std::string &id);
    void finish_entry();
    void advance_playback(Il2CppObject *client, Il2CppObject *server, Il2CppObject *bank,
        Il2CppObject *main_player);
    // Shows the game's own hold-to-skip prompt for the entry this module started,
    // and hands a completed hold to the SERVER's end path so the entry's END
    // actions, DamageCoeff restore and black-screen fade-in still run in order.
    void poll_skip(Il2CppObject *client, Il2CppObject *server);
    bool register_for_entry(Il2CppObject *client, const cutscene_api::timeline_data &entry);
    // Returns the overlay's alpha after the reset (0 = cleared), or -1 when
    // there is no PreloaderUI/overlay to measure -- the retry loop treats that
    // as "nothing left to do", never as success.
    float clear_black_screen();
    void draw_status() const;
};
