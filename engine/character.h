// character.h: (polishA) modular characters (character.cpp).
//  - SkinnedPart: a skinned model (clothes, hair, a mask, a second body layer) drawn with another entity's skeleton:
//    its bones are bound to the body's by name, so parts exported as their own files (with their own copy of the
//    rig, as character creators ship them) follow the body's animation. The body's blend shapes reach the part's
//    shapes of the same name (a "Bulk" slider widens the shirt too).
//  - Socket: a named attachment point on a bone (held items, tool heads, backpacks): the entity follows the bone
//    (plus an offset); what is parented to it goes along.
//  - CharacterLook: a character built from a definition file (<name>.character.json: bodies, skins, slots with their
//    options, colour palettes, blend-shape sliders, sockets) and the choices made (body, skin, an option and a colour
//    per slot, slider values). It makes and keeps the part and socket entities under it. Saved with the scene and the
//    save game, and with the player's network record (the "character" record hook).
//  - The customiser: data/ui/customizer.rml (a project's ui/customizer.rml replaces it), keyboard, mouse and gamepad
//    (`character.customize [entity]`, or the UI action "cc.open").
// Definition file:
//   {"name": "Survivor",
//    "bodies": [{"id": "slim", "label": "Slim", "model": "assets/chars/body_slim.glb",
//                "skins": [{"id": "light", "color": "#f0c8a8"}, {"id": "tan", "texture": "assets/chars/skin_tan.png"}]}],
//    "slots": [{"id": "hair", "label": "Hair", "colors": ["#2b1b10", "#d8b070"],
//               "options": [{"id": "none"}, {"id": "short", "label": "Short", "model": "assets/chars/hair_short.glb",
//                            "mask": "assets/chars/hair_mask.png"}]}],     // mask: only its white parts take the colour
//               (an option's "model" may be {"<body id>": "<file>"}: a part made for each body; "tint": false keeps its colours)
//    "shapes": [{"id": "bulk", "label": "Build", "blendShape": "Bulk", "min": 0, "max": 1}],
//    "sockets": [{"id": "hand_r", "bone": "Hand.R|RightHand|mixamorig:RightHand|hand_r", "pos": [0, 0, 0], "rot": [0, 0, 0]}]}
#pragma once
#include "scene.h"

namespace kosmos {

struct Model;
struct SkinnedPart : Component {
  static constexpr const char* TYPE = "SkinnedPart";
  const char* typeName() const override { return TYPE; }
  u32 body = 0;                // the entity whose skeleton drives it (0: the parent)
  bool followShapes = true;    // the body's blend shapes reach this part's shapes of the same name
  // runtime (draw time)
  mutable const Model* bound = nullptr;
  mutable const Model* boundBody = nullptr;
  mutable u64 boundVersion = 0, boundBodyVersion = 0;
  mutable std::vector<int> map;          // part node -> body node (-1: none, the part's own rest)
  mutable std::vector<mat4> nodes, joints;
  mutable std::vector<float> weights;
  mutable int bonesBound = 0;
};

struct Socket : Component {
  static constexpr const char* TYPE = "Socket";
  const char* typeName() const override { return TYPE; }
  std::string bone;            // the bone's name; several separated by | (the first found: rigs name bones differently)
  vec3 offset{0};              // metres, in the bone's frame
  vec3 rotation{0};            // degrees (x, y, z), in the bone's frame
  u32 body = 0;                // the character (0: the nearest ancestor with an animated model)
  int found = -1;              // runtime: the bone's node (-1: none)
};

struct CharacterLook : Component {
  static constexpr const char* TYPE = "CharacterLook";
  const char* typeName() const override { return TYPE; }
  std::string definition;      // a .character.json (project-relative)
  std::string body, skin;      // ids
  std::string parts;           // "hair=short hat=none top=shirt" (a slot left out: its first option)
  std::string colors;          // "hair=#3b2a1a top=#aa3333"
  std::string shapes;          // "bulk=0.4"
  std::string applied;         // runtime: what the entities were last built from
  void update(Scene&, double dt) override;
};

// draw time (graphics.cpp): a SkinnedPart's pose and blend-shape weights (false: not a bound part)
bool skinnedPartPose(const Scene& sc, const Entity& e, const Model& m, const mat4*& nodes, const mat4*& joints);
bool skinnedPartShapes(const Scene& sc, const Entity& e, const Model& m, std::vector<float>& out);
void registerCharacters();     // Engine init (after the animation system): components, character.* commands, the customiser

}  // namespace kosmos
