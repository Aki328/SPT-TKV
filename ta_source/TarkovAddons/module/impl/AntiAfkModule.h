#pragma once
#include "../Module.h"

// ---------------------------------------------------------------------------
// THE GAME'S AFK SHUTDOWN, DISABLED.
//
// WHAT THE GAME DOES
//
// EFT.AFKMonitor is a MonoBehaviour on the main menu. Start() reads
// AFKTimeoutSeconds off the client settings and, if it is positive, runs
// StartWaiting(); that waits out the timeout and then calls TryQuitApplication.
//
// TryQuitApplication is the ONLY path from the monitor to a quit. It either
// calls Application.Quit() outright -- when the PreloaderUI is not up -- or it
// opens the "you have been idle" error screen, whose ACCEPT button quits and
// whose DECLINE button restarts the wait.
//
// THIS MODULE INTERCEPTS BOTH TryQuitApplication and QuitApplication, so the
// warning never appears and the quit never happens. Nothing else is touched:
// Start, Stop, the cancellation token, the timeout itself and the normal exit
// paths are all left alone.
//
// THE GAME SIDE, READ FROM THE SHIPPED BINARY
//
// Build 120047965, TarkovAddons/ISIL-references/120047965/IsilDump:
//
//   EFT/AFKMonitor.txt, Start
//       119 Move this._afkTimeout, v115.AFKTimeoutSeconds (System.Single)
//       136 Call Utils.Positive, v153, v115.AFKTimeoutSeconds
//       247 CallVoid Debug.LogError, "WARNING! AFK timeout is not set."
//       A zero or negative timeout disables the monitor on its own, and the
//       game logs that. This module does not touch the setting, because it is
//       read once in Start() and the mod cannot be sure it runs first.
//
//   EFT/AFKMonitor_NestedType__StartWaiting_d__8.txt:251
//       CallVoid AFKMonitor.TryQuitApplication, this.<>4__this (EFT.AFKMonitor)
//       The timeout's only exit.
//
//   EFT/AFKMonitor.txt, TryQuitApplication
//       83  CallVoid Application.Quit
//       90  Call LocalizationExtensions.Localized, "Errors/AFKQuitHeader"
//       95  Call LocalizationExtensions.Localized, "Errors/AFKQuitText"
//       114 Call PreloaderUI.ShowCriticalErrorScreen, ...
//       142 add_OnAccept / 166 add_OnDecline / 195 add_OnClose
//       So the quit is immediate when there is no PreloaderUI, and otherwise
//       it is the ACCEPT button that quits.
//
//   EFT/AFKMonitor.txt, <TryQuitApplication>g__AcceptHandler|9_0
//       32  CallVoid Application.Quit
//   EFT/AFKMonitor.txt, <TryQuitApplication>g__DeclineHandler|9_1
//       5   CallVoid AFKMonitor.Start
//       DECLINE is "stay and keep waiting", and it is the only thing that
//       restarts the monitor. Suppressing TryQuitApplication means the window
//       never opens, so DECLINE never fires and the monitor stays quiet for
//       the rest of the session.
//
//   EFT/AFKMonitor.txt, QuitApplication
//       32  CallVoid Application.Quit
//       This one has NO CALLER anywhere in the IsilDump of this build: rg
//       over the whole tree finds "AFKMonitor.QuitApplication" in no method
//       at all. It is hooked anyway, because it is the obvious second quit
//       path and a later build may well call it. It costs one detour.
//
// WHAT IS NOT CLAIMED
//
// This does not prevent a server disconnect, a kick, a crash, or the game
// closing for any other reason. It only stops the AFK monitor from ending the
// session.
//
// DEFAULT
//
// OFF. The game's own behaviour is the default, so nothing changes for a
// player who never touches the toggle. It is worth saying plainly that the
// PR this came from shipped it ON, which would have silently stopped the AFK
// shutdown for every existing user.
// ---------------------------------------------------------------------------
class AntiAfkModule final : public Module
{
  public:
    AntiAfkModule();

    void init() override;
    void draw_menu_extra() override;

  private:
    // False when this build's AFKMonitor does not have the two methods above,
    // or when the hooks could not be installed. The card says so rather than
    // offering a toggle that quietly does nothing.
    bool available_ = false;
};
