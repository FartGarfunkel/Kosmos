// twod.cpp: the 2D toolkit's data side: sprite atlases and tilesets (assets), the Sprite / SpriteAnimator / Tilemap /
// Camera2D / Light2D components (reflection, tile storage with autotile neighbours, save/load), the 2D commands and
// the registration of the other parts (render pass, physics, editor, template). See twod.h.
#include "twod.h"

#include <algorithm>
#include <deque>
#include <filesystem>

#include "app.h"

namespace kosmos {

static json fail(const std::string& m) { return json{{"error", m}}; }

std::string resolve2DPath(const std::string& p) {
  if (p.empty()) return "";
  if (isAbsPath(p)) return p;   // (platform)
  if (!paths::project().empty()) {
    std::string f = paths::projectFile(p);
    if (fileExists(f)) return f;
  }
  return paths::root() + "/" + p;
}

static std::string dirOf(const std::string& f) {
  size_t s = f.find_last_of('/');
  return s == std::string::npos ? std::string() : f.substr(0, s + 1);
}

// ---- sprite atlases (Aseprite JSON) ---------------------------------------------------------------------------------
static std::unordered_map<std::string, SpriteAtlasRef>& atlasCache() {
  static std::unordered_map<std::string, SpriteAtlasRef> m;
  return m;
}

int SpriteAtlas::frameIndex(const std::string& s) const {
  if (frames.empty()) return -1;
  if (s.empty()) return 0;
  for (size_t i = 0; i < names.size(); i++)
    if (names[i] == s) return (int)i;
  if (std::all_of(s.begin(), s.end(), ::isdigit)) return std::min((int)frames.size() - 1, std::stoi(s));
  return -1;
}
const SpriteClip* SpriteAtlas::clip(const std::string& n) const {
  for (auto& c : clips)
    if (c.name == n) return &c;
  return nullptr;
}

static void loadAtlas(SpriteAtlas& a) {
  std::string file = resolve2DPath(a.path), text;
  a.mtime = fileMTime(file);
  a.frames.clear();
  a.names.clear();
  a.clips.clear();
  if (!readFile(file, text)) {
    KERR("sprite atlas %s: cannot read", a.path.c_str());
    return;
  }
  nlohmann::ordered_json j;   // ordered: Aseprite's "hash" export lists frames in file order
  try {
    j = nlohmann::ordered_json::parse(text, nullptr, true, true);
  } catch (std::exception& e) {
    KERR("sprite atlas %s: %s", a.path.c_str(), e.what());
    return;
  }
  auto addFrame = [&](const std::string& name, const nlohmann::ordered_json& f) {
    SpriteFrame fr;
    auto& r = f["frame"];
    fr.rect = ivec4(r.value("x", 0), r.value("y", 0), r.value("w", 0), r.value("h", 0));
    fr.source = ivec2(fr.rect.z, fr.rect.w);
    if (f.contains("sourceSize")) fr.source = ivec2(f["sourceSize"].value("w", fr.rect.z), f["sourceSize"].value("h", fr.rect.w));
    if (f.contains("spriteSourceSize")) fr.offset = ivec2(f["spriteSourceSize"].value("x", 0), f["spriteSourceSize"].value("y", 0));
    fr.duration = f.value("duration", 100) / 1000.0f;
    a.frames.push_back(fr);
    a.names.push_back(name);
  };
  if (j.contains("frames")) {
    auto& fs = j["frames"];
    if (fs.is_array()) {
      for (auto& f : fs) addFrame(f.value("filename", std::to_string(a.frames.size())), f);
    } else if (fs.is_object()) {
      for (auto& [k, f] : fs.items()) addFrame(k, f);
    }
  }
  std::string img;
  if (j.contains("meta")) {
    auto& m = j["meta"];
    img = m.value("image", "");
    if (m.contains("frameTags"))
      for (auto& t : m["frameTags"]) {
        SpriteClip c;
        c.name = t.value("name", "");
        c.from = std::clamp(t.value("from", 0), 0, std::max(0, (int)a.frames.size() - 1));
        c.to = std::clamp(t.value("to", 0), c.from, std::max(0, (int)a.frames.size() - 1));
        std::string d = t.value("direction", "forward");
        c.dir = d == "reverse" ? ClipDirection::Reverse : d.rfind("pingpong", 0) == 0 ? ClipDirection::PingPong : ClipDirection::Forward;
        a.clips.push_back(c);
      }
  }
  if (img.empty()) {   // default: the PNG next to the JSON with the same name
    img = file.substr(file.find_last_of('/') + 1);
    img = img.substr(0, img.rfind('.')) + ".png";
  }
  a.image = isAbsPath(img) ? img : dirOf(file) + img;   // (platform)
  a.tex = assets().texture(a.image, true);
  a.version++;
}

SpriteAtlasRef spriteAtlas(const std::string& path) {
  auto& c = atlasCache();
  auto it = c.find(path);
  if (it != c.end()) return it->second;
  auto a = std::make_shared<SpriteAtlas>();
  a->path = path;
  loadAtlas(*a);
  c[path] = a;
  return a;
}

// ---- tilesets -------------------------------------------------------------------------------------------------------
static std::unordered_map<std::string, TilesetRef>& tilesetCache() {
  static std::unordered_map<std::string, TilesetRef> m;
  return m;
}

const std::vector<u8>& blobOrder() {
  static std::vector<u8> order = [] {
    std::vector<u8> v;
    for (int m = 0; m < 256; m++) {   // bits: 1 N, 2 NE, 4 E, 8 SE, 16 S, 32 SW, 64 W, 128 NW
      int r = m;
      if (!(m & 1) || !(m & 4)) r &= ~2;
      if (!(m & 4) || !(m & 16)) r &= ~8;
      if (!(m & 16) || !(m & 64)) r &= ~32;
      if (!(m & 64) || !(m & 1)) r &= ~128;
      if (std::find(v.begin(), v.end(), (u8)r) == v.end()) v.push_back((u8)r);
    }
    std::sort(v.begin(), v.end());
    return v;
  }();
  return order;
}

void Tileset::index() {
  byId.assign(1, -1);
  for (size_t i = 0; i < tiles.size(); i++) {
    if (tiles[i].id >= byId.size()) byId.resize(tiles[i].id + 1, -1);
    byId[tiles[i].id] = (int)i;
  }
  version++;
}

static void loadTileset(Tileset& t) {
  std::string file = resolve2DPath(t.path);
  t.mtime = fileMTime(file);
  json j;
  if (!loadJson(file, j)) {
    KERR("tileset %s: cannot read", t.path.c_str());
    t.tiles.clear();
    t.index();
    return;
  }
  t.raw = j;
  if (j.contains("tileSize")) {
    auto& s = j["tileSize"];
    t.tileSize = s.is_array() ? ivec2(s[0].get<int>(), s[1].get<int>()) : ivec2(s.get<int>());
  }
  t.tileSize = glm::max(t.tileSize, ivec2(1));
  std::string dir = dirOf(file);
  auto res = [&](const std::string& f) { return f.empty() ? f : isAbsPath(f) ? f : dir + f; };   // (platform)
  t.image = res(j.value("image", ""));
  t.normalImage = res(j.value("normalImage", ""));
  t.tex = t.image.empty() ? nullptr : assets().texture(t.image, true);
  t.normalTex = t.normalImage.empty() ? nullptr : assets().texture(t.normalImage, false);
  t.columns = std::max(1, j.value("columns", 0));
  t.tiles.clear();
  if (j.contains("tiles"))
    for (auto& d : j["tiles"]) {
      TileDef td;
      td.id = (u16)d.value("id", 0);
      if (!td.id) continue;
      td.name = d.value("name", "");
      td.frame = d.value("frame", 0);
      td.solid = d.value("solid", true);
      std::string at = d.value("autotile", "none");
      td.autotile = at == "cardinal" ? Autotile::Cardinal : at == "blob" ? Autotile::Blob : Autotile::None;
      if (d.contains("frames"))
        for (auto& f : d["frames"]) td.frames.push_back(f.get<int>());
      if (d.contains("connects"))
        for (auto& f : d["connects"]) td.connects.push_back((u16)f.get<int>());
      td.connectSolid = d.value("connectSolid", false);
      if (d.contains("light") && d["light"].is_array() && d["light"].size() >= 4)
        td.light = vec4(d["light"][0].get<float>(), d["light"][1].get<float>(), d["light"][2].get<float>(), d["light"][3].get<float>());
      td.friction = d.value("friction", 0.6f);
      td.oneWay = d.value("oneWay", false);
      t.tiles.push_back(td);
    }
  t.index();
}

bool Tileset::save() {
  json j = raw.is_object() ? raw : json::object();
  j["format"] = "kosmos.tileset/1";
  j["tileSize"] = {tileSize.x, tileSize.y};
  json arr = json::array();
  for (auto& td : tiles) {
    json d = {{"id", td.id}, {"name", td.name}, {"solid", td.solid}};
    if (td.autotile == Autotile::None) d["frame"] = td.frame;
    else {
      d["autotile"] = td.autotile == Autotile::Cardinal ? "cardinal" : "blob";
      d["frames"] = td.frames;
      d["frame"] = td.frame;
    }
    if (!td.connects.empty()) d["connects"] = td.connects;
    if (td.connectSolid) d["connectSolid"] = true;
    if (td.oneWay) d["oneWay"] = true;
    if (td.light.r + td.light.g + td.light.b > 0) d["light"] = {td.light.r, td.light.g, td.light.b, td.light.a};
    if (td.friction != 0.6f) d["friction"] = td.friction;
    arr.push_back(d);
  }
  j["tiles"] = arr;
  raw = j;
  std::string file = resolve2DPath(path);
  bool ok = saveJson(file, j);
  mtime = fileMTime(file);
  index();
  if (ok) KLOG("tileset saved: %s", file.c_str());
  return ok;
}

TilesetRef tileset(const std::string& path) {
  if (path.empty()) return nullptr;
  auto& c = tilesetCache();
  auto it = c.find(path);
  if (it != c.end()) return it->second;
  auto t = std::make_shared<Tileset>();
  t->path = path;
  loadTileset(*t);
  c[path] = t;
  return t;
}

// hot reload of atlases and tilesets (textures reload through assets())
static void pollAssets2D() {
  static double next = 0;
  double now = nowSeconds();
  if (now < next) return;
  next = now + 0.5;
  for (auto& [p, a] : atlasCache())
    if (i64 m = fileMTime(resolve2DPath(p)); m && m != a->mtime) {
      KLOG("sprite atlas %s changed: reloading", p.c_str());
      loadAtlas(*a);
    }
  for (auto& [p, t] : tilesetCache())
    if (i64 m = fileMTime(resolve2DPath(p)); m && m != t->mtime) {
      KLOG("tileset %s changed: reloading", p.c_str());
      loadTileset(*t);
    }
}

// ---- Sprite ---------------------------------------------------------------------------------------------------------
void Sprite::resolve() {
  if (texture != srcTex) {
    srcTex = texture;
    atlas.reset();
    tex.reset();
    if (texture.ends_with(".json")) atlas = spriteAtlas(texture);
    else if (!texture.empty()) tex = assets().texture(resolve2DPath(texture), true);
  }
  if (normalMap != srcNrm) {
    srcNrm = normalMap;
    nrm = normalMap.empty() ? nullptr : assets().texture(resolve2DPath(normalMap), false);
  }
}

bool Sprite::frameRect(ivec4& rect, vec2& size, vec2& offset) const {
  if (atlas) {
    if (atlas->frames.empty()) return false;
    int i = animFrame >= 0 && animFrame < (int)atlas->frames.size() ? animFrame : std::max(0, atlas->frameIndex(frame));
    const SpriteFrame& f = atlas->frames[i];
    rect = f.rect;
    size = vec2(f.source);
    offset = vec2(f.offset);
    return atlas->tex && atlas->tex->state.load() == AssetState::Ready;
  }
  if (!tex || tex->state.load() != AssetState::Ready) return false;
  rect = regionW > 0 && regionH > 0 ? ivec4(regionX, regionY, regionW, regionH) : ivec4(0, 0, tex->size.x, tex->size.y);
  size = vec2(rect.z, rect.w);
  offset = vec2(0);
  return true;
}

bool spriteQuad(const Scene& sc, const Entity& e, Sprite& s, dvec3& corner, vec3& ax, vec3& ay, vec4* uvOut, const WorldXf* known) {
  if (s.srcTex != s.texture || s.srcNrm != s.normalMap) s.resolve();
  ivec4 rect;
  vec2 size, offset;
  if (!s.frameRect(rect, size, offset) || s.pixelsPerUnit <= 0) return false;
  const Texture* tex = s.atlas ? s.atlas->tex.get() : s.tex.get();
  vec2 rep = glm::max(vec2(s.repeatX, s.repeatY), vec2(0.001f));
  // the drawn rect in pixels, y up, relative to the pivot of the untrimmed frame
  float x0 = offset.x - s.pivotX * size.x, y0 = (size.y - offset.y - rect.w) - s.pivotY * size.y;
  float w = rect.z * rep.x, h = rect.w * rep.y;
  if (s.flipX) x0 = -(x0 + w);
  if (s.flipY) y0 = -(y0 + h);
  WorldXf xf = known ? *known : sc.world(&e);
  vec2 k = vec2(e.scale.x, e.scale.y) / s.pixelsPerUnit;
  corner = xf.toWorld(dvec3(x0 * k.x, y0 * k.y, 0));
  ax = vec3(xf.rot * dvec3(w * k.x, 0, 0));
  ay = vec3(xf.rot * dvec3(0, h * k.y, 0));
  if (uvOut) {
    vec2 ts = vec2(tex->size);
    vec4 uv(rect.x / ts.x, (rect.y + rect.w) / ts.y, rect.z / ts.x, -rect.w / ts.y);
    if (s.flipX) uv.x += uv.z, uv.z = -uv.z;
    if (s.flipY) uv.y += uv.w, uv.w = -uv.w;
    *uvOut = uv;
  }
  return true;
}

u32 spawnSprite2D(const std::string& path, dvec3 world) {
  Scene& sc = engine().scene;
  std::string rel = path;
  if (!paths::project().empty() && rel.rfind(paths::project() + "/", 0) == 0) rel = rel.substr(paths::project().size() + 1);
  else if (rel.rfind(paths::root() + "/", 0) == 0) rel = rel.substr(paths::root().size() + 1);
  std::string name = rel.substr(rel.find_last_of('/') + 1);
  name = name.substr(0, name.find('.'));
  editorPushUndo("spawn sprite");
  Entity* e = sc.create(name);
  e->pos = dvec3(world.x, world.y, 0);
  Sprite* s = sc.add<Sprite>(e);
  s->texture = rel;
  s->resolve();
  if (rel.ends_with(".json")) sc.add<SpriteAnimator>(e);
  editorSelection() = e->id;
  return e->id;
}

u32 spawnAsset2D(const std::string& path, dvec3 world) {
  if (path.ends_with(".png")) return spawnSprite2D(path, world);
  if (!path.ends_with(".json") || path.ends_with(".prefab.json")) return 0;
  json j;
  if (!loadJson(path, j) || !j.is_object()) return 0;
  if (j.contains("frames") && j.contains("meta")) return spawnSprite2D(path, world);
  if (j.contains("tiles") && j.contains("image")) {   // a tileset: a new empty Tilemap using it
    Scene& sc = engine().scene;
    std::string rel = path;
    if (!paths::project().empty() && rel.rfind(paths::project() + "/", 0) == 0) rel = rel.substr(paths::project().size() + 1);
    editorPushUndo("new tilemap");
    Entity* e = sc.create("Tilemap");
    Tilemap* t = sc.add<Tilemap>(e);
    t->tileset = rel;
    t->resolve();
    editorSelection() = e->id;
    return e->id;
  }
  return 0;
}

// ---- SpriteAnimator -------------------------------------------------------------------------------------------------
void SpriteAnimator::play(const std::string& name, bool restart) {
  if (name == clip && !restart) return;
  clip = name;
  curClip = "\x01";   // forces a restart in update()
}

void SpriteAnimator::update(Scene&, double dt) {
  Sprite* sp = entity ? entity->get<Sprite>() : nullptr;
  if (!sp) return;
  if (!sp->atlas && sp->texture.ends_with(".json")) sp->resolve();
  SpriteAtlas* a = sp->atlas.get();
  if (!a || a->frames.empty()) return;
  if (clip != curClip) {
    curClip = clip;
    time = 0;
    step = 0;
    finished = false;
  }
  const SpriteClip* c = clip.empty() ? nullptr : a->clip(clip);
  int n = (int)a->frames.size();
  int from = c ? c->from : 0, to = c ? c->to : n - 1;
  ClipDirection dir = c ? c->dir : ClipDirection::Forward;
  int len = to - from + 1;
  int seq = dir == ClipDirection::PingPong && len > 1 ? len * 2 - 2 : len;
  auto frameAt = [&](int s) {
    s = std::clamp(s, 0, seq - 1);
    if (dir == ClipDirection::Reverse) return to - s;
    if (dir == ClipDirection::PingPong && s >= len) return to - (s - len + 1);
    return from + s;
  };
  if (playing && !finished && dt > 0) {
    time += (float)dt * speed;
    for (int guard = 0; guard < 64; guard++) {
      float dur = fps > 0 ? 1.0f / fps : std::max(a->frames[frameAt(step)].duration, 0.01f);
      if (time < dur) break;
      time -= dur;
      if (++step >= seq) {
        if (loop) step = 0;
        else {
          step = seq - 1;
          finished = true;
          time = 0;
          break;
        }
      }
    }
  }
  sp->animFrame = frameAt(step);
}

// ---- Tilemap --------------------------------------------------------------------------------------------------------
void Tilemap::resolve() {
  TilesetRef t = tileset.empty() ? nullptr : kosmos::tileset(tileset);
  if (t != ts) {
    ts = t;
    for (auto& [k, c] : chunks) c.visRev++;
  }
}

u16 Tilemap::get(int x, int y) const {
  auto it = chunks.find(key(floorDiv(x, CHUNK), floorDiv(y, CHUNK)));
  if (it == chunks.end()) return 0;
  int lx = x - it->second.c.x * CHUNK, ly = y - it->second.c.y * CHUNK;
  return it->second.t[ly * CHUNK + lx];
}

bool Tilemap::set(int x, int y, u16 id) {
  int cx = floorDiv(x, CHUNK), cy = floorDiv(y, CHUNK);
  u64 k = key(cx, cy);
  auto it = chunks.find(k);
  if (it == chunks.end()) {
    if (!id) return false;
    Chunk nc;
    nc.c = ivec2(cx, cy);
    it = chunks.emplace(k, std::move(nc)).first;
  }
  Chunk& c = it->second;
  int lx = x - cx * CHUNK, ly = y - cy * CHUNK;
  u16& cell = c.t[ly * CHUNK + lx];
  if (cell == id) return false;
  c.count += (id != 0) - (cell != 0);
  cell = id;
  c.saved.clear();   // no longer what was last saved/loaded (undo and stop must restore it)
  c.rev++;
  c.visRev++;
  rev++;
  // the autotile of the 8 neighbours may change: redraw neighbouring chunks when the cell is on an edge
  if (lx == 0 || ly == 0 || lx == CHUNK - 1 || ly == CHUNK - 1)
    for (int dy = -1; dy <= 1; dy++)
      for (int dx = -1; dx <= 1; dx++) {
        if (!dx && !dy) continue;
        int nx = floorDiv(x + dx, CHUNK), ny = floorDiv(y + dy, CHUNK);
        if (nx == cx && ny == cy) continue;
        if (auto n = chunks.find(key(nx, ny)); n != chunks.end()) n->second.visRev++;
      }
  return true;
}

bool Tilemap::bounds(ivec2& mn, ivec2& mx) const {
  bool any = false;
  mn = ivec2(INT32_MAX), mx = ivec2(INT32_MIN);
  for (auto& [k, c] : chunks) {
    if (!c.count) continue;
    for (int i = 0; i < CHUNK * CHUNK; i++)
      if (c.t[i]) {
        ivec2 p = c.c * CHUNK + ivec2(i % CHUNK, i / CHUNK);
        mn = glm::min(mn, p), mx = glm::max(mx, p);
        any = true;
      }
  }
  return any;
}

int Tilemap::fill(int x, int y, u16 id, int maxCells) {
  u16 target = get(x, y);
  if (target == id) return 0;
  ivec2 mn, mx;
  if (!bounds(mn, mx)) mn = mx = ivec2(x, y);
  mn = glm::min(mn, ivec2(x, y)), mx = glm::max(mx, ivec2(x, y));   // an endless map: an empty region fills its used area
  std::deque<ivec2> q{ivec2(x, y)};
  std::unordered_map<u64, bool> seen;
  int n = 0;
  while (!q.empty() && n < maxCells) {
    ivec2 p = q.front();
    q.pop_front();
    if (p.x < mn.x || p.y < mn.y || p.x > mx.x || p.y > mx.y) continue;
    u64 k = key(p.x, p.y);
    if (seen.count(k) || get(p.x, p.y) != target) continue;
    seen[k] = true;
    set(p.x, p.y, id);
    n++;
    q.push_back(p + ivec2(1, 0));
    q.push_back(p - ivec2(1, 0));
    q.push_back(p + ivec2(0, 1));
    q.push_back(p - ivec2(0, 1));
  }
  return n;
}

void Tilemap::clearAll() {
  for (auto& [k, c] : chunks) {
    std::fill(c.t.begin(), c.t.end(), 0);
    c.count = 0;
    c.saved.clear();
    c.rev++;
    c.visRev++;
  }
  rev++;
}

int Tilemap::tileCount() const {
  int n = 0;
  for (auto& [k, c] : chunks) n += c.count;
  return n;
}

ivec2 Tilemap::cellAt(const Scene& s, dvec3 world) const {
  WorldXf xf = entity ? s.world(entity) : WorldXf{};
  dvec3 l = xf.toLocal(world);
  double cs = std::max(cellSize, 1e-4f);
  return ivec2((int)std::floor(l.x / cs), (int)std::floor(l.y / cs));
}
dvec3 Tilemap::cellCenter(const Scene& s, ivec2 c) const {
  WorldXf xf = entity ? s.world(entity) : WorldXf{};
  return xf.toWorld(dvec3((c.x + 0.5) * cellSize, (c.y + 0.5) * cellSize, 0));
}

void Tilemap::onEdited(Scene&, const Field&) {
  resolve();
  for (auto& [k, c] : chunks) c.visRev++, c.rev++;
  rev++;
}

void Tilemap::onRemove(Scene&) {
  for (auto& [k, c] : chunks)
    if (c.gpuBuf) releaseGpuBuffer(c.gpuBuf), c.gpuBuf = 0;
}

// chunk data: runs of (count, id) as u16 pairs, base64
static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static std::string b64enc(const std::vector<u8>& d) {
  std::string o;
  o.reserve((d.size() + 2) / 3 * 4);
  for (size_t i = 0; i < d.size(); i += 3) {
    u32 v = d[i] << 16 | (i + 1 < d.size() ? d[i + 1] << 8 : 0) | (i + 2 < d.size() ? d[i + 2] : 0);
    o += B64[(v >> 18) & 63];
    o += B64[(v >> 12) & 63];
    o += i + 1 < d.size() ? B64[(v >> 6) & 63] : '=';
    o += i + 2 < d.size() ? B64[v & 63] : '=';
  }
  return o;
}
static std::vector<u8> b64dec(const std::string& s) {
  static int T[256];
  static bool init = false;
  if (!init) {
    for (int& t : T) t = -1;
    for (int i = 0; i < 64; i++) T[(u8)B64[i]] = i;
    init = true;
  }
  std::vector<u8> o;
  u32 v = 0;
  int bits = 0;
  for (char ch : s) {
    int x = T[(u8)ch];
    if (x < 0) continue;
    v = (v << 6) | x;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      o.push_back((u8)(v >> bits));
    }
  }
  return o;
}
static std::string encodeChunk(const Tilemap::Chunk& c) {
  std::vector<u8> d;
  for (int i = 0; i < Tilemap::CHUNK * Tilemap::CHUNK;) {
    u16 id = c.t[i];
    int n = 1;
    while (i + n < Tilemap::CHUNK * Tilemap::CHUNK && c.t[i + n] == id && n < 65535) n++;
    d.insert(d.end(), {(u8)(n & 255), (u8)(n >> 8), (u8)(id & 255), (u8)(id >> 8)});
    i += n;
  }
  return b64enc(d);
}
static bool decodeChunk(const std::string& s, std::vector<u16>& t) {
  std::vector<u8> d = b64dec(s);
  t.assign(Tilemap::CHUNK * Tilemap::CHUNK, 0);
  size_t i = 0;
  for (size_t p = 0; p + 3 < d.size(); p += 4) {
    int n = d[p] | d[p + 1] << 8;
    u16 id = (u16)(d[p + 2] | d[p + 3] << 8);
    for (int k = 0; k < n && i < t.size(); k++) t[i++] = id;
  }
  return i == t.size();
}

