// twod.h: the 2D toolkit. Sprites, flipbook animation, tilemaps (chunked, autotiled, destructible), a 2D camera, 2D
// lights, 2D physics (Box2D v3) and a platformer controller. They are ordinary components of the one scene, so 2D
// and 3D share entities, the editor, saving, undo, play/stop, prefabs and the live API.
//
//  - The 2D world is the XY plane: x right, y up, metres. Entity z orders sprites in depth (higher z = nearer a camera
//    looking down -Z) and places them against 3D models.
//  - Drawing (twod_render.cpp): after the 3D view is tonemapped, sprites and tilemap chunks are sorted (layer, order,
//    y when ySort, z), batched by texture and drawn into the view, depth-tested against the 3D depth (a 3D model in
//    front hides them; they cover 3D behind them). 2D lights (point, directional, ambient; normal maps optional) light
//    them in linear space; the result is written as authored sRGB colours (no exposure or tonemap on 2D art).
//  - Camera2D drives a local player's camera while playing: orthographic, zoom, follow with smoothing, limits, and a
//    pixel-perfect mode (integer screen pixels per texel, camera snapped to the pixel grid).
//  - Tilemap: 32x32-cell chunks of u16 tile ids. A Tileset (PNG + JSON) says what each id looks like (atlas cell, or
//    16/47 autotile variants chosen from the neighbours), whether it is solid, and whether it glows (a light). Solid
//    tiles become Box2D boxes per chunk (greedy-merged), rebuilt when a chunk changes: dig and place while playing.
//  - Physics (twod_physics.cpp): Body2D + Collider2D (colliders on children join the nearest Body2D above them),
//    Joint2D, queries, contact/sensor events delivered to Behaviour::contact like the 3D ones (ContactEvent; userA is
//    always the receiving entity). The world exists while playing and steps at a fixed 60 Hz, drawn interpolated.
//  - Behaviours: "Platformer2D" (run, jump, coyote time, jump buffering, variable jump height, gamepad, sprite flip and
//    animation clips) and "TileDigger2D" (mouse or stick aims; dig / place tiles within reach).
//  - Editor (twod_editor.cpp): a 2D viewport mode (ortho pan/zoom, select and drag sprites, tile paint/erase/fill/pick)
//    with the Tile Palette and Tileset panels.
// Paths in components are relative to the project folder (or the engine root); textures hot-reload.
#pragma once
#include "assets.h"
#include "scene.h"

