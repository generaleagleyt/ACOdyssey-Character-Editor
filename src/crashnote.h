#pragma once

// The crash note: while the game rebuilds the hero for a skin, and while it starts or loads, a crash in the game is
// written down in the log before the game's own crash reporter takes over: where (module + offset), the address it
// touched, the registers and what they point at, the call chain and the game addresses on the stack. It only writes
// down: the game goes on exactly as it would without it (it may still handle the exception, or crash). Game tests of
// 2026-12-18/19: the game crashed in the rebuild for the skin "Isu noble", and while loading a save, and nothing said
// where (no Windows record; the Ubisoft reporter took it).
namespace crashnote {

// Installs the watch (a first-in-line vectored exception handler, idle unless a watch is on) and starts the loading
// watch for the game's start and its first loading screen. Once, at start.
void Install();
// Watches for kArmedMs from now (a rebuild for `what`, e.g. "Kassandra with the skin Isu noble").
void Arm(const char* what);
// The rebuild is done: stop watching it.
void Disarm();
// A loading screen (or the title screen, before one) is on: watch until LoadingDone.
void WatchLoading(const char* what);
// The player has control again: the loading watch ends kAfterLoadingMs from now.
void LoadingDone();

}  // namespace crashnote
