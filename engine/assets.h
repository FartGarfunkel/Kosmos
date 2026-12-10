// assets.h: textures and models loaded from files, cached by path, shared, loaded in the background, hot-reloaded.
//  - assets().texture(path, srgb) / assets().model(path) return a shared handle at once; the file is parsed and
//    decoded on the job system and uploaded on the main thread (state goes Loading -> Ready or Failed). A handle that
//    is not ready yet simply does not draw (textures fall back to white / flat normal), so nothing ever waits.
//  - Models are glTF 2.0 (.gltf + .bin + images, or .glb): meshes with normals, tangents (generated when missing),
//    UV0, joints/weights; PBR metallic-roughness materials; the node hierarchy; skins; animation clips.
//  - Hot reload: when a file (or any file a model pulled in) changes on disk it is loaded again and swapped into the
//    SAME handle (version bumps), so every MeshRenderer using it updates without being touched.
// Paths are relative to paths::root() (absolute paths work too).
#pragma once
#include "core.h"

namespace kosmos {

enum class AssetState : u8 { Loading, Ready, Failed };

struct Texture {
  std::string path;                  // file, or "model.glb#image3" for an image embedded in a model
  u32 id = 0;                        // GL texture, 0 until uploaded
  ivec2 size{0};
  bool srgb = false;                 // colour data (base colour, emissive) vs linear data (normals, roughness...)
  u8 kind = 0;                       // (polishB) TexKind (assets_texcomp.h): 0 plain RGBA8, else block-compressed for models
  std::atomic<AssetState> state{AssetState::Loading};
  size_t bytes = 0;
  ~Texture();
};
using TextureRef = std::shared_ptr<Texture>;

enum class AlphaMode : u8 { Opaque, Mask, Blend };
struct PbrMaterial {
  std::string name;
  vec4 baseColor{1};
  float metallic = 1, roughness = 1;
  vec3 emissive{0};                  // already multiplied by KHR_materials_emissive_strength
  float normalScale = 1, occlusionStrength = 1;
  float alphaCutoff = 0.5f;
  AlphaMode alpha = AlphaMode::Opaque;
  bool doubleSided = false;
  bool unlit = false;                // KHR_materials_unlit
  TextureRef baseTex, mrTex, normalTex, occlusionTex, emissiveTex;
  // (polishA) KHR_texture_transform (the base colour texture's, used for every map): uv' = R(rot) * (uv * scale) + offset
  vec2 uvOffset{0}, uvScale{1};
  float uvRotation = 0;
  // (polishA) pixel art (import "filter": "nearest", preset "ps1"): textures sampled nearest up close, mipmaps far away
  bool nearest = false;
  std::string texHint;               // (polishA) the base-colour picture the file names when it was not found (pack import)
};

// one interleaved vertex for every model (48 bytes): packed normal/tangent keep big scenes small
struct ModelVertex {
  vec3 pos;
  u32 normal;      // GL_INT_2_10_10_10_REV, w = 0
  u32 tangent;     // GL_INT_2_10_10_10_REV, w = handedness (+1/-1)
  vec2 uv;
  u16 joints[4];
  u16 weights[4];  // unorm16
  u32 color = 0xffffffffu;   // (polishA) RGBA8 vertex colour (glTF COLOR_0, FBX, OBJ), multiplies the base colour
};
static_assert(sizeof(ModelVertex) == 48);

constexpr int MODEL_LODS = 3;          // simplified levels per primitive (assets_lod.cpp), after the full one
struct Primitive {
  u32 firstIndex = 0, indexCount = 0;
  i32 baseVertex = 0;
  u32 lodFirst[MODEL_LODS] = {}, lodCount[MODEL_LODS] = {};   // simplified index lists (same vertices); count 0 = none
  int material = -1;                 // -1: default material
  bool skinned = false;
  vec3 bmin{0}, bmax{0};             // mesh space
  // (polishA) blend shapes: this primitive's morph target deltas in Model::morphBuf (vec4 units, -1 none): for target
  // k and vertex v, base + (k * vertices + v) * 3 + 0 position, 1 normal, 2 tangent
  int morphBase = -1, morphTargets = 0;
  u32 morphVerts = 0;
  int morphOffset = 0;               // its mesh's first weight in the model's weights
};
struct ModelMesh {
  std::string name;
  std::vector<Primitive> prims;
  int morphOffset = 0, morphCount = 0;   // (blend shapes) the mesh's weights in the model's list
  std::vector<float> morphDefault;       // glTF mesh.weights
  std::vector<std::string> morphNames;   // extras.targetNames (else "<mesh> 0", ...)
};
struct ModelNode {
  std::string name;
  int parent = -1;
  std::vector<int> children;
  int mesh = -1, skin = -1;
  vec3 t{0};                         // rest pose (local)
  quat r{1, 0, 0, 0};
  vec3 s{1};
  mat4 global{1};                    // rest pose, model space
};
struct Skin {
  std::string name;
  std::vector<int> joints;           // node indices
  std::vector<mat4> inverseBind;
  // per joint: bounds of the vertices it moves most, in the joint's own bind-pose frame (ragdoll capsules, hit boxes)
  std::vector<vec3> boundsMin, boundsMax;
  std::vector<int> boundsCount;      // 0 = no vertex follows this joint mostly
};
enum class AnimPath : u8 { Translation, Rotation, Scale, Weights };   // Weights: one blend-shape weight (AnimChannel::sub)
enum class Interp : u8 { Linear, Step, Cubic };
struct AnimChannel {
  int node = 0;
  int sub = 0;                       // Weights: the model's blend-shape weight index (values .x)
  AnimPath path = AnimPath::Translation;
  Interp interp = Interp::Linear;
  std::vector<float> times;
  std::vector<vec4> values;          // cubic: 3 per key (in-tangent, value, out-tangent); rotations are x,y,z,w
};
struct AnimClip {
  std::string name;
  float duration = 0;
  std::vector<AnimChannel> channels;
};

struct Model {
  std::string path;                  // as asked for (cache key)
  std::atomic<AssetState> state{AssetState::Loading};
  std::string error;
  u64 version = 0;                   // bumps on every (re)load: poses and caches rebuild
  u32 vbo = 0, ibo = 0;              // GL buffers: every primitive lives in these two
  std::vector<ModelMesh> meshes;
  std::vector<PbrMaterial> materials;
  std::vector<ModelNode> nodes;
  std::vector<int> drawNodes;        // nodes with a mesh
  std::vector<Skin> skins;
  std::vector<int> skinOffset;       // first joint of each skin in a joint-matrix array
  int jointCount = 0;
  std::vector<mat4> restJoints;      // joint matrices in the rest pose
  std::vector<AnimClip> clips;
  // blend shapes (morph targets): every mesh's weights in one list (ModelMesh::morphOffset)
  int morphCount = 0;
  std::vector<float> morphDefault;
  std::vector<std::string> morphNames;
  u32 morphBuf = 0;                  // GL: the deltas of every primitive (Primitive::morphBase)
  int morphIndex(const std::string& name) const;   // -1 if none (a number picks by index)
  vec3 bmin{0}, bmax{0};             // rest pose bounds, model space (skinned models are padded)
  bool skinned = false;
  size_t gpuBytes = 0;
  u32 vertexCount = 0, triangleCount = 0;
  json importSettings;               // (polishA) <file>.import.json as it was when loaded (LOD, collision hints for others)
  std::vector<std::string> files;    // every file this model read (hot reload watches them)
  std::vector<i64> mtimes;
  bool ready() const { return state.load() == AssetState::Ready; }
  int clipIndex(const std::string& name) const;   // -1 if none; "" = the first clip
  ~Model();
};
using ModelRef = std::shared_ptr<Model>;

// ---- animation: local TRS per node, sampled from clips, blended, turned into matrices -------------------------------
struct Pose {
  std::vector<vec3> t, s;
  std::vector<quat> r;
  std::vector<float> w;              // blend-shape weights (Model::morphCount)
};
void restPose(const Model& m, Pose& p);
void sampleClip(const AnimClip& c, float time, Pose& p);           // writes the nodes the clip animates
void blendPose(Pose& a, const Pose& b, float w);                    // a = mix(a, b, w)
// node globals (model space) and every skin's joint matrices (skinOffset layout) for a pose
void poseMatrices(const Model& m, const Pose& p, std::vector<mat4>& nodes, std::vector<mat4>& joints);

// ---- procedural models ----------------------------------------------------------------------------------------------
// A path "<scheme>:<rest>" (scheme of two or more letters, e.g. "life:creature/1234") whose scheme has a provider is
// built by code instead of read from a file: on a worker thread, deterministically from the path, so scenes, saves,
// prefabs and network peers only keep the path and all get the same model. The provider fills the same pieces a glTF
// file gives; `images` are RGBA8 pictures uploaded with the model, used as base colour by materials through
// `materialImage` (per material: an image index, -1 = none). Bounds, rest matrices and joint bounds are worked out as
// for files. Assets::reload(path) builds it again (after the provider's code changed).
// automatic levels of detail for a model being built (assets_lod.cpp; any thread): simplified index lists appended to
// `indices`, cached on disk
void modelBuildLods(const std::string& path, const std::vector<std::string>& files, const std::vector<ModelVertex>& verts,
                    std::vector<u32>& indices, std::vector<ModelMesh>& meshes);
struct ModelImage {
  int w = 0, h = 0;
  std::vector<u8> rgba;
  bool srgb = true;
  bool clamp = false;                // clamp to edge (else repeat)
};
struct ModelData {
  std::vector<ModelVertex> verts;
  std::vector<u32> indices;
  std::vector<ModelMesh> meshes;
  std::vector<PbrMaterial> materials;
  std::vector<int> materialImage;
  std::vector<ModelImage> images;
  std::vector<ModelNode> nodes;      // parents before children (global matrices are computed)
  std::vector<int> drawNodes;        // nodes with a mesh
  std::vector<Skin> skins;           // joints + inverse binds (bounds are computed)
  std::vector<AnimClip> clips;
  std::vector<vec4> morphDeltas;     // blend shapes (Primitive::morphBase, ModelMesh morph fields)
};
// return false (and say why in err) when the path names nothing; runs on worker threads
using ModelProvider = std::function<bool(const std::string& path, ModelData& out, std::string& err)>;
void assetsAddModelProvider(const std::string& scheme, ModelProvider fn);
// any model's CPU data (a glTF file or a procedural path) built now on this thread: providers that build on other
// models (retargeting, anim_retarget.cpp) read them with it. Node children are filled; materials keep texture handles.
bool assetsBuildModelData(const std::string& path, ModelData& out, std::string& err);
u32 packModelNormal(vec3 n);                 // ModelVertex::normal (w = 0)
u32 packModelTangent(vec4 t);                // ModelVertex::tangent (w = handedness)

// ---- import settings and stable asset ids (polishA; asset_ids.cpp) ---------------------------------------------------
// Every asset may have <file>.import.json beside it: its id, and for models how they come in (the Import panel edits it,
// Reimport applies it):
//   {"guid": "9f3c...", "scale": 1, "up": "auto|Y|Z|X", "normals": "file|smooth", "tangents": "file|generate",
//    "animations": [] (empty: all; else the clips kept), "lod": {...} (for LODs, read by the renderer),
//    "collision": "auto|none|box|convex|mesh" (the collider import.pack gives its prefab),
//    (polishA, pixel art) "preset": "standard|ps1", "filter": "linear|nearest", "compress": true|false,
//    "materials": {"<material>": {"filter": ..., "base"/"normal"/"emissive": "<picture beside the model>", "color": [r,g,b] sRGB}},
//    "material": "<.material.json>" (import.pack puts it on the prefab's MeshRenderer: import.restyle's grain)}
// Models are loaded from glTF (.gltf/.glb), FBX (.fbx) and OBJ (+MTL); scenes keep a reference's path and its id, so a
// model or texture that was renamed or moved is still found (assetRename keeps the open scene pointing at it too).
json assetImportSettings(const std::string& path);              // the file's settings ({} if none)
bool assetSaveImportSettings(const std::string& path, const json& settings);   // merges, keeps the guid
std::string assetGuid(const std::string& path, bool make = true);   // project assets only ("" otherwise)
std::string assetPathOfGuid(const std::string& guid);           // project-relative path now ("" unknown)
bool assetRename(const std::string& from, const std::string& to, std::string* err = nullptr);   // file + settings; references follow
bool assetIsModelFile(const std::string& path);                 // .gltf .glb .fbx .obj
void registerAssetIds();                                        // Engine init (registerGraphicsComponents): hooks, commands, Import panel

// ---- the cache ------------------------------------------------------------------------------------------------------
struct AssetStats {
  int textures = 0, models = 0, loading = 0, failed = 0;
  size_t gpuBytes = 0;
};
class Assets {
 public:
  TextureRef texture(const std::string& path, bool srgb);
  // (polishA) a model's picture (kind: TexKind) on a loading worker: block-compressed unless the model's import
  // settings say "compress": false (pixel art)
  TextureRef modelTexture(const std::string& path, bool srgb, u8 kind);
  // (polishA) a picture inside a model file (its bytes; name: "<model>#<id>"): decoded and compressed like modelTexture
  TextureRef embeddedTexture(const std::string& name, std::shared_ptr<std::vector<u8>> bytes, bool srgb, u8 kind);
  ModelRef model(const std::string& path);
  std::string resolve(const std::string& path) const;   // relative -> absolute (paths::root())
  void update();                     // main thread, every frame: hot-reload checks (spread over frames)
  void reload(const std::string& path = "");            // force: one asset, or everything
  void shutdown();                   // GL is going away: free everything now, later frees skip GL
  AssetStats stats() const;
  std::vector<ModelRef> models() const;
  bool compressTextures = true;      // (polishB) model textures block-compressed (BC7/BC5/BC4, assets_texcomp.cpp)
  float anisotropy = 16.0f;
  struct Impl;
  Impl* impl_access();               // internal (assets.cpp)
 private:
  Impl* impl_ = nullptr;
};
Assets& assets();
bool assetsGlAlive();                // false after Assets::shutdown (destructors must not call GL)

}  // namespace kosmos
