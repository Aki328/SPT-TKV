#pragma once
#include <atomic>

#include "CheckboxValue.h"

// ---------------------------------------------------------------------------
// A CheckboxValue that ALSO publishes its value into an atomic the caller owns.
//
// WHY IT EXISTS
//
// A CheckboxValue's value_ is a plain bool. It is written on the RENDER thread
// -- the menu draws it, the hotkey path writes it, the config loader writes
// it -- and a feature that hangs a HOOK off it reads it on the GAME thread.
// A plain bool shared across two threads is a data race, and the write and
// the read are genuinely different threads here (see module/game_state.h for
// the same argument about is_in_raid).
//
// The atomic is the channel. It belongs to the CALLER, because the caller is
// the module whose hook reads it, and a shared static here would be one more
// piece of global state that two modules could both write.
//
// The publishing covers every path that can change the value:
//
//   draw()          the widget, on the render thread
//   draw_favorite() the Favorites card, which calls it through a
//                   CheckboxValue* -- see the note on draw_favorite() in
//                   CheckboxValue.h
//   set_value()     the hotkey path (hotkeys::try_toggle), also through a
//                   CheckboxValue*
//   set()           the config loader
//
// Missing any one of the four is a toggle that works in the menu and does
// nothing when bound to a key, and that is the shape of the bug this class
// exists to make impossible.
// ---------------------------------------------------------------------------
class PublishedCheckboxValue : public CheckboxValue
{
  public:
    PublishedCheckboxValue(const bool initial, const std::string& n, std::atomic<bool>& published);

    void draw() override;

    void draw_favorite() override;

    void set_value(const bool v) override;

    void set(const std::string& value) override;

  private:
    void publish();

    std::atomic<bool>& published_;
};
