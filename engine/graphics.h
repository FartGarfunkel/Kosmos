// graphics.h: the components that put models and lights into a scene, plus their commands and the "Rendering" panel.
//  - MeshRenderer: draws a glTF model (assets.h) at the entity (scale = the entity's scale). Many MeshRenderers of
//    one model are drawn instanced.
//  - Light: directional, point or spot. A directional light that casts shadows becomes the sun in a scene with no
//    star; the 8 nearest shadow-casting spot lights get a shadow map each. Point/spot lights are culled per view
//    cluster (hundreds are fine).
//  - Animator: plays one of the model's clips (by name or index) with speed/loop, cross-fading when the clip changes.
//    Game code switches animations by setting `clip` (e.g. "Walk" -> "Run").
#pragma once
#include "assets.h"
#include "scene.h"

namespace kosmos {

struct MeshRenderer : Component {
  static constexpr const char* TYPE = "MeshRenderer";
  const char* typeName() const override { return TYPE; }
  std::string model;           // glTF path, relative to the project root
  bool castShadows = true;
  int decals = 0;              // 0 auto (skinned models, i.e. characters and creatures, take none), 1 receive, 2 none
  std::string texture;         // shown instead of the base colour texture: an image path, or "rt:<name>" (a Camera's target)
  int textureSlot = -1;        // the material it replaces (-1: every material)
  float textureGlow = 0;       // > 0: it glows this bright (a screen) instead of being lit
  TextureRef texRef;           // (resolved from texture)
  vec3 tint{1};                // multiplies the base colour
  // material override for this instance (the model's materials stay as they are for every other one)
  bool overrideMaterial = false;   // use metallic/roughness below instead of the model's factors (textures still apply)
  float metallic = 0, roughness = 0.5f;
  vec3 emissive{1, 0.6f, 0.2f};    // glow colour, times emissiveStrength (0: the model's own emission only)
  float emissiveStrength = 0;
  std::string material;        // a material asset (.material.json): its surface shader draws this model (materials.h)
  ModelRef ref;                // the loaded model (resolved from `model`)
  void resolve();
  void onAdd(Scene&) override { resolve(); }
  void onEdited(Scene&, const Field&) override { resolve(); }
};

struct Light : Component {
  static constexpr const char* TYPE = "Light";
  const char* typeName() const override { return TYPE; }
  LightType type = LightType::Point;
  vec3 color{1.0f, 0.85f, 0.65f};
  float intensity = 10;        // point/spot: about the brightness of the sun at 3 m; directional: 1 = the sun
  float range = 12;            // metres (point/spot fade to nothing here)
  double innerCone = 0.35, outerCone = 0.6;   // spot half-angles (radians)
  bool castShadows = false;    // directional: be the sun (cascades) when there is no star; spot: own shadow map
};

struct AnimInstance;           // anim graphs, IK and ragdoll state (anim.h)
enum class RootMotion : u8 { Off, Apply, Velocity };
struct Animator : Component {
  static constexpr const char* TYPE = "Animator";
  const char* typeName() const override { return TYPE; }
  std::string clip;            // name or index; empty = the first clip
  float speed = 1;
  bool loop = true;
  bool playing = true;
  float crossfade = 0.3f;      // seconds to blend into a new clip
  std::string graph;           // an anim graph (.animgraph.json, anim.h): a state machine drives the pose instead of `clip`
  RootMotion rootMotion = RootMotion::Off;   // graphs: Apply = the root bone's travel moves the entity; Velocity = offered to controllers
  std::shared_ptr<AnimInstance> inst;        // the graph's runtime (parameters, states), IK goals, ragdoll pose
  void save(json& j) const override;         // graph parameter values
  void load(Scene&, const json& j) override;
  // runtime (not saved)
  const Model* model = nullptr;
  u64 modelVersion = 0;
  int cur = -1, prev = -1;
  float time = 0, prevTime = 0, fade = 1;
  std::string curName;
  Pose pose, blend;
  std::vector<mat4> nodes, joints;
  bool valid = false;
  void update(Scene&, double dt) override;
};

// (polishA) blend shapes (morph targets) of the MeshRenderer's model: weights set by hand, timelines or scripts
// (e:set("BlendShapes.w[0]", 0.5)), added to what the Animator's clips give (glTF weight channels), or replacing it.
struct BlendShapes : Component {
  static constexpr const char* TYPE = "BlendShapes";
  const char* typeName() const override { return TYPE; }
  float w[16] = {};            // the model's first 16 blend shapes, 0..1
  bool replace = false;        // these replace the animation's weights (else they add)
  std::string set;             // more by name: "smile=0.5 blink=1"
  std::string names;           // read-only: the model's blend shapes ("0 smile, 1 blink, ...")
  void update(Scene&, double dt) override;
};
// the weights a model is drawn with on this entity (animation + BlendShapes); empty: none / all zero
void blendShapeWeights(const Entity& e, const Model& m, std::vector<float>& out);

void registerGraphicsComponents();                 // components, model./light./anim. commands, Rendering panel
// ray against the entity's model bounds (an oriented box; animated models are padded). Updates best/hit/normal.
bool raycastModel(const Entity& e, const WorldXf& xf, dvec3 origin, dvec3 dir, double& best, dvec3& hit, dvec3& normal);
void graphicsBuildFrame(const Scene& sc, FrameScene& fs);   // models + lights of every enabled entity
// Models other systems draw (soft bodies, dented vehicle bodies: softbody.h): called at the end of graphicsBuildFrame
// with the frame's models and lights so far (they may add their own or swap a MeshRenderer's model for a copy).
void addFrameModels(std::function<void(const Scene&, FrameScene&)> fn);

}  // namespace kosmos
