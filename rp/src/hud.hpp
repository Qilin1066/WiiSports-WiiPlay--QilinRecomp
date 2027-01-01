// A frame on a picture wider than the game drew it for (hud.cpp): whether it is
// shown wide at all (it holds a 3D scene across the screen), and if so its
// cameras widened and its flat parts squeezed back to their own proportions
// about a point that depends on where they are. Only gx.hpp is needed, so the
// recorder's tests link it without the rest of the game (enhance.cpp gives it
// the widening). After Billy Hatcher's and Mario Kart's hud.cpp.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <cstdint>

#include "gx.hpp"

namespace rp::hud {

// Where flat parts go: kept at the nearer side of their view (a part in the
// middle third goes with the middle), all in the middle of the console's
// picture, or left stretched. The settings' Hud, in its order.
enum class Place : uint8_t { edges, middle, stretched };
void set_place(Place p);

// The HUD moved in from the screen's edges (the settings' hud_placement custom, after Simpsons Road
// Rage's): fractions of the view, across and down (0 to 0.25 each; 0, 0: where the game puts it).
// A part at a side of its view is moved towards the middle by `x` of the view's width, and one also
// at the top or the bottom by `y` of its height; the middle stays. On every frame that holds a
// scene, at the console's own shape too.
void set_insets(float x, float y);

// How many times wider than the console's own picture (16:9, or 4:3 with the
// console's widescreen off) the frame now ending is to be shown if it holds a
// scene (1: nothing to do). Asked once per frame, on the thread that records.
void set_widening_source(float (*source)());

// Whether a flat draw follows something in the 3D scene (a mark over a
// player): such a part is placed as the widened 3D is (squeezed about its
// view's middle, so its centre lands over what it follows, w times nearer the
// middle), wherever it is, and isn't moved by the insets. The recorder's matrix
// tags could answer this; without a source, nothing does.
void set_follows_world(bool (*source)(const gx::Frame&, const gx::Draw&));

// Where each Wii Remote points, in the game's own picture (-1 to 1 each way, y
// up: picture_to_guest's), or off. The pointer's cursor the game draws there is
// a flat part that follows the aim, not the HUD: the last flat draws of a frame
// (and those just before them) that hold an aim point, each small, are placed
// as a mark that follows the world is, so the cursor stays under the aim in a
// widened scene and isn't moved by the insets. Other players' hands drawn after
// it, the same picture, are stepped over. Once it has moved with the aim it is a
// cursor and not a score the pointer rests on, and while it is there every flat
// part that doesn't fill its view goes about the view's middle with it: what it
// is over is what the game finds there. In a stretched HUD too; in a layer a texture
// copy reads back, it is left with what it points at, and the aim as well
// (shown_widening). All this stays while the same screen is drawn (its flat
// parts' pictures), the cursor seen or not, so nothing jumps when it goes and
// comes. Where the game's samples are made (wpad.cpp); at most four remotes.
void set_aim(unsigned remote, float x, float y, bool on);
bool aim_of(unsigned remote, float& x, float& y);  // ... as last set; false: off

// What a texture holds, by its id (texture.hpp's texture_content; 0: not known):
// a cursor loaded again for another scene is known from the one before.
void set_picture_source(uint64_t (*source)(int32_t));

// How many times farther than the game asks its cameras' far planes are set (enhance.cpp's draw
// distance, where it is installed; 1: as the game sets them). Pictures between frames weigh a
// camera's and a model's movement against the far distance (interp.cpp): against the stretched
// one, every cut and jump rule was that many times looser. Any thread.
void set_far_scale(float scale);
float far_scale();

// ---- the picture shown now, for the pointer

// The main loop, at each present: the widening of the frame now on screen (1:
// shown at the console's own shape).
void set_shown(float widening);
// The widening of the frame on screen (gx::Frame::widening of the one last presented), for the pointer: 1 while
// the game's cursor is in a layer that isn't placed, where the game's own picture is as wide as the one shown.
float shown_widening();
// A point over the picture as it is shown (-1 to 1 each way, y up: as
// Display::mouse_moved gives it, the letterbox already taken off) to where it is
// in the game's own picture (-1 to 1, y up), for the frame on screen: across, w
// times as far from the middle (the 3D is drawn w times narrower, and so are the
// cursor and the flat parts with it); up and down as it is. Beyond 1 is off the
// game's own picture (the sides only a wider picture shows).
void picture_to_guest(float x, float y, float& gx, float& gy);
// The same in the game's 640x480 screen (y down, 0,0 its top left corner), as
// the SDK's pointer positions are laid out.
void picture_to_screen(float x, float y, float& sx, float& sy);
// From a window's pixels: the picture's place in the window (`px`, `py`, `pw`,
// `ph`: Display::picture_rect) taken off first. False if the picture has no size.
bool window_to_screen(float wx, float wy, float px, float py, float pw, float ph, float& sx, float& sy);

// A finished frame, before it goes to the renderer: shown wide or not, and
// its draws placed for that. Returns the widening it is shown at (also left
// in frame.widening).
float place(gx::Frame& frame);

// The rule itself, in EFB pixels: where a part spanning [x0, x1] in a view
// spanning [left, right] is squeezed about; false if it's left as it is (it
// fills the view's width, or the HUD is stretched).
bool anchor_of(Place p, float left, float right, float x0, float x1, bool follows_world, float& anchor);

// The inset's rule, in EFB pixels (y down): how far a part spanning [x0, x1] x [y0, y1] in a view
// [left, right] x [top, bottom] moves for insets `ix`, `iy` (fractions of the view); false if it
// stays (it fills the view's width, sits in the middle third across, or reaches the middle).
bool inset_of(float left, float right, float top, float bottom, float x0, float x1, float y0, float y1, float ix, float iy,
              float& dx, float& dy);

}  // namespace rp::hud
