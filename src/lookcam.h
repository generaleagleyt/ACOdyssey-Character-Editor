#pragma once
// The Look page's close-up camera (0.5.0): while the ACO Mod Menu shows Character Editor's Look page during play, the
// camera comes close to the hero's face (the player can still turn it round to see the face); it goes back when the
// menu closes or shows another page.
//
// How (game test 2026-12-23): the camera's place behind the hero is data, one
// IdealOffsetData object per camera situation (kit camdata.h), 12 points each (the game's own curve by the camera's
// tilt). The close-up writes one place into all 12 points of every object (so tilting can't bring the camera into
// the hero, who then fades out) and puts back exactly the numbers it found afterwards. It takes the kit's camera
// hold first (camhold.h), so the Third Person Camera Editor leaves the camera alone meanwhile.
#include <windows.h>

namespace lookcam {

// [Extras] LookCloseUp: on or off.
void Set(bool on);
// Every frame. `inPlay`: a save is loaded, no loading screen, a hero in use. `loadingSince`: when the last loading
// screen began (a new one = the camera objects may be new: searched again).
void Frame(bool inPlay, ULONGLONG loadingSince);

}  // namespace lookcam
