#pragma once
#include "../Module.h"

// ---------------------------------------------------------------------------
// THE QTE TOGGLE.
//
// It hooks EFT.Hideout.ShrinkingCircleQTE.Finish -- the method that CONSUMES
// the minigame's verdict -- rather than IsSuccessInput, the pure query that
// Hideout Improvements used to hook. That implementation was REPORTED NOT TO
// WORK: the toggle could be ticked, the log could say the hook was installed,
// and the minigame still came out red.
//
//   IsSuccessInput   (removed)              a PURE QUERY: two field reads and
//                                           one Input.GetKeyDown call.
//                                           Returning true REPLACED the game's
//                                           answer without skipping a step --
//                                           but the game did not go through it.
//
//   Finish           (this toggle)          the method that CONSUMES that answer.
//                                           It is where the outcome becomes
//                                           _isSuccess, so forcing the argument
//                                           true rewrites the outcome whatever
//                                           the query said -- including on the
//                                           timeout edge, which never asks the
//                                           query at all.
//
// The IsSuccessInput toggle has been removed, so this is now the only QTE
// setting, and a normal feature rather than the triage pair it began as.
//
// THE GAME SIDE, READ FROM THE SHIPPED BINARY
//
// Build 120047965, TarkovAddons/ISIL-references/120047965/IsilDump:
//
//   ShrinkingCircleQTE.txt:1292
//       Method: System.Threading.Tasks.Task Finish(System.Boolean success,
//                                                 System.Threading.CancellationToken)
//       The stub is an ASYNC method: rcx = this, dl = success, r8 = the
//       CancellationToken struct, r9 = the hidden MethodInfo. ISIL 21 confirms
//       "success @ rdx (System.Boolean), cancellationToken @ r8
//       (System.Threading.CancellationToken), methodInfo @ r9 (Il2CppMethodInfo)".
//
//   ShrinkingCircleQTE_NestedType__Finish_d__35.txt:197
//       63 Move v36._isSuccess (System.Boolean), this.success (System.Boolean)
//   ShrinkingCircleQTE_NestedType__Finish_d__35.txt:201
//       67 CallVoid ShrinkingCircleQTE.SetSuccessImages, ..., this.success
//       So Finish is what writes _isSuccess and what paints the green images.
//       Forcing the argument true therefore produces the green outcome on
//       EVERY edge, not only on the one where the player pressed in time.
//
//   ShrinkingCircleQTE_NestedType__Process_d__32.txt:613, 675, 740
//       Call ShrinkingCircleQTE.Finish, ..., 1, this.cancellationToken
//       Call ShrinkingCircleQTE.Finish, ..., 0, this.cancellationToken
//       Call ShrinkingCircleQTE.Finish, ..., 0, this.cancellationToken
//       Three call sites: the success edge, the failure edge and the timeout
//       edge. All three go through the one method this module hooks.
//
//   ShrinkingCircleQTE_NestedType__Process_d__32.txt:784
//       476 Move v470 @ rdi_v2 (System.Boolean), v40._isSuccess (System.Boolean)
//       The result the game reports is _isSuccess, which is the field Finish
//       wrote. So rewriting Finish's argument rewrites the reported outcome.
//
// WHAT IS NOT CLAIMED
//
// Whether the server accepts the client-reported QTE result is unknown here,
// and it is the same unknown the sibling toggle already records. The honest
// statement is that the CLIENT reports success every time; whether that
// survives contact with the server is what an in-game run would have to show.
// See the note in HideoutAutomationModule.h, item 4.
// ---------------------------------------------------------------------------
class HideoutGymModule final : public Module
{
  public:
    HideoutGymModule();

    void init() override;
    void draw_menu_extra() override;

  private:
    // False when this game build's ShrinkingCircleQTE.Finish does not have the
    // signature above, or when the hook could not be installed. The card says so
    // rather than offering a toggle that quietly does nothing.
    bool available_ = false;
};