void Tilemap::save(json& j) const {
  json arr = json::array();
  std::vector<u64> keys;
  for (auto& [k, c] : chunks)
    if (c.count) keys.push_back(k);
  std::sort(keys.begin(), keys.end());
  for (u64 k : keys) {
    auto& c = const_cast<Chunk&>(chunks.at(k));
    c.saved = encodeChunk(c);
    arr.push_back({{"c", {c.c.x, c.c.y}}, {"d", c.saved}});
  }
  j["chunks"] = arr;
}

void Tilemap::load(Scene&, const json& j) {
  resolve();
  std::unordered_map<u64, bool> present;
  if (j.contains("chunks"))
    for (auto& cj : j["chunks"]) {
      if (!cj.contains("c") || !cj.contains("d")) continue;
      int cx = cj["c"][0].get<int>(), cy = cj["c"][1].get<int>();
      u64 k = key(cx, cy);
      present[k] = true;
      const std::string& d = cj["d"].get_ref<const std::string&>();
      auto it = chunks.find(k);
      if (it != chunks.end() && it->second.saved == d && it->second.count) continue;   // unchanged (undo, stop)
      Chunk& c = chunks[k];
      c.c = ivec2(cx, cy);
      decodeChunk(d, c.t);
      c.count = (int)std::count_if(c.t.begin(), c.t.end(), [](u16 v) { return v != 0; });
      c.saved = d;
      c.rev++;
      c.visRev++;
      for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
          if (auto n = chunks.find(key(cx + dx, cy + dy)); n != chunks.end()) n->second.visRev++;
    }
  for (auto& [k, c] : chunks)
    if (!present.count(k) && c.count) {
      std::fill(c.t.begin(), c.t.end(), 0);
      c.count = 0;
      c.saved.clear();
      c.rev++;
      c.visRev++;
    }
  rev++;
}