namespace kosmos {

// ---- assets ---------------------------------------------------------------------------------------------------------
std::string resolve2DPath(const std::string& path);   // project-relative or root-relative -> a path assets() can open

struct SpriteFrame {
  ivec4 rect{0};        // pixels in the image: x, y (top-left origin, as in the PNG), w, h
  ivec2 offset{0};      // where the (trimmed) rect sits inside the untrimmed frame, from its top-left
  ivec2 source{0};      // untrimmed frame size
  float duration = 0.1f;   // seconds
};
enum class ClipDirection : u8 { Forward, Reverse, PingPong };
struct SpriteClip {
  std::string name;
  int from = 0, to = 0;
  ClipDirection dir = ClipDirection::Forward;
};
// A texture with named frames and clips: an Aseprite JSON export ("hash" or "array" frames, meta.frameTags) or the
// same layout written by hand.
struct SpriteAtlas {
  std::string path, image;          // image: resolved texture path
  std::vector<SpriteFrame> frames;
  std::vector<std::string> names;
  std::vector<SpriteClip> clips;
  TextureRef tex;
  u64 version = 0;
  i64 mtime = 0;
  int frameIndex(const std::string& nameOrIndex) const;   // -1 if none
  const SpriteClip* clip(const std::string& name) const;
};
using SpriteAtlasRef = std::shared_ptr<SpriteAtlas>;
SpriteAtlasRef spriteAtlas(const std::string& path);      // cached; reloads when the file changes

enum class Autotile : u8 { None, Cardinal, Blob };   // 16 variants (N E S W neighbours) / 47 variants (8 neighbours)
struct TileDef {
  u16 id = 0;
  std::string name;
  int frame = 0;                    // atlas cell (row-major) when not autotiled
  bool solid = true;                // collides
  Autotile autotile = Autotile::None;
  std::vector<int> frames;          // autotile cells: 16 by mask (1 N, 2 E, 4 S, 8 W) / 47 in blobOrder()
  std::vector<u16> connects;        // other ids that count as "same" for the autotile
  bool connectSolid = false;        // any solid tile counts as "same"
  vec4 light{0};                    // rgb (0 = none), radius in tiles: the tile glows
  float friction = 0.6f;
  bool oneWay = false;              // a platform: bodies pass up through it and land on top
};
struct Tileset {
  std::string path;                 // the JSON
  std::string image, normalImage;   // resolved texture paths (normal map: same layout, optional)
  ivec2 tileSize{16};
  int columns = 1, rows = 1;
  std::vector<TileDef> tiles;
  std::vector<int> byId;            // id -> index in tiles (-1)
  TextureRef tex, normalTex;
  u64 version = 0;
  i64 mtime = 0;
  json raw;                         // the file as loaded (keeps keys this code does not know)
  const TileDef* tile(u16 id) const { return id < byId.size() && byId[id] >= 0 ? &tiles[byId[id]] : nullptr; }
  void index();
  bool save();                      // writes `tiles` back into the JSON
};
using TilesetRef = std::shared_ptr<Tileset>;
TilesetRef tileset(const std::string& path);              // cached; reloads when the file changes
const std::vector<u8>& blobOrder();                       // the 47 reduced 8-neighbour masks, in frame order

// ---- components -----------------------------------------------------------------------------------------------------
enum class Filter2D : u8 { Nearest, Linear };
struct Sprite : Component {
  static constexpr const char* TYPE = "Sprite";
  const char* typeName() const override { return TYPE; }
  std::string texture;              // a PNG, or a sprite atlas JSON
  std::string frame;                // atlas: frame name or index ("" = the first)
  int regionX = 0, regionY = 0, regionW = 0, regionH = 0;   // PNG: pixel rectangle (w = 0: the whole image)
  float pixelsPerUnit = 16;
  float pivotX = 0.5f, pivotY = 0.5f;   // 0..1 of the frame, from its bottom-left
  bool flipX = false, flipY = false;
  vec3 color{1};
  float alpha = 1;
  int layer = 0, order = 0;         // sorting: layer, then order, then (ySort) lower y in front, then z
  bool ySort = false;
  bool lit = true;                  // 2D lights + ambient; off = drawn at full brightness
  float emissive = 0;               // adds its own colour (glows in the dark)
  std::string normalMap;            // optional tangent-space normal map, same layout as the texture
  Filter2D filter = Filter2D::Nearest;
  float parallax = 1;               // 1 moves with the world, 0 stays with the camera (backgrounds)
  float repeatX = 1, repeatY = 1;   // tile the frame across a bigger quad (backgrounds, floors)
  // runtime
  int animFrame = -1;               // set by SpriteAnimator (atlas frame index)
  SpriteAtlasRef atlas;
  TextureRef tex, nrm;
  std::string srcTex = "\x01", srcNrm = "\x01";   // what resolve() last loaded (texture / normalMap)
  void resolve();                   // (re)load what texture / normalMap name
  bool frameRect(ivec4& rectPx, vec2& sizePx, vec2& offsetPx) const;   // the frame to draw (false: nothing yet)
  void onEdited(Scene&, const Field&) override { resolve(); }
};

// the world quad a sprite draws: bottom-left corner and its two edges (flips and repeat applied); uv = frame origin +
// size in texture space (flips are negative sizes). False while there is nothing to draw (texture loading).
bool spriteQuad(const Scene& sc, const Entity& e, Sprite& s, dvec3& corner, vec3& ax, vec3& ay, vec4* uv = nullptr, const WorldXf* xf = nullptr);
u32 spawnSprite2D(const std::string& path, dvec3 world);   // a Sprite entity (+ SpriteAnimator for atlases), selected
// an asset dropped on the viewport: a PNG or sprite atlas -> Sprite, a tileset JSON -> Tilemap; 0 if not a 2D asset
u32 spawnAsset2D(const std::string& path, dvec3 world);

struct SpriteAnimator : Component {
  static constexpr const char* TYPE = "SpriteAnimator";
  const char* typeName() const override { return TYPE; }
  std::string clip;                 // atlas clip (Aseprite tag); "" = every frame
  float speed = 1;
  bool loop = true, playing = true;
  float fps = 0;                    // > 0 overrides the atlas frame durations
  // runtime
  std::string curClip;
  float time = 0;
  int step = 0;
  bool finished = false;
  void play(const std::string& name, bool restart = false);
  void update(Scene&, double dt) override;
};

struct Tilemap : Component {
  static constexpr const char* TYPE = "Tilemap";
  const char* typeName() const override { return TYPE; }
  static constexpr int CHUNK = 32;
  std::string tileset;              // tileset JSON
  float cellSize = 1;               // metres per tile
  int layer = 0, order = 0;
  vec3 color{1};
  float alpha = 1;
  bool collision = true;            // solid tiles collide (2D physics)
  bool occluder = false;            // solid tiles cast 2D shadows (lights with shadows on)
  bool lit = true;
  float parallax = 1;
  struct Chunk {
    ivec2 c{0};
    std::vector<u16> t = std::vector<u16>(CHUNK * CHUNK, 0);
    int count = 0;                  // non-empty cells
    u32 rev = 1, visRev = 1;        // tiles changed / needs redrawing (a neighbour's autotile too)
    // renderer state (twod_render.cpp)
    u32 gpuBuf = 0, gpuCount = 0, gpuRev = 0, gpuCap = 0;
    u64 gpuSet = 0;
    std::vector<u16> glow;          // cells whose tile gives light (filled when the chunk is redrawn)
    std::string saved;              // encoded as last loaded/saved (undo restores only changed chunks)
  };
  std::unordered_map<u64, Chunk> chunks;
  TilesetRef ts;
  u64 rev = 1;                      // bumps on every change (physics, editor)
  static u64 key(int cx, int cy) { return ((u64)(u32)cx << 32) | (u32)cy; }
  static int floorDiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
  u16 get(int x, int y) const;
  bool set(int x, int y, u16 id);   // true if it changed (marks neighbours for autotile redraw)
  int fill(int x, int y, u16 id, int maxCells = 20000);   // flood fill of the region (4-connected) under (x, y)
  void clearAll();
  int tileCount() const;
  bool bounds(ivec2& mn, ivec2& mx) const;   // used cells
  ivec2 cellAt(const Scene& s, dvec3 world) const;    // the cell holding a world point
  dvec3 cellCenter(const Scene& s, ivec2 cell) const; // world centre of a cell
  void resolve();
  void onAdd(Scene&) override { resolve(); }
  void onEdited(Scene&, const Field&) override;
  void onRemove(Scene&) override;
  void save(json& j) const override;
  void load(Scene&, const json& j) override;
};

struct Camera2D : Component {
  static constexpr const char* TYPE = "Camera2D";
  const char* typeName() const override { return TYPE; }
  float size = 12;                  // visible height, metres (zoom 1)
  float zoom = 1;
  bool pixelPerfect = true;         // whole screen pixels per texel; camera on the pixel grid
  float pixelsPerUnit = 16;         // texels per metre of the art (pixel-perfect)
  int target = 0;                   // entity to follow (0: the local player's entity)
  vec3 offset{0, 1, 0};
  float smoothing = 8;              // follow speed (1/s); 0 = rigid
  bool limits = false;
  float minX = -100, maxX = 100, minY = -50, maxY = 100;   // camera centre limits
  vec3 background{0.38f, 0.6f, 0.86f};
  bool clearBackground = true;      // fill where nothing (2D or 3D) was drawn with `background`
  int player = 0;                   // local player whose view this is
  // runtime
  dvec2 cur{0};
  bool snapped = false;
  float viewHeight = 0;             // the ortho height actually used
  void update(Scene&, double dt) override;
};

enum class Light2DType : u8 { Point, Directional, Ambient };
struct Light2D : Component {
  static constexpr const char* TYPE = "Light2D";
  const char* typeName() const override { return TYPE; }
  Light2DType type = Light2DType::Point;
  vec3 color{1.0f, 0.85f, 0.6f};
  float intensity = 1;
  float radius = 6;                 // point: metres to darkness
  float falloff = 1.5f;             // point: curve exponent (1 linear, 2 soft)
  float height = 1;                 // above the plane (normal maps): small = grazing light
  double angle = -1.2;              // directional: the light travels this way (radians; -90 deg = straight down)
  bool flicker = false;
  bool shadows = false;             // point: LightOccluder2D shapes (and occluder tilemaps) cast shadows
  float shadowSoftness = 0.3f;      // 0 hard .. 1 very soft edges
  float shadowStrength = 1;         // 1: no light in the shadow; less lets some through
};

// a shape that blocks 2D light: its Collider2D's outline, or its own (Light2D.shadows). Ideas after Godot's
// LightOccluder2D; the outline is in the entity's space and follows it.
struct LightOccluder2D : Component {
  static constexpr const char* TYPE = "LightOccluder2D";
  const char* typeName() const override { return TYPE; }
  bool useCollider = true;          // the outline of this entity's Collider2D (else `points`)
  std::vector<vec2> points;         // its own outline (entity space; edit in the 2D view)
  bool closed = true;               // the last point joins the first
  bool litItself = true;            // closed: its own shape stays lit (only edges facing away from a light cast)
  void save(json& j) const override;
  void load(Scene&, const json& j) override;
  void onEdited(Scene&, const Field& f) override;
};

enum class Body2DType : u8 { Static, Kinematic, Dynamic };
struct Body2D : Component {
  static constexpr const char* TYPE = "Body2D";
  const char* typeName() const override { return TYPE; }
  Body2DType type = Body2DType::Dynamic;
  float gravityScale = 1, linearDamping = 0, angularDamping = 0.05f;
  bool fixedRotation = false, bullet = false, canSleep = true;
  vec3 velocity{0};                 // starting velocity (x, y)
  // runtime
  u32 handle = 0;                   // twod_physics.cpp body slot + 1 (0 = none)
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
};

enum class Shape2D : u8 { Box, Circle, Capsule, Polygon };
struct Collider2D : Component {
  static constexpr const char* TYPE = "Collider2D";
  const char* typeName() const override { return TYPE; }
  Shape2D shape = Shape2D::Box;
  vec3 size{0.5f, 0.5f, 0};         // box: half extents; circle: radius (x); capsule: radius (x), half height (y)
  vec3 offset{0};                   // in the entity's space
  float radius = 0;                 // box: rounded corners
  float density = 1, friction = 0.6f, restitution = 0;
  bool sensor = false;              // reports TriggerEnter/Exit, no collision
  int category = 1, mask = -1;      // collision bits: A and B collide when (A.category & B.mask) and (B.category & A.mask)
  bool oneWay = false;              // a one-way platform: bodies pass through from below and land on top (local +y)
  std::vector<vec2> points;         // polygon: the outline (entity space, any winding; concave is split into convex parts)
  // runtime
  u32 handle = 0;
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
  void save(json& j) const override;
  void load(Scene&, const json& j) override;
};

// ---- polygons (twod_poly.cpp) -----------------------------------------------------------------------------------------
// a simple polygon (no self-crossing, any winding) as convex parts of at most maxVerts points each (ear clipping, then
// Hertel-Mehlhorn merging); empty if it has under 3 usable points
std::vector<std::vector<vec2>> convexParts(const std::vector<vec2>& poly, int maxVerts = 8);
bool polygonSimple(const std::vector<vec2>& poly);        // no two edges cross
// the world outline of a collider (box, circle, capsule, polygon) / an occluder: closed loops of points
std::vector<dvec2> colliderOutline(const Scene& sc, const Entity& e, const Collider2D& c);
std::vector<dvec2> occluderOutline(const Scene& sc, const Entity& e, const LightOccluder2D& o, bool& closed);

enum class Joint2DType : u8 { Distance, Revolute, Prismatic, Weld, Wheel };
struct Joint2D : Component {
  static constexpr const char* TYPE = "Joint2D";
  const char* typeName() const override { return TYPE; }
  Joint2DType type = Joint2DType::Revolute;
  int other = 0;                    // entity with the other body (0 = the world)
  vec3 anchor{0};                   // this entity's space
  vec3 otherAnchor{0};              // the other entity's space (world: world space); Distance: the far end
  vec3 axis{1, 0, 0};               // prismatic / wheel: slide axis, this entity's space
  bool collideConnected = false;
  bool limits = false;
  float lower = 0, upper = 0;       // revolute: radians; prismatic/wheel: metres; distance: min/max length
  bool motor = false;
  float motorSpeed = 0, maxMotorForce = 100;   // rad/s or m/s; N m or N
  float stiffness = 0, damping = 0.7f;   // spring (Hz, 0 = rigid) and damping ratio
  float length = 0;                 // distance: rest length (0 = as placed)
  float breakForce = 0;             // N (0 = unbreakable): a JointBreak event, then the joint is gone
  // runtime
  u32 handle = 0;
  bool broken = false;
  void onRemove(Scene&) override;
  void onEdited(Scene&, const Field&) override;
};

// ---- 2D physics API (while playing; world positions in the XY plane) ------------------------------------------------
struct RayHit2D {
  u32 entity = 0;
  dvec2 point{0};
  vec2 normal{0};
  float fraction = 0;
};
struct Physics2DStats {
  int bodies = 0, awake = 0, shapes = 0, joints = 0, tileBodies = 0, tileShapes = 0, contacts = 0;
  double stepMs = 0, tileBuildMs = 0;
  int steps = 0;
};
namespace physics2d {
bool active();                                            // a world exists (playing)
bool raycast(dvec2 origin, vec2 dir, float maxDist, RayHit2D& hit, u32 mask = ~0u, u32 ignoreEntity = 0);
int overlapBox(dvec2 center, vec2 halfExtents, std::vector<u32>& entities, u32 mask = ~0u);
vec2 velocity(u32 entity);
void setVelocity(u32 entity, vec2 v);
void addImpulse(u32 entity, vec2 impulse);
void addForce(u32 entity, vec2 force);
bool teleport(u32 entity, dvec2 pos, double angle);
float mass(u32 entity);
bool grounded(u32 entity, float probe, vec2* groundNormal = nullptr, u32* groundEntity = nullptr);   // contact/ray below
vec2 gravity();
const Physics2DStats& stats();
void debugDraw(bool on);
bool debugDrawing();
}  // namespace physics2d

// ---- rendering (twod_render.cpp) -------------------------------------------------------------------------------------
struct Render2DStats {
  int sprites = 0, spritesDrawn = 0, chunks = 0, chunksDrawn = 0, tilesDrawn = 0, batches = 0, lights = 0;
  int shadowLights = 0, occluderEdges = 0;   // lights casting shadows in the last view, occluder edges this frame
  int chunkUploads = 0;
  double cpuMs = 0, gpuMs = 0;
};
const Render2DStats& render2DStats();
void line2D(dvec3 a, dvec3 b, vec4 color);                // overlay line drawn on top of 2D (this frame, every view)
void rect2D(dvec3 center, vec2 half, double angle, vec4 color);
void releaseGpuBuffer(u32 buf);                           // a chunk's buffer, freed while GL is alive
namespace shadow2d {                                      // twod_shadow.cpp (twod_render.cpp uses it)
constexpr int MAX_ROWS = 16;                              // shadowed lights per view
void gather(const Scene& sc);                             // occluder edges this frame
int edgeCount();
// one polar distance row per light ({world position, radius}) that has occluders in reach: rows[i] (-1: none);
// returns the map's texture (0: no shadows this view). Leaves the caller's framebuffer and viewport as they were.
u32 render(const std::vector<std::pair<dvec2, float>>& lights, std::vector<int>& rows);
}  // namespace shadow2d

// ---- editor (twod_editor.cpp) ---------------------------------------------------------------------------------------
bool editor2DMode();                                      // the viewport shows the scene in 2D
void setEditor2DMode(bool on);
void editor2DMenu();                                      // viewport menu-bar items
void editor2DCamera(Camera& cam, double dt, bool hovered);   // pan (middle/right drag), zoom at the mouse (wheel)
void editor2DTools(vec2 vpMin, vec2 vpSize, bool hovered);   // select/move sprites, paint tiles
dvec2 editor2DMouseWorld();                               // the world point under the mouse in the 2D viewport

// ---- project template (twod_template.cpp) ---------------------------------------------------------------------------
// Writes the 2D demo's placeholder art (drawn procedurally) into <projectDir>/assets and builds its level.
void build2DWorld(Scene& sc, const std::string& projectDir);

// everything above: components, assets, render pass, physics hook, behaviours, commands, panels
void registerTwoD();
// internal: registration of each part (twod.cpp calls them)
void registerTwoDRender();
void registerTwoDPhysics();
void registerTwoDEditor();
void registerTwoDTemplate();

}  // namespace kosmos
