#pragma once
#include <atomic>
#include <string>
#include <vector>

#include "SelectValue.h"

// ---------------------------------------------------------------------------
// A SelectValue that ALSO publishes its index into an atomic the caller owns.
//
// WHY IT EXISTS
//
// A SelectValue's value_ is a plain int. It is written on the RENDER thread --
// the menu draws it, the hotkey path writes it, the config loader writes it --
// and a feature that hangs a HOOK off it reads it on the GAME thread. A plain
// int shared across two threads is a data race, and the write and the read are
// genuinely different threads here (see module/game_state.h for the same
// argument about is_in_raid, and PublishedCheckboxValue.h for the bool form).
//
// The atomic is the channel. It belongs to the CALLER, because the caller is
// the module whose hook reads it, and a shared static here would be one more
// piece of global state that two modules could both write.
//
// The publishing covers every path that can change the value:
//
//   draw()      the widget, on the render thread
//   set_value() the hotkey path (hotkeys::tick calls set_value through a
//               SelectValue*)
//   set()       the config loader
//
// (SelectValue has no draw_favorite(): favorites only wrap CheckboxValue rows.)
// Missing any one of the three is a dropdown that works in the menu and does
// nothing when bound to a key, and that is the shape of the bug this class
// exists to make impossible.
// ---------------------------------------------------------------------------
class PublishedSelectValue : public SelectValue
{
  public:
    PublishedSelectValue(int initial, const std::vector<const char*>& options,
        const std::string& n, std::atomic<int>& published,
        const bool translate_options = true, const bool label_above = false);

    void draw() override;

    void set_value(const int v) override;

    void set(const std::string& value) override;

  private:
    void publish();

    std::atomic<int>& published_;
};