// ---- Camera2D -------------------------------------------------------------------------------------------------------
void Camera2D::update(Scene& sc, double dt) {
  Engine& en = engine();
  if (!sc.playing || !entity || !entity->enabled || player < 0 || player >= (int)en.players.size()) {
    snapped = false;
    return;
  }
  LocalPlayer& lp = en.players[player];
  WorldXf self = sc.world(entity);
  u32 tid = target ? (u32)target : lp.entity;
  static std::unordered_map<const Camera2D*, u32> lastTarget;
  if (lastTarget[this] != tid) snapped = false, lastTarget[this] = tid;
  dvec2 want(self.pos.x, self.pos.y);
  if (Entity* t = tid && tid != entity->id ? sc.get(tid) : nullptr) {
    dvec3 p = sc.world(t).pos + dvec3(offset);
    want = dvec2(p.x, p.y);
  }
  int vh = lp.view.size.y > 0 ? lp.view.size.y : lp.rect.w;
  int vw = lp.view.size.x > 0 ? lp.view.size.x : lp.rect.z;
  float h = size / std::max(zoom, 0.01f);
  double pixel = 0;
  if (pixelPerfect && vh > 0 && pixelsPerUnit > 0) {
    float scale = std::max(1.0f, std::round(vh / (h * pixelsPerUnit)));
    h = vh / (scale * pixelsPerUnit);
    pixel = 1.0 / (scale * pixelsPerUnit);
  }
  float aspect = vh > 0 ? vw / (float)vh : 16.0f / 9.0f;
  if (limits) {   // keep the view inside the level box (centre it when the box is smaller than the view)
    double hw = h * aspect * 0.5, hh = h * 0.5;
    want.x = maxX - minX < 2 * hw ? (minX + maxX) * 0.5 : std::clamp(want.x, (double)minX + hw, (double)maxX - hw);
    want.y = maxY - minY < 2 * hh ? (minY + maxY) * 0.5 : std::clamp(want.y, (double)minY + hh, (double)maxY - hh);
  }
  if (!snapped) cur = want, snapped = true;
  else if (smoothing > 0) cur += (want - cur) * (1.0 - std::exp(-smoothing * std::max(dt, 0.0)));
  else cur = want;
  dvec2 c = cur;
  if (pixel > 0) c = glm::round(c / pixel) * pixel;
  lp.cam.ortho = true;
  lp.cam.orthoHeight = h;
  lp.cam.pos = dvec3(c.x, c.y, self.pos.z);
  lp.cam.rot = dquat(1, 0, 0, 0);
  viewHeight = h;
}

