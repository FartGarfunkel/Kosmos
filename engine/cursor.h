// cursor.h (parity1): custom mouse cursors. An image (PNG etc., project-relative, data/ or absolute) with a hotspot
// (the pixel that points), shown while the game has the mouse (not over editor panels, not in mouse-look).
//   cursor::set("ui/cursors/sword.png", {3, 3});     // the game's cursor ("" = the system arrow)
//   cursor::define("grab", "ui/cursors/hand.png", {9, 4});
// Per UI document / element: RCSS `cursor: grab;` (a defined name), a standard name (pointer, text, move, crosshair,
// wait, not-allowed, ew-resize, ns-resize, nesw-resize, nwse-resize) or an image: `cursor: "ui/cursors/x.png 3 3"`.
// An element's cursor wins over the global one while the mouse is over it.
// Luau: cursor.set(image[, hx, hy]) ("" = the arrow), cursor.define(name, image[, hx, hy]).
// Commands: cursor.set <image|default> [hx hy], cursor.define <name> <image> [hx hy], cursor.info.
#pragma once
#include "core.h"

namespace kosmos::cursor {
bool set(const std::string& image, ivec2 hotspot = ivec2(0));   // false if the image did not load
bool define(const std::string& name, const std::string& image, ivec2 hotspot = ivec2(0));
void fromUi(const std::string& name);   // the cursor RmlUi asks for (element under the mouse); "" = none
json info();
void registerCursors();                 // Engine::init: the per-frame hook and cursor.* commands
}  // namespace kosmos::cursor
