#pragma once
// The eagle (Ikaros, Phobos) landing on the hero's hand when the hero stands still (0.5.0): it moves the camera and the
// hero, which is in the way while customizing a look or adjusting a camera.
//
// How (game-tested by hand 2026-12-22): when the hero stops,
// the eagle's logic waits a random time between two numbers of the game's FalconrySettings (+0x110 = 10 s, +0x114 =
// 20 s), then lands. Off writes a very long wait to both, in memory only; on writes the game's own numbers back.
namespace eagle {

// Finds the game's settings pointer (start-up thread). False = not found (logged): the setting does nothing.
bool Install();
// The setting ([Extras] EagleLands): true = the eagle lands when the hero stands still, as in the game.
void Set(bool lands);
// Every frame; looks about once a second (the game may write its own numbers again, e.g. with a loading screen).
void Frame();

}  // namespace eagle