// ---- registration ---------------------------------------------------------------------------------------------------
static Entity* entityArg(const std::string& s) {
  Scene& sc = engine().scene;
  if (!s.empty() && std::all_of(s.begin(), s.end(), ::isdigit))
    if (Entity* e = sc.get((u32)std::stoul(s))) return e;
  return sc.find(s);
}
static Tilemap* tilemapArg(const std::vector<std::string>& a, size_t i) {   // an entity argument, else the selection / first
  Scene& sc = engine().scene;
  if (a.size() > i)
    if (Entity* e = entityArg(a[i])) return e->get<Tilemap>();
  if (Entity* e = sc.get(editorSelection()); e && e->get<Tilemap>()) return e->get<Tilemap>();
  Tilemap* best = nullptr;
  for (auto& [id, e] : sc.entities())
    if (Tilemap* t = e->get<Tilemap>(); t && t->collision && (!best || id < best->entity->id)) best = t;
  return best;
}

static void registerComponents2D() {
  {
    ComponentType t{"Sprite", "2D", "A textured quad in the XY plane: a PNG (or a region of it) or a frame of a sprite atlas (Aseprite JSON). Sorted by layer/order, lit by 2D lights.", {},
                    [] { return std::make_unique<Sprite>(); }};
    t.fields = {KFIELD(Sprite, texture, FieldType::String, 0, 0, "PNG or atlas JSON, relative to the project"),
                KFIELD(Sprite, frame, FieldType::String, 0, 0, "atlas frame name or index"),
                inGroup(KFIELD(Sprite, regionX, FieldType::Int), "Region (PNG)"), inGroup(KFIELD(Sprite, regionY, FieldType::Int), "Region (PNG)"),
                inGroup(KFIELD(Sprite, regionW, FieldType::Int, 0, 0, "0: the whole image"), "Region (PNG)"), inGroup(KFIELD(Sprite, regionH, FieldType::Int), "Region (PNG)"),
                KFIELD(Sprite, pixelsPerUnit, FieldType::Float, 1, 256, "texels per metre"),
                KFIELD(Sprite, pivotX, FieldType::Float, 0, 1), KFIELD(Sprite, pivotY, FieldType::Float, 0, 1),
                KFIELD(Sprite, flipX, FieldType::Bool), KFIELD(Sprite, flipY, FieldType::Bool),
                KFIELD(Sprite, color, FieldType::Color), KFIELD(Sprite, alpha, FieldType::Float, 0, 1),
                inGroup(KFIELD(Sprite, layer, FieldType::Int, -100, 100, "sorting layer: lower draws first"), "Sorting"),
                inGroup(KFIELD(Sprite, order, FieldType::Int, 0, 0, "order within the layer"), "Sorting"),
                inGroup(KFIELD(Sprite, ySort, FieldType::Bool, 0, 0, "lower y draws in front (top-down games)"), "Sorting"),
                inGroup(KFIELD(Sprite, lit, FieldType::Bool, 0, 0, "lit by 2D lights (off: full bright)"), "Lighting"),
                inGroup(KFIELD(Sprite, emissive, FieldType::Float, 0, 4, "glows by itself"), "Lighting"),
                inGroup(KFIELD(Sprite, normalMap, FieldType::String, 0, 0, "optional normal map (same layout)"), "Lighting"),
                enumField(KFIELD(Sprite, filter, FieldType::Enum), {"Nearest", "Linear"}),
                KFIELD(Sprite, parallax, FieldType::Float, 0, 2, "1 moves with the world, 0 stays with the camera"),
                KFIELD(Sprite, repeatX, FieldType::Float, 0, 0, "tile the frame across the quad"), KFIELD(Sprite, repeatY, FieldType::Float)};
    registerComponentType(t);
  }
  {
    ComponentType t{"SpriteAnimator", "2D", "Plays the Sprite's atlas clips (Aseprite tags, frame durations). Game code sets `clip`.", {},
                    [] { return std::make_unique<SpriteAnimator>(); }};
    t.fields = {KFIELD(SpriteAnimator, clip, FieldType::String, 0, 0, "tag name; empty: every frame"), KFIELD(SpriteAnimator, speed, FieldType::Float, 0, 4),
                KFIELD(SpriteAnimator, loop, FieldType::Bool), KFIELD(SpriteAnimator, playing, FieldType::Bool),
                KFIELD(SpriteAnimator, fps, FieldType::Float, 0, 60, "> 0: overrides the atlas durations")};
    registerComponentType(t);
  }
  {
    ComponentType t{"Tilemap", "2D", "A layer of tiles in 32x32 chunks (endless). Tileset JSON: look, autotiles, solidity, glowing tiles. Solid tiles collide; dig and place while playing.", {},
                    [] { return std::make_unique<Tilemap>(); }};
    t.fields = {KFIELD(Tilemap, tileset, FieldType::String, 0, 0, "tileset JSON, relative to the project"),
                KFIELD(Tilemap, cellSize, FieldType::Float, 0.05f, 8, "metres per tile"),
                inGroup(KFIELD(Tilemap, layer, FieldType::Int, -100, 100), "Sorting"), inGroup(KFIELD(Tilemap, order, FieldType::Int), "Sorting"),
                KFIELD(Tilemap, color, FieldType::Color), KFIELD(Tilemap, alpha, FieldType::Float, 0, 1),
                KFIELD(Tilemap, collision, FieldType::Bool, 0, 0, "solid tiles collide (2D physics)"),
                KFIELD(Tilemap, occluder, FieldType::Bool, 0, 0, "solid tiles cast shadows from 2D lights with shadows on"),
                KFIELD(Tilemap, lit, FieldType::Bool), KFIELD(Tilemap, parallax, FieldType::Float, 0, 2)};
    registerComponentType(t);
  }
  {
    ComponentType t{"Camera2D", "2D", "While playing: an orthographic camera for a local player. Follows a target, zooms, pixel-perfect, limits.", {},
                    [] { return std::make_unique<Camera2D>(); }};
    t.fields = {KFIELD(Camera2D, size, FieldType::Float, 1, 200, "visible height (m)"), KFIELD(Camera2D, zoom, FieldType::Float, 0.1f, 8),
                KFIELD(Camera2D, pixelPerfect, FieldType::Bool, 0, 0, "whole screen pixels per texel"), KFIELD(Camera2D, pixelsPerUnit, FieldType::Float, 1, 256),
                inGroup(KFIELD(Camera2D, target, FieldType::Int, 0, 0, "entity id to follow (0: the player)"), "Follow"),
                inGroup(KFIELD(Camera2D, offset, FieldType::Vec3), "Follow"), inGroup(KFIELD(Camera2D, smoothing, FieldType::Float, 0, 30, "1/s; 0 = rigid"), "Follow"),
                inGroup(KFIELD(Camera2D, limits, FieldType::Bool), "Limits"), inGroup(KFIELD(Camera2D, minX, FieldType::Float), "Limits"),
                inGroup(KFIELD(Camera2D, maxX, FieldType::Float), "Limits"), inGroup(KFIELD(Camera2D, minY, FieldType::Float), "Limits"),
                inGroup(KFIELD(Camera2D, maxY, FieldType::Float), "Limits"),
                KFIELD(Camera2D, background, FieldType::Color), KFIELD(Camera2D, clearBackground, FieldType::Bool),
                KFIELD(Camera2D, player, FieldType::Int, 0, 3, "local player index")};
    registerComponentType(t);
  }
  {
    ComponentType t{"Light2D", "2D", "Lights sprites and tiles: point (radius, falloff), directional, or ambient (the base light everywhere; none = full bright).", {},
                    [] { return std::make_unique<Light2D>(); }};
    t.fields = {enumField(KFIELD(Light2D, type, FieldType::Enum), {"Point", "Directional", "Ambient"}), KFIELD(Light2D, color, FieldType::Color),
                KFIELD(Light2D, intensity, FieldType::Float, 0, 8), KFIELD(Light2D, radius, FieldType::Float, 0.1f, 64, "point: metres"),
                KFIELD(Light2D, falloff, FieldType::Float, 0.2f, 4), KFIELD(Light2D, height, FieldType::Float, 0.05f, 8, "above the plane (normal maps)"),
                KFIELD(Light2D, angle, FieldType::Angle, -180, 180, "directional: travel direction"), KFIELD(Light2D, flicker, FieldType::Bool),
                inGroup(KFIELD(Light2D, shadows, FieldType::Bool, 0, 0, "point: LightOccluder2D shapes and occluder tilemaps cast shadows"), "Shadows"),
                inGroup(KFIELD(Light2D, shadowSoftness, FieldType::Float, 0, 1, "0 hard edges .. 1 very soft"), "Shadows"),
                inGroup(KFIELD(Light2D, shadowStrength, FieldType::Float, 0, 1, "1: dark shadows; less lets light through"), "Shadows")};
    registerComponentType(t);
  }
  {
    ComponentType t{"LightOccluder2D", "2D", "Blocks 2D light: lights with shadows on cast shadows behind it. Its shape is the entity's Collider2D, or its own outline (edit the points in the 2D view).", {},
                    [] { return std::make_unique<LightOccluder2D>(); }};
    t.fields = {KFIELD(LightOccluder2D, useCollider, FieldType::Bool, 0, 0, "the outline of this entity's Collider2D (off: its own points)"),
                KFIELD(LightOccluder2D, closed, FieldType::Bool, 0, 0, "own points: the last joins the first (off: a line)"),
                KFIELD(LightOccluder2D, litItself, FieldType::Bool, 0, 0, "its own shape stays lit: only the edges facing away from a light cast")};
    registerComponentType(t);
  }
  {
    ComponentType t{"Body2D", "2D Physics", "A Box2D body (static, kinematic, dynamic) in the XY plane; colliders on it and its children shape it.", {},
                    [] { return std::make_unique<Body2D>(); }};
    t.fields = {enumField(KFIELD(Body2D, type, FieldType::Enum), {"Static", "Kinematic", "Dynamic"}), KFIELD(Body2D, gravityScale, FieldType::Float, -4, 4),
                KFIELD(Body2D, linearDamping, FieldType::Float, 0, 10), KFIELD(Body2D, angularDamping, FieldType::Float, 0, 10),
                KFIELD(Body2D, fixedRotation, FieldType::Bool), KFIELD(Body2D, bullet, FieldType::Bool, 0, 0, "continuous collision against moving bodies"),
                KFIELD(Body2D, canSleep, FieldType::Bool), KFIELD(Body2D, velocity, FieldType::Vec3, 0, 0, "starting velocity (x, y)")};
    registerComponentType(t);
  }
  {
    ComponentType t{"Collider2D", "2D Physics", "A 2D shape (box, circle, capsule) on this entity's Body2D or the nearest Body2D above it (none: static).", {},
                    [] { return std::make_unique<Collider2D>(); }};
    t.fields = {enumField(KFIELD(Collider2D, shape, FieldType::Enum), {"Box", "Circle", "Capsule", "Polygon"}),
                KFIELD(Collider2D, size, FieldType::Vec3, 0, 0, "box: half extents; circle: radius (x); capsule: radius (x), half height (y)"),
                KFIELD(Collider2D, offset, FieldType::Vec3), KFIELD(Collider2D, radius, FieldType::Float, 0, 1, "box: rounded corners"),
                KFIELD(Collider2D, density, FieldType::Float, 0, 20), KFIELD(Collider2D, friction, FieldType::Float, 0, 2),
                KFIELD(Collider2D, restitution, FieldType::Float, 0, 1), KFIELD(Collider2D, sensor, FieldType::Bool, 0, 0, "trigger: TriggerEnter/Exit events"),
                inGroup(KFIELD(Collider2D, category, FieldType::Int, 0, 0, "bits this shape is"), "Filter"),
                inGroup(KFIELD(Collider2D, mask, FieldType::Int, 0, 0, "bits it collides with (-1 all)"), "Filter"),
                KFIELD(Collider2D, oneWay, FieldType::Bool, 0, 0, "a one-way platform: things pass up through it and land on its top (the entity's +y)")};
    registerComponentType(t);
  }
  {
    ComponentType t{"Joint2D", "2D Physics", "Joins this entity's 2D body to another's (or the world): distance, revolute, prismatic, weld, wheel.", {},
                    [] { return std::make_unique<Joint2D>(); }};
    t.fields = {enumField(KFIELD(Joint2D, type, FieldType::Enum), {"Distance", "Revolute", "Prismatic", "Weld", "Wheel"}),
                KFIELD(Joint2D, other, FieldType::Int, 0, 0, "entity id of the other body (0 = the world)"),
                KFIELD(Joint2D, anchor, FieldType::Vec3, 0, 0, "this entity's space"), KFIELD(Joint2D, otherAnchor, FieldType::Vec3, 0, 0, "the other's space (world: world space)"),
                KFIELD(Joint2D, axis, FieldType::Vec3, 0, 0, "prismatic/wheel axis"), KFIELD(Joint2D, collideConnected, FieldType::Bool),
                inGroup(KFIELD(Joint2D, limits, FieldType::Bool), "Limits"), inGroup(KFIELD(Joint2D, lower, FieldType::Float), "Limits"),
                inGroup(KFIELD(Joint2D, upper, FieldType::Float), "Limits"),
                inGroup(KFIELD(Joint2D, motor, FieldType::Bool), "Motor"), inGroup(KFIELD(Joint2D, motorSpeed, FieldType::Float), "Motor"),
                inGroup(KFIELD(Joint2D, maxMotorForce, FieldType::Float), "Motor"),
                inGroup(KFIELD(Joint2D, stiffness, FieldType::Float, 0, 30, "spring Hz (0: rigid)"), "Spring"), inGroup(KFIELD(Joint2D, damping, FieldType::Float, 0, 2), "Spring"),
                KFIELD(Joint2D, length, FieldType::Float, 0, 0, "distance: rest length (0: as placed)"), KFIELD(Joint2D, breakForce, FieldType::Float, 0, 0, "N (0: unbreakable)")};
    registerComponentType(t);
  }
}

