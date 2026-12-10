// character.cpp: (polishA) modular characters: see character.h.
#include "character.h"
#include "creature_move.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <sstream>

#include "app.h"
#include "assets.h"
#include "graphics.h"
#include "net.h"
#include "ui.h"

namespace fs = std::filesystem;

namespace kosmos {

namespace {

const Entity* bodyEntityOf(const Scene& sc, const Entity& e, u32 body) {
  if (body) return sc.get(body);
  return e.parent ? sc.get(e.parent) : nullptr;
}
const Model* modelOf(const Entity* e) {
  const MeshRenderer* mr = e ? e->get<MeshRenderer>() : nullptr;
  return mr && mr->ref && mr->ref->ready() ? mr->ref.get() : nullptr;
}
std::string lowerS(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
// bone names match exactly, else ignoring case and a "prefix:" (mixamorig:Hips = Hips)
std::string boneKey(const std::string& n) {
  size_t c = n.rfind(':');
  return lowerS(c == std::string::npos ? n : n.substr(c + 1));
}

}  // namespace

// ---- SkinnedPart ------------------------------------------------------------------------------------------------------
bool skinnedPartPose(const Scene& sc, const Entity& e, const Model& m, const mat4*& outNodes, const mat4*& outJoints) {
  const SkinnedPart* sp = e.get<SkinnedPart>();
  if (!sp || m.jointCount == 0) return false;
  const Entity* be = bodyEntityOf(sc, e, sp->body);
  const Model* bm = modelOf(be);
  if (!bm) return false;
  if (sp->bound != &m || sp->boundVersion != m.version || sp->boundBody != bm || sp->boundBodyVersion != bm->version) {   // bind by names
    std::map<std::string, int> byName;
    for (size_t i = 0; i < bm->nodes.size(); i++) byName.emplace(boneKey(bm->nodes[i].name), (int)i);
    sp->map.assign(m.nodes.size(), -1);
    sp->bonesBound = 0;
    for (size_t i = 0; i < m.nodes.size(); i++)
      if (auto it = byName.find(boneKey(m.nodes[i].name)); it != byName.end()) sp->map[i] = it->second, sp->bonesBound++;
    sp->bound = &m, sp->boundVersion = m.version, sp->boundBody = bm, sp->boundBodyVersion = bm->version;
  }
  // the body's pose (animated, else its rest), then the part's nodes: bound ones take the body's, the others hang
  // from their parent in the part's own rest pose
  const Animator* an = be->get<Animator>();
  bool animated = an && an->valid && an->model == bm && an->nodes.size() == bm->nodes.size();
  size_t n = m.nodes.size();
  sp->nodes.assign(n, mat4(1));
  std::vector<u8> done(n, 0);
  std::vector<int> chain;
  for (size_t i = 0; i < n; i++) {
    if (done[i]) continue;
    chain.clear();
    for (int c = (int)i; c >= 0 && !done[c]; c = m.nodes[c].parent) chain.push_back(c);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
      int c = *it;
      int b = sp->map[c];
      if (b >= 0) sp->nodes[c] = animated ? an->nodes[b] : bm->nodes[b].global;
      else {
        const ModelNode& nd = m.nodes[c];
        mat4 local = glm::translate(mat4(1), nd.t) * glm::mat4_cast(nd.r) * glm::scale(mat4(1), nd.s);
        sp->nodes[c] = nd.parent >= 0 ? sp->nodes[nd.parent] * local : local;
      }
      done[c] = 1;
    }
  }
  sp->joints.resize(m.jointCount);
  for (size_t s = 0; s < m.skins.size(); s++) {
    const Skin& sk = m.skins[s];
    int off = s < m.skinOffset.size() ? m.skinOffset[s] : 0;
    for (size_t j = 0; j < sk.joints.size() && off + j < sp->joints.size(); j++) sp->joints[off + j] = sp->nodes[sk.joints[j]] * sk.inverseBind[j];
  }
  outNodes = sp->nodes.data();
  outJoints = sp->joints.data();
  return true;
}

bool skinnedPartShapes(const Scene& sc, const Entity& e, const Model& m, std::vector<float>& out) {
  const SkinnedPart* sp = e.get<SkinnedPart>();
  if (!sp || !sp->followShapes || m.morphCount == 0) return false;
  const Entity* be = bodyEntityOf(sc, e, sp->body);
  const Model* bm = modelOf(be);
  if (!bm || bm->morphCount == 0) return false;
  std::vector<float> bw;
  blendShapeWeights(*be, *bm, bw);
  std::vector<float> own;
  blendShapeWeights(e, m, own);   // (its own BlendShapes, for shapes the body does not have)
  out.assign((size_t)m.morphCount, 0.0f);
  bool any = false;
  for (int k = 0; k < m.morphCount; k++) {
    int b = bm->morphIndex(m.morphNames[k]);
    float w = b >= 0 && b < (int)bw.size() ? bw[b] : (k < (int)own.size() ? own[k] : 0.0f);
    out[k] = w, any |= std::abs(w) > 1e-5f;
  }
  if (!any) out.clear();
  return true;
}

// ---- Sockets (after the animation system: this frame's pose) ----------------------------------------------------------
namespace {

struct PendingLook {   // a player's look from its record, applied to that local player's entity (outside Scene::update)
  int local = 0;
  json look;
  double until = 0;   // kept a while: the world the server sends next replaces the player entity it came with
  u32 seen = 0;       // the local player's entity, and since when (applied once it has settled: a client's first
  double seenAt = 0;  // moments in a world are the network's)
};
std::vector<PendingLook> g_pendingRecords;
void lookFrom(CharacterLook& L, const json& j);
json lookJson(const CharacterLook& L);
bool applyPending(Scene& sc);

void updateSockets(double) {
  Scene& sc = engine().scene;
  applyPending(sc);
  for (auto& [id, ep] : sc.entities()) {
    Entity* e = ep.get();
    Socket* so = e->get<Socket>();
    if (!so || !e->enabled) continue;
    // the character: the given one, else the nearest ancestor with an animated (or skinned) model
    Entity* body = so->body ? sc.get(so->body) : nullptr;
    for (u32 p = e->parent; !body && p; p = sc.get(p) ? sc.get(p)->parent : 0)
      if (Entity* pe = sc.get(p); pe && modelOf(pe) && modelOf(pe)->jointCount > 0) body = pe;
    const Model* bm = modelOf(body);
    so->found = -1;
    if (!bm) continue;
    std::stringstream ss(so->bone);
    std::string want;
    while (so->found < 0 && std::getline(ss, want, '|'))
      for (size_t i = 0; i < bm->nodes.size(); i++)
        if (!want.empty() && boneKey(bm->nodes[i].name) == boneKey(want)) {
          so->found = (int)i;
          break;
        }
    if (so->found < 0) continue;
    const Animator* an = body->get<Animator>();
    mat4 bone = an && an->valid && an->model == bm && (size_t)so->found < an->nodes.size() ? an->nodes[so->found] : bm->nodes[so->found].global;
    mat4 off = glm::translate(mat4(1), so->offset) * glm::mat4_cast(glm::quat(glm::radians(so->rotation)));
    mat4 inModel = bone * off;   // the socket in the body's model space
    // to world (the body's transform), then to the socket entity's parent's frame
    WorldXf bw = sc.world(body);
    dvec3 pos = bw.pos + bw.rot * (dvec3(vec3(inModel[3])) * dvec3(body->scale));
    vec3 c0 = glm::normalize(vec3(inModel[0])), c1 = glm::normalize(vec3(inModel[1])), c2 = glm::normalize(vec3(inModel[2]));
    dquat rot = bw.rot * dquat(glm::quat_cast(mat3(c0, c1, c2)));
    WorldXf pw = e->parent ? sc.world(e->parent) : WorldXf{};
    Entity* parent = e->parent ? sc.get(e->parent) : nullptr;
    dvec3 local = pw.toLocal(pos);
    if (parent) local /= dvec3(parent->scale);
    e->pos = local;
    e->rot = glm::normalize(glm::inverse(pw.rot) * rot);
  }
}

// ---- CharacterLook ----------------------------------------------------------------------------------------------------
std::map<std::string, std::pair<i64, json>> g_defs;   // definition files, by path (with their time: hot reload)
const json& definitionOf(const std::string& path) {
  static const json none = json::object();
  if (path.empty()) return none;
  std::string f = fileExists(path) ? path : paths::projectFile(path);
  if (!fileExists(f)) f = paths::root() + "/" + path;
  i64 mt = fileMTime(f);
  auto& slot = g_defs[path];
  if (slot.first != mt) {
    json j;
    if (!loadJson(f, j) || !j.is_object()) {
      KWARN("character definition %s: cannot read", path.c_str());
      j = json::object();
    }
    slot = {mt, j};
  }
  return slot.second;
}
std::map<std::string, std::string> words(const std::string& s) {   // "a=b c=d" -> {a: b, c: d}
  std::map<std::string, std::string> m;
  std::stringstream ss(s);
  std::string w;
  while (ss >> w)
    if (size_t eq = w.find('='); eq != std::string::npos) m[w.substr(0, eq)] = w.substr(eq + 1);
  return m;
}
std::string joinWords(const std::map<std::string, std::string>& m) {
  std::string s;
  for (auto& [k, v] : m) s += (s.empty() ? "" : " ") + k + "=" + v;
  return s;
}
bool hexColour(const std::string& h, vec3& c) {
  std::string s = h.size() && h[0] == '#' ? h.substr(1) : h;
  if (s.size() != 6) return false;
  unsigned v = (unsigned)std::strtoul(s.c_str(), nullptr, 16);
  vec3 srgb = vec3((v >> 16) & 255, (v >> 8) & 255, v & 255) / 255.0f;
  for (int k = 0; k < 3; k++) c[k] = srgb[k] <= 0.04045f ? srgb[k] / 12.92f : std::pow((srgb[k] + 0.055f) / 1.055f, 2.4f);   // (tint: linear)
  return true;
}
// a list inside a definition, by reference (value() would hand back a temporary copy)
const json& arr(const json& j, const char* key) {
  static const json empty = json::array();
  if (!j.is_object()) return empty;
  auto it = j.find(key);
  return it != j.end() && it->is_array() ? *it : empty;
}
const json* findById(const json& arr, const std::string& id) {
  if (!arr.is_array()) return nullptr;
  for (auto& x : arr)
    if (x.value("id", std::string()) == id) return &x;
  return arr.empty() ? nullptr : &arr[0];
}
std::string modelRef(const std::string& p) {   // project-relative in the file -> root-relative (MeshRenderer.model)
  if (p.empty() || p[0] == '/' || p.rfind("projects/", 0) == 0 || p.rfind("data/", 0) == 0) return p;
  std::string abs = paths::projectFile(p), root = paths::root() + "/";
  return abs.rfind(root, 0) == 0 ? abs.substr(root.size()) : abs;
}
// a tint-mask material for a mask picture (materials/character/<name>.material.json, made once)
std::string maskMaterial(const std::string& mask) {
  if (mask.empty()) return "";
  std::string name = "materials/character/" + fs::path(mask).stem().string() + strf("_%08x", (unsigned)(hashString(mask) & 0xffffffffu)) + ".material.json";
  std::string f = paths::projectFile(name);
  if (!fileExists(f)) saveJson(f, json{{"shader", "data/materials/tint_mask.surface.glsl"}, {"params", {{"mask", mask}}}});
  return name;
}
Entity* childNamed(Scene& sc, Entity* e, const std::string& name) {
  for (u32 c : e->children)
    if (Entity* ce = sc.get(c); ce && ce->name == name) return ce;
  return nullptr;
}

// build the character's entities from its choices
void applyLook(Scene& sc, Entity* e, CharacterLook& L) {
  const json& d = definitionOf(L.definition);
  if (!d.is_object() || d.empty()) return;
  auto partSel = words(L.parts), colSel = words(L.colors), shapeSel = words(L.shapes);
  // body + skin
  const json* body = findById(arr(d, "bodies"), L.body);
  MeshRenderer* mr = e->get<MeshRenderer>();
  if (!mr) mr = sc.add<MeshRenderer>(e);
  if (!e->get<Animator>()) sc.add<Animator>(e);
  if (body && mr) {
    std::string m = modelRef(body->value("model", std::string()));
    if (mr->model != m) mr->model = m, mr->resolve();
    const json* skin = findById(arr(*body, "skins"), L.skin);
    mr->tint = vec3(1);
    std::string tex = skin ? skin->value("texture", std::string()) : "";
    if (mr->texture != tex) mr->texture = tex, mr->texRef.reset(), mr->resolve();
    vec3 c;
    if (skin && hexColour(skin->value("color", std::string()), c)) mr->tint = c;
    if (auto it = colSel.find("body"); it != colSel.end() && hexColour(it->second, c)) mr->tint = c;
  }
  // blend shapes (the parts follow by name)
  std::string set;
  for (auto& s : arr(d, "shapes")) {
    std::string id = s.value("id", std::string()), bs = s.value("blendShape", id);
    float v = s.value("default", 0.0f);
    if (auto it = shapeSel.find(id); it != shapeSel.end()) v = (float)std::atof(it->second.c_str());
    v = std::clamp(v, s.value("min", 0.0f), s.value("max", 1.0f));
    set += (set.empty() ? "" : " ") + bs + "=" + strf("%.3f", v);
  }
  if (!set.empty()) {
    BlendShapes* b = e->get<BlendShapes>();
    if (!b) b = sc.add<BlendShapes>(e);
    if (b) b->set = set, b->replace = true;
  }
  // slots: a child "part:<slot>" each (none: removed)
  for (auto& slot : arr(d, "slots")) {
    std::string sid = slot.value("id", std::string());
    const json& opts = arr(slot, "options");
    std::string want = partSel.count(sid) ? partSel[sid] : (opts.is_array() && !opts.empty() ? opts[0].value("id", std::string()) : "none");
    const json* o = findById(opts, want);
    // the option's model: one file, or one per body ({"slim": "...", "wide": "..."}: parts made for each body's shape)
    std::string model;
    if (o && o->contains("model")) {
      const json& mj = (*o)["model"];
      if (mj.is_string()) model = modelRef(mj.get<std::string>());
      else if (mj.is_object()) {
        std::string bid = body ? body->value("id", std::string()) : "";
        if (mj.contains(bid) && mj[bid].is_string()) model = modelRef(mj[bid].get<std::string>());
        else if (!mj.empty() && mj.begin()->is_string()) model = modelRef(mj.begin()->get<std::string>());
      }
    }
    Entity* pe = childNamed(sc, e, "part:" + sid);
    if (model.empty()) {
      if (pe) sc.destroy(pe->id);
      continue;
    }
    if (!pe) pe = sc.create("part:" + sid, e->id);
    if (!pe->get<SkinnedPart>()) sc.add<SkinnedPart>(pe);
    MeshRenderer* pm = pe->get<MeshRenderer>();
    if (!pm) pm = sc.add<MeshRenderer>(pe);
    if (!pm) continue;
    if (pm->model != model) pm->model = model, pm->resolve();
    pm->tint = vec3(1);
    vec3 c;
    std::string col = colSel.count(sid) ? colSel[sid] : (o ? o->value("color", std::string()) : "");
    if (col.empty() && slot.contains("colors") && slot["colors"].is_array() && !slot["colors"].empty()) col = slot["colors"][0].get<std::string>();
    if (o && o->value("tint", true) && hexColour(col, c)) pm->tint = c;
    pm->material = o ? maskMaterial(o->value("mask", std::string())) : "";
    std::string tex = o ? o->value("texture", std::string()) : "";
    if (pm->texture != tex) pm->texture = tex, pm->texRef.reset(), pm->resolve();
    pe->pos = dvec3(0), pe->rot = dquat(1, 0, 0, 0), pe->scale = vec3(1);
  }
  // sockets: a child "socket:<id>" each (kept: what hangs on them stays)
  for (auto& s : arr(d, "sockets")) {
    std::string id = s.value("id", std::string());
    if (id.empty()) continue;
    Entity* se = childNamed(sc, e, "socket:" + id);
    if (!se) se = sc.create("socket:" + id, e->id);
    Socket* so = se->get<Socket>();
    if (!so) so = sc.add<Socket>(se);
    if (!so) continue;
    so->bone = s.value("bone", std::string());
    auto v3 = [&](const char* k) {
      vec3 v(0);
      if (s.contains(k) && s[k].is_array() && s[k].size() >= 3)
        for (int i = 0; i < 3; i++) v[i] = s[k][i].get<float>();
      return v;
    };
    so->offset = v3("pos"), so->rotation = v3("rot");
  }
  sc.revision++;
}

}  // namespace

// (the building happens outside Scene::update, which walks the entities and their components: it adds components to
// this entity and makes or removes its children; characterFrame / the commands call this)
static bool applyIfChanged(Scene& sc, CharacterLook& L) {
  std::string key = L.definition + "|" + L.body + "|" + L.skin + "|" + L.parts + "|" + L.colors + "|" + L.shapes;
  const json& d = definitionOf(L.definition);
  key += strf("|%zu", (size_t)hashString(d.dump()));
  if (key == L.applied || !L.entity) return false;
  L.applied = key;
  applyLook(sc, L.entity, L);
  return true;
}
void CharacterLook::update(Scene&, double) {}   // (see characterFrame)

// ---- the customiser ---------------------------------------------------------------------------------------------------
namespace {

u32 g_target = 0;   // the character being customised
int g_player = 0;

CharacterLook* target(Scene& sc) {
  Entity* e = sc.get(g_target);
  return e ? e->get<CharacterLook>() : nullptr;
}
void refreshUi() {
  Scene& sc = engine().scene;
  CharacterLook* L = target(sc);
  if (!L) return;
  const json& d = definitionOf(L->definition);
  auto partSel = words(L->parts), colSel = words(L->colors), shapeSel = words(L->shapes);
  json v{{"title", d.value("name", std::string("Character"))}};
  const json& bodies = arr(d, "bodies");
  const json* b = findById(bodies, L->body);
  v["body"] = b ? b->value("label", b->value("id", std::string())) : "";
  const json* sk = b ? findById(arr(*b, "skins"), L->skin) : nullptr;
  v["skin"] = sk ? sk->value("label", sk->value("id", std::string())) : "";
  json slots = json::array();
  for (auto& s : arr(d, "slots")) {
    std::string sid = s.value("id", std::string());
    const json& opts = arr(s, "options");
    const json* o = findById(opts, partSel.count(sid) ? partSel[sid] : "");
    std::string col = colSel.count(sid) ? colSel[sid] : (s.contains("colors") && s["colors"].is_array() && !s["colors"].empty() ? s["colors"][0].get<std::string>() : "");
    slots.push_back(json{{"id", sid}, {"label", s.value("label", sid)}, {"value", o ? o->value("label", o->value("id", std::string())) : "none"},
                         {"color", col.empty() ? "#ffffff" : col}, {"hasColors", s.contains("colors")}});
  }
  v["slots"] = slots;
  json shapes = json::array();
  for (auto& s : arr(d, "shapes")) {
    std::string id = s.value("id", std::string());
    float val = shapeSel.count(id) ? (float)std::atof(shapeSel[id].c_str()) : s.value("default", 0.0f);
    float lo = s.value("min", 0.0f), hi = s.value("max", 1.0f);
    shapes.push_back(json{{"id", id}, {"label", s.value("label", id)}, {"pct", (int)std::lround((val - lo) / std::max(hi - lo, 1e-4f) * 100)}});
  }
  v["shapes"] = shapes;
  ui::setVar("customizer", v, g_player);
}
// cycle an id in a list
std::string step(const json& arr, const std::string& cur, int dir) {
  if (!arr.is_array() || arr.empty()) return cur;
  int n = (int)arr.size(), i = 0;
  for (int k = 0; k < n; k++)
    if (arr[k].value("id", std::string()) == cur) i = k;
  return arr[((i + dir) % n + n) % n].value("id", std::string());
}
json change(Scene& sc, u32 id, const std::string& what, const std::string& arg, int dir) {
  Entity* e = sc.get(id);
  CharacterLook* L = e ? e->get<CharacterLook>() : nullptr;
  if (!L) return json{{"error", "no CharacterLook on " + std::to_string(id)}};
  const json& d = definitionOf(L->definition);
  if (what == "body") {
    L->body = step(arr(d, "bodies"), L->body.empty() ? "" : L->body, dir);
    L->skin.clear();
  } else if (what == "skin") {
    const json* b = findById(arr(d, "bodies"), L->body);
    if (b) L->skin = step(arr(*b, "skins"), L->skin, dir);
  } else if (what == "part") {
    auto sel = words(L->parts);
    const json* slot = findById(arr(d, "slots"), arg);
    if (!slot || slot->value("id", std::string()) != arg) return json{{"error", "no slot " + arg}};
    const json& opts = arr(*slot, "options");
    sel[arg] = step(opts, sel.count(arg) ? sel[arg] : (opts.empty() ? "" : opts[0].value("id", std::string())), dir);
    L->parts = joinWords(sel);
  } else if (what == "color") {
    auto sel = words(L->colors);
    const json* slot = findById(arr(d, "slots"), arg);
    if (!slot || !slot->contains("colors") || !(*slot)["colors"].is_array() || (*slot)["colors"].empty()) return json{{"error", "no colours for " + arg}};
    const json& cs = (*slot)["colors"];
    int n = (int)cs.size(), i = 0;
    for (int k = 0; k < n; k++)
      if (sel.count(arg) && cs[k].get<std::string>() == sel[arg]) i = k;
    sel[arg] = cs[((i + dir) % n + n) % n].get<std::string>();
    L->colors = joinWords(sel);
  } else if (what == "shape") {
    auto sel = words(L->shapes);
    for (auto& s : arr(d, "shapes"))
      if (s.value("id", std::string()) == arg) {
        float lo = s.value("min", 0.0f), hi = s.value("max", 1.0f);
        float v = sel.count(arg) ? (float)std::atof(sel[arg].c_str()) : s.value("default", 0.0f);
        v = std::clamp(v + dir * (hi - lo) * 0.1f, lo, hi);
        sel[arg] = strf("%.2f", v);
      }
    L->shapes = joinWords(sel);
  } else return json{{"error", "change body|skin|part|color|shape"}};
  applyIfChanged(sc, *L);   // (now: the entities are there for whatever reads them next)
  if (id == g_target) refreshUi();
  return json{{"body", L->body}, {"skin", L->skin}, {"parts", L->parts}, {"colors", L->colors}, {"shapes", L->shapes}};
}
u32 playerCharacter(int player) {
  Engine& en = engine();
  if (player >= 0 && player < (int)en.players.size() && en.players[player].entity) return en.players[player].entity;
  for (auto& [id, e] : en.scene.entities())
    if (e->get<CharacterLook>()) return id;
  return 0;
}
}  // namespace
namespace {
bool applyPending(Scene& sc) {
  double now = nowSeconds();
  Engine& en = engine();
  for (auto& pl : g_pendingRecords) {
    u32 id = pl.local >= 0 && pl.local < (int)en.players.size() ? en.players[pl.local].entity : 0;
    Entity* p = sc.get(id);
    if (!p) continue;
    if (pl.seen != id) pl.seen = id, pl.seenAt = now;
    if (now - pl.seenAt < 1.0) continue;
    CharacterLook* L = p->get<CharacterLook>();
    if (!L) L = sc.add<CharacterLook>(p);
    if (L && lookJson(*L) != pl.look) {
      lookFrom(*L, pl.look);
      KLOG("character: local player %d (%u) wears its recorded look", pl.local + 1, id);
    }
  }
  std::erase_if(g_pendingRecords, [&](const PendingLook& p) { return now > p.until; });
  std::vector<CharacterLook*> looks;   // (collected first: applying makes and removes entities)
  for (auto& [id, e] : sc.entities())
    if (CharacterLook* L = e->get<CharacterLook>()) looks.push_back(L);
  bool any = false;
  for (CharacterLook* L : looks) any |= applyIfChanged(sc, *L);
  return any;
}
json lookJson(const CharacterLook& L) {
  return json{{"definition", L.definition}, {"body", L.body}, {"skin", L.skin}, {"parts", L.parts}, {"colors", L.colors}, {"shapes", L.shapes}};
}
void lookFrom(CharacterLook& L, const json& j) {
  L.definition = j.value("definition", L.definition), L.body = j.value("body", L.body), L.skin = j.value("skin", L.skin);
  L.parts = j.value("parts", L.parts), L.colors = j.value("colors", L.colors), L.shapes = j.value("shapes", L.shapes);
}

}  // namespace

void registerCharacters() {
  registerCreatureMover();   // creature_move.cpp: imported creatures moving, on the ground or crawling
  {
    ComponentType t{"SkinnedPart", "Animation", "A skinned part (clothes, hair, a mask) on another entity's skeleton: bones bound by name; follows its blend shapes.",
                    {}, [] { return std::make_unique<SkinnedPart>(); }};
    t.fields = {entityField(KFIELD(SkinnedPart, body, FieldType::Int, 0, 0, "the body (0: the parent)")),
                KFIELD(SkinnedPart, followShapes, FieldType::Bool, 0, 0, "the body's blend shapes reach this part's of the same name")};
    registerComponentType(t);
  }
  {
    ComponentType t{"Socket", "Animation", "A named attachment point on a character's bone: held items, tool heads, backpacks hang from this entity.", {},
                    [] { return std::make_unique<Socket>(); }};
    t.fields = {KFIELD(Socket, bone, FieldType::String, 0, 0, "the bone (several separated by |: the first the rig has)"),
                KFIELD(Socket, offset, FieldType::Vec3, 0, 0, "metres, in the bone's frame"), KFIELD(Socket, rotation, FieldType::Vec3, -180, 180, "degrees, in the bone's frame"),
                entityField(KFIELD(Socket, body, FieldType::Int, 0, 0, "the character (0: the nearest animated ancestor)"))};
    registerComponentType(t);
  }
  {
    ComponentType t{"CharacterLook", "Animation", "A modular character from a .character.json: body, skin, parts per slot, colours, blend-shape sliders, sockets.",
                    {}, [] { return std::make_unique<CharacterLook>(); }};
    t.fields = {assetField(KFIELD(CharacterLook, definition, FieldType::String, 0, 0, "a .character.json"), "character"),
                KFIELD(CharacterLook, body, FieldType::String), KFIELD(CharacterLook, skin, FieldType::String),
                KFIELD(CharacterLook, parts, FieldType::String, 0, 0, "slot=option ..."), KFIELD(CharacterLook, colors, FieldType::String, 0, 0, "slot=#rrggbb ..."),
                KFIELD(CharacterLook, shapes, FieldType::String, 0, 0, "shape=value ...")};
    registerComponentType(t);
  }
  engine().addUpdateHook(updateSockets);   // (registered after the animation system: this frame's pose)
  // saved with the player's network record (and restored on their machine)
  net::addPlayerRecordHook(
      "character", [](const Entity& p, json& rec) {
        if (const CharacterLook* L = p.get<CharacterLook>()) rec["character"] = lookJson(*L);
      },
      [](Entity& p, const json& rec) {   // (queued: this may run inside the scene's update)
        if (rec.contains("character") && rec["character"].is_object()) {
          int local = 0;
          if (const Script* s = p.get<Script>(); s && s->props.is_object()) local = std::clamp(s->props.value("local", 0), 0, 3);
          json look = rec["character"];
          g_pendingRecords.push_back({local, look, nowSeconds() + 20.0});
          KLOG("character: %s (%u) gets its look back from its record", p.name.c_str(), p.id);
        }
      });
  // the customiser's actions: emit('cc', what, slot, dir) from data/ui/customizer.rml
  ui::onEvent("cc", [](const ui::Event& ev) {
    if (ev.args.empty()) return;
    const std::string& what = ev.args[0];
    if (what == "done") {
      ui::close("ui/customizer.rml", ev.player);
      return;
    }
    std::string arg = ev.args.size() > 1 ? ev.args[1] : "";
    int dir = ev.args.size() > 2 ? std::atoi(ev.args[2].c_str()) : 1;
    if (what == "body" || what == "skin") dir = arg.empty() ? 1 : std::atoi(arg.c_str());
    change(engine().scene, g_target, what, arg, dir == 0 ? 1 : dir);
  });
  registerCommand("character.customize", "character.customize [entity] [player]: the customiser screen (default: the player's character)", [](auto& a) {
    g_player = a.size() > 2 ? std::atoi(a[2].c_str()) : 0;
    g_target = a.size() > 1 ? (u32)std::stoul(a[1]) : playerCharacter(g_player);
    if (!target(engine().scene)) return json{{"error", "no character with a CharacterLook"}};
    refreshUi();
    int h = ui::open("ui/customizer.rml", g_player);
    return json{{"entity", g_target}, {"opened", h}, {"_deferFrames", 2}};
  });
  registerCommand("character.change", "character.change <entity> body|skin|part|color|shape [slot] [+1|-1]: step a choice (what the customiser's buttons do)", [](auto& a) {
    if (a.size() < 3) return json{{"error", "character.change <entity> body|skin|part|color|shape [slot] [dir]"}};
    std::string arg = a.size() > 3 ? a[3] : "";
    int dir = a.size() > 4 ? std::atoi(a[4].c_str()) : 1;
    if ((a[2] == "body" || a[2] == "skin") && !arg.empty()) dir = std::atoi(arg.c_str());
    return change(engine().scene, (u32)std::stoul(a[1]), a[2], arg, dir == 0 ? 1 : dir);
  });
  registerCommand("character.set",
                  "character.set <entity> [definition=<file>] [body=<id>] [skin=<id>] [<slot>=<option>...] [color.<slot>=#rrggbb...] [shape.<id>=<v>...]: "
                  "the character's choices (adds a CharacterLook)",
                  [](auto& a) {
                    Scene& sc = engine().scene;
                    Entity* e = a.size() > 1 ? sc.get((u32)std::stoul(a[1])) : nullptr;
                    if (!e) return json{{"error", "character.set <entity> key=value..."}};
                    CharacterLook* L = e->get<CharacterLook>();
                    if (!L) L = sc.add<CharacterLook>(e);
                    if (!L) return json{{"error", "cannot add CharacterLook"}};
                    auto parts = words(L->parts), cols = words(L->colors), shapes = words(L->shapes);
                    for (size_t i = 2; i < a.size(); i++) {
                      size_t eq = a[i].find('=');
                      if (eq == std::string::npos) continue;
                      std::string k = a[i].substr(0, eq), v = a[i].substr(eq + 1);
                      if (k == "definition") L->definition = v;
                      else if (k == "body") L->body = v;
                      else if (k == "skin") L->skin = v;
                      else if (k.rfind("color.", 0) == 0) cols[k.substr(6)] = v;
                      else if (k.rfind("shape.", 0) == 0) shapes[k.substr(6)] = v;
                      else parts[k] = v;
                    }
                    L->parts = joinWords(parts), L->colors = joinWords(cols), L->shapes = joinWords(shapes);
                    applyIfChanged(sc, *L);
                    if (e->id == g_target) refreshUi();
                    return lookJson(*L);
                  });
  registerCommand("character.info", "character.info <entity>: its look, parts (bones bound), sockets (bone found)", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = a.size() > 1 ? sc.get((u32)std::stoul(a[1])) : nullptr;
    if (!e) return json{{"error", "character.info <entity>"}};
    json j = json::object();
    if (CharacterLook* L = e->get<CharacterLook>()) j["look"] = lookJson(*L);
    json parts = json::array(), sockets = json::array();
    for (u32 c : e->children) {
      Entity* ce = sc.get(c);
      if (!ce) continue;
      if (SkinnedPart* sp = ce->get<SkinnedPart>()) {
        MeshRenderer* mr = ce->get<MeshRenderer>();
        json pj{{"entity", c}, {"name", ce->name}, {"model", mr ? mr->model : ""}, {"bonesBound", sp->bonesBound},
                {"tint", mr ? json{mr->tint.x, mr->tint.y, mr->tint.z} : json()}};
        std::vector<float> w;
        if (mr && mr->ref && mr->ref->ready() && skinnedPartShapes(sc, *ce, *mr->ref, w)) {   // (the body's blend shapes, by name)
          json sw = json::object();
          for (int k = 0; k < mr->ref->morphCount; k++) sw[mr->ref->morphNames[k]] = k < (int)w.size() ? w[k] : 0.0f;
          pj["shapes"] = sw;
        }
        parts.push_back(pj);
      }
      if (Socket* so = ce->get<Socket>()) {
        WorldXf w = sc.world(ce);
        sockets.push_back(json{{"entity", c}, {"name", ce->name}, {"bone", so->bone}, {"found", so->found >= 0}, {"world", {w.pos.x, w.pos.y, w.pos.z}}});
      }
    }
    j["parts"] = parts, j["sockets"] = sockets;
    return j;
  });
  registerCommand("character.attach", "character.attach <entity> <socket> <prefab|model>: put something on a socket (a held item, a backpack)", [](auto& a) {
    if (a.size() < 4) return json{{"error", "character.attach <entity> <socket> <prefab|model>"}};
    Scene& sc = engine().scene;
    Entity* e = sc.get((u32)std::stoul(a[1]));
    Entity* s = e ? childNamed(sc, e, "socket:" + a[2]) : nullptr;
    if (!s) return json{{"error", "no socket " + a[2]}};
    std::string p = a[3];
    u32 id = 0;
    if (p.ends_with(".prefab.json")) {
      json pf;
      std::string f = fileExists(p) ? p : paths::projectFile(p);
      if (loadJson(f, pf)) id = sc.instantiate(pf, s->id, dvec3(0));
    } else {
      Entity* it = sc.create(fs::path(p).stem().string(), s->id);
      if (MeshRenderer* mr = sc.add<MeshRenderer>(it)) mr->model = modelRef(p), mr->resolve();
      id = it->id;
    }
    if (Entity* it = sc.get(id)) it->pos = dvec3(0), it->rot = dquat(1, 0, 0, 0);
    return json{{"attached", id}, {"socket", s->id}};
  });
}

}  // namespace kosmos
