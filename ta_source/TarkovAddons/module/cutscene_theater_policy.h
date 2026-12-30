#pragma once

namespace cutscene_theater {

    // Whether a bank entry belongs in CutsceneTheaterModule's AUTOMATIC raid-start
    // intro. A timeline already bound to a scene HandlerStartCutscene trigger
    // (e.g. Icebreaker's rally_point_cutscene -> Icebreaker_1) is started by that
    // zone trigger when the player reaches it, so playing it at raid start shows
    // the same cutscene twice. Manual play / play-sequence clicks pass
    // is_auto_intro=false and are unaffected.
    [[nodiscard]] constexpr bool should_auto_play_intro_entry(bool ends_raid,
        bool bound_to_scene_trigger) {
        return !ends_raid && !bound_to_scene_trigger;
    }

} // namespace cutscene_theater