static void registerCommands2D() {
  registerCommand("sprite.spawn", "sprite.spawn <png|atlas.json> [x y] [pixelsPerUnit]: a Sprite entity", [](auto& a) {
    if (a.size() < 2) return fail("sprite.spawn <texture> [x y] [ppu]");
    dvec3 at(0);
    if (a.size() > 3) at = dvec3(std::stod(a[2]), std::stod(a[3]), 0);
    u32 id = spawnSprite2D(a[1], at);
    if (a.size() > 4)
      if (Sprite* s = engine().scene.get(id)->get<Sprite>()) s->pixelsPerUnit = std::stof(a[4]);
    return json{{"id", id}};
  });
  auto cellArgs = [](const std::vector<std::string>& a, size_t i, ivec2& c) {
    if (a.size() < i + 2) return false;
    c = ivec2(std::stoi(a[i]), std::stoi(a[i + 1]));
    return true;
  };
  registerCommand("tile.get", "tile.get x y [tilemap]: the tile id in a cell", [=](auto& a) {
    ivec2 c;
    Tilemap* t = tilemapArg(a, 3);
    if (!t || !cellArgs(a, 1, c)) return fail("tile.get x y [tilemap]");
    return json{{"id", t->get(c.x, c.y)}};
  });
  registerCommand("tile.set", "tile.set x y id [tilemap]: place a tile (0 digs); collision follows at once while playing", [=](auto& a) {
    ivec2 c;
    Tilemap* t = tilemapArg(a, 4);
    if (!t || !cellArgs(a, 1, c) || a.size() < 4) return fail("tile.set x y id [tilemap]");
    editorPushUndo("tile.set");
    bool ch = t->set(c.x, c.y, (u16)std::stoi(a[3]));
    return json{{"changed", ch}, {"tiles", t->tileCount()}};
  });
  registerCommand("tile.dig", "tile.dig x y [radius] [tilemap]: clear the cells within radius (tiles) of a cell", [=](auto& a) {
    ivec2 c;
    Tilemap* t = tilemapArg(a, 4);
    if (!t || !cellArgs(a, 1, c)) return fail("tile.dig x y [radius] [tilemap]");
    int r = a.size() > 3 ? std::stoi(a[3]) : 0, n = 0;
    editorPushUndo("tile.dig");
    for (int y = -r; y <= r; y++)
      for (int x = -r; x <= r; x++)
        if (x * x + y * y <= r * r + r) n += t->set(c.x + x, c.y + y, 0);
    return json{{"dug", n}};
  });
  registerCommand("tile.fill", "tile.fill x y id [tilemap]: flood-fill the region under a cell", [=](auto& a) {
    ivec2 c;
    Tilemap* t = tilemapArg(a, 4);
    if (!t || !cellArgs(a, 1, c) || a.size() < 4) return fail("tile.fill x y id [tilemap]");
    editorPushUndo("tile.fill");
    return json{{"filled", t->fill(c.x, c.y, (u16)std::stoi(a[3]))}};
  });
  registerCommand("tile.at", "tile.at x y [tilemap]: the cell and tile under a world point", [](auto& a) {
    Tilemap* t = tilemapArg(a, 3);
    if (!t || a.size() < 3) return fail("tile.at wx wy [tilemap]");
    ivec2 c = t->cellAt(engine().scene, dvec3(std::stod(a[1]), std::stod(a[2]), 0));
    return json{{"cell", {c.x, c.y}}, {"id", t->get(c.x, c.y)}};
  });
  registerCommand("tilemap.info", "tilemap.info [tilemap]: tiles, chunks, bounds, tileset", [](auto& a) {
    Tilemap* t = tilemapArg(a, 1);
    if (!t) return fail("no tilemap");
    ivec2 mn(0), mx(0);
    t->bounds(mn, mx);
    json tiles = json::array();
    if (t->ts)
      for (auto& d : t->ts->tiles) tiles.push_back({{"id", d.id}, {"name", d.name}, {"solid", d.solid}});
    return json{{"entity", t->entity->id}, {"tiles", t->tileCount()}, {"chunks", t->chunks.size()}, {"min", {mn.x, mn.y}}, {"max", {mx.x, mx.y}},
                {"tileset", t->tileset}, {"defs", tiles}};
  });
  registerCommand("light2d.ambient", "light2d.ambient r g b: the scene's ambient Light2D colour (made if missing)", [](auto& a) {
    if (a.size() < 4) return fail("light2d.ambient r g b");
    Scene& sc = engine().scene;
    Light2D* amb = nullptr;
    for (auto& [id, e] : sc.entities())
      if (Light2D* l = e->get<Light2D>(); l && l->type == Light2DType::Ambient) amb = l;
    if (!amb) {
      Entity* e = sc.create("Ambient Light");
      amb = sc.add<Light2D>(e);
      amb->type = Light2DType::Ambient;
      amb->intensity = 1;
    }
    amb->color = vec3(std::stof(a[1]), std::stof(a[2]), std::stof(a[3]));
    return json{{"entity", amb->entity->id}};
  });
  registerCommand("twod.stats", "2D numbers: sprites, tiles, batches, lights, ms; 2D physics bodies, shapes, step ms", [](auto&) {
    auto& r = render2DStats();
    auto& p = physics2d::stats();
    return json{{"render", {{"sprites", r.sprites}, {"spritesDrawn", r.spritesDrawn}, {"chunks", r.chunks}, {"chunksDrawn", r.chunksDrawn},
                            {"tilesDrawn", r.tilesDrawn}, {"batches", r.batches}, {"lights", r.lights}, {"chunkUploads", r.chunkUploads},
                            {"shadowLights", r.shadowLights}, {"occluderEdges", r.occluderEdges},
                            {"cpuMs", r.cpuMs}, {"gpuMs", r.gpuMs}}},
                {"physics", {{"active", physics2d::active()}, {"bodies", p.bodies}, {"awake", p.awake}, {"shapes", p.shapes}, {"joints", p.joints},
                             {"tileBodies", p.tileBodies}, {"tileShapes", p.tileShapes}, {"contacts", p.contacts}, {"stepMs", p.stepMs},
                             {"tileBuildMs", p.tileBuildMs}}},
                {"fps", engine().fps}, {"frameMs", engine().frameMs}, {"gpuMs3D", renderer().stats.gpuMs}};
  });
  registerCommand("twod.mode", "twod.mode [on|off]: the editor viewport in 2D (orthographic, 2D tools)", [](auto& a) {
    if (a.size() > 1) setEditor2DMode(a[1] == "on" || a[1] == "1");
    return json(editor2DMode());
  });
  registerCommand("cam2d.set", "cam2d.set x y [height]: the editor's 2D view (2D mode on)", [](auto& a) {
    if (a.size() < 3) return fail("cam2d.set x y [height]");
    setEditor2DMode(true);
    Camera& c = engine().editorCam;
    c.pos.x = std::stod(a[1]);
    c.pos.y = std::stod(a[2]);
    if (a.size() > 3) c.orthoHeight = std::stof(a[3]);
    return json{{"pos", {c.pos.x, c.pos.y}}, {"height", c.orthoHeight}};
  });
  registerCommand("anim2d.play", "anim2d.play <entity> <clip>: switch a SpriteAnimator's clip", [](auto& a) {
    Entity* e = a.size() > 2 ? entityArg(a[1]) : nullptr;
    SpriteAnimator* an = e ? e->get<SpriteAnimator>() : nullptr;
    if (!an) return fail("anim2d.play <entity> <clip>");
    an->play(a[2], true);
    return json(an->clip);
  });
}

void registerTwoD() {
  registerComponents2D();
  registerCommands2D();
  registerTwoDRender();
  registerTwoDPhysics();
  registerTwoDEditor();
  registerTwoDTemplate();
  engine().addUpdateHook([](double) { pollAssets2D(); });
}

}  // namespace kosmos
