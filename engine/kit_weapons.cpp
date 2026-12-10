// kit_weapons.cpp: guns (kits.h §8). A gun is an item with "weapon" data held in the main hand: hitscan or projectile,
// a fire rate and modes (semi, auto, burst), a magazine (kept in the held stack's tag: "mag") filled from ammo items
// in the inventory by a timed reload, spread (more while moving) and recoil (the shooter's view kicks up), pellets
// (shotguns), projectile speed and drop, explosions. Shots are decided where the kit state is decided (offline: here;
// in a session: the server, which traces a client's shot rewound to what that client saw: net::rewindRaycast, falling
// back to the present for things the rewind does not track, like navmesh NPCs). The shooter's own machine shows its
// shot at once (sound, tracer, recoil) with the same spread (seeded by shooter and shot number); other machines get
// "weapons.fx". Gunshots are heard by AI (ai::noise "gunshot"). Ideas from DokuQuest guns.cpp (the kick, ammo
// items); the rest is Kosmos's own.
#include <imgui.h>

#include "audio.h"
#include "kit_internal.h"
#include "net.h"
#include "ui.h"

namespace kosmos {
using namespace kiti;

namespace {
struct Gun {
  double nextShot = 0;
  int burstLeft = 0;
  bool wasDown = false;
  float reloadLeft = 0, bloom = 0;
  std::string mode;
  u32 seq = 0;
};
std::unordered_map<u32, Gun>& guns() { static std::unordered_map<u32, Gun> m; return m; }      // authority
std::unordered_map<u32, Gun>& local() { static std::unordered_map<u32, Gun> m; return m; }     // the shooter's own machine (client)
struct Proj { u32 shooter = 0; json w; dvec3 pos, vel; double life = 0; bool visual = false; };
std::vector<Proj>& projs() { static std::vector<Proj> v; return v; }
struct Tracer { dvec3 a, b; float t = 0; vec4 color; };
std::vector<Tracer>& tracers() { static std::vector<Tracer> v; return v; }
struct HitMark { float t = 0; bool kill = false; };
std::array<HitMark, 8> g_hit{};
bool g_debug = false;   // weapon.debug: each traced shot in the log

ItemStack* heldStack(Scene& sc, u32 id) {
  Entity* e = sc.get(id);
  Equipment* eq = e ? e->get<Equipment>() : nullptr;
  if (!eq) return nullptr;
  auto it = eq->worn.find("mainhand");
  return it == eq->worn.end() || it->second.empty() ? nullptr : &it->second;
}
int magOf(const ItemStack& s, const json& w) {
  return s.tag.is_object() && s.tag.contains("mag") ? s.tag["mag"].get<int>() : w.value("mag", 0);   // (a new gun comes loaded)
}
void setMag(Scene& sc, u32 id, ItemStack& s, int n) {
  if (!s.tag.is_object()) s.tag = json::object();
  s.tag["mag"] = n;
  if (Entity* e = sc.get(id))
    if (Equipment* eq = e->get<Equipment>()) eq->rev++;
}
std::string modeOf(Gun& g, const json& w) {
  if (g.mode.empty()) g.mode = w.value("mode", std::string("semi"));
  return g.mode;
}
// the spread: the same on every machine for this shooter's n-th shot
dvec3 spreadDir(dvec3 dir, double deg, u32 shooter, u32 seq, int pellet, dvec3 up) {
  if (deg <= 0) return dir;
  Rng r(hashCombine(hashCombine(shooter, seq), (u64)pellet + 1));
  double ang = r.uniform() * TAU, rad = glm::radians(deg) * std::sqrt(r.uniform());
  dvec3 right = glm::normalize(glm::cross(dir, std::abs(glm::dot(dir, up)) > 0.99 ? dvec3(1, 0, 0) : up)), u2 = glm::cross(right, dir);
  return glm::normalize(dir + (right * std::cos(ang) + u2 * std::sin(ang)) * std::tan(rad));
}
double spreadOf(Scene& sc, u32 id, const json& w, const Gun& g) {
  double s = w.value("spread", 1.0) + g.bloom;
  if (Character* ch = engine().character(id, false); ch && glm::length(ch->velocity()) > 1.5f) s += w.value("spreadMove", 2.0);
  (void)sc;
  return s;
}
void eye(Scene& sc, Entity& e, dvec3& o, dvec3& d) {   // the shooter's eye ray (world)
  for (auto& pv : localPlayers())
    if (pv.entity == e.id) {
      o = pv.eye, d = pv.fwd;
      return;
    }
  ActorShape s;
  kit::actorShape(sc, e, s);
  o = s.base + s.up * (double)(s.height * 0.9f);
  WorldXf w = sc.world(&e);
  d = w.rot * dvec3(0, 0, -1);
  if (Script* scr = e.get<Script>()) {
    double p = scr->props.value("pitch", 0.0);
    dvec3 up = s.up, f = glm::normalize(d - up * glm::dot(d, up));
    d = glm::normalize(f * std::cos(p) + up * std::sin(p));
  }
}
void addTracer(dvec3 a, dvec3 b, vec4 c = vec4(1.0f, 0.9f, 0.6f, 1)) {
  if (engine().server) return;
  if (tracers().size() > 256) tracers().erase(tracers().begin());
  tracers().push_back({a, b, 0, c});
}
u32 healthOwner(Scene& sc, u32 id) {   // a hit on a body part: the entity with Health above it
  for (Entity* e = sc.get(id); e; e = e->parent ? sc.get(e->parent) : nullptr)
    if (e->get<Health>()) return e->id;
  return id;
}
void explodeAt(Scene& sc, u32 shooter, const json& w, dvec3 at) {
  const json& x = w["explode"];
  ExplodeOpts o;
  o.radius = x.value("radius", 3.0f);
  o.damage = x.value("damage", 60.0f);
  o.impulse = x.value("impulse", 10.0f);
  o.dig = x.value("dig", 0.0f);
  o.source = shooter;
  o.selfDamage = true;
  kit::explode(sc, at, o);
}
// one bullet's (or pellet's) trace on the authority: rewound for a client's shot, then the present
u32 trace(Scene& sc, u32 shooter, int peer, const json& w, dvec3 o, dvec3 d, dvec3& end, std::string& zone) {
  double range = w.value("range", 200.0);
  end = o + d * range;
  zone.clear();
  u32 hit = 0;
  double best = range;
  if (peer > 0 && net::inSession()) {   // where things were when the client fired (lag compensation)
    NetRewindHit h;
    WorldXf fx = frameXf(sc);
    if (net::rewindRaycast(peer, fx.toLocal(o), glm::inverse(fx.rot) * d, range, h, shooter) && h.entity) {
      u32 owner = healthOwner(sc, h.entity);
      if (sc.get(owner) && sc.get(owner)->get<Health>()) hit = owner, best = h.dist, end = fx.toWorld(h.pos);
    }
  }
  if (g_debug) KLOG("weapons: shot by %u (peer %d): rewound to %.0f ms ago -> %u at %.1f m", shooter, peer, (nowSeconds() - net::viewTime(peer)) * 1000.0, hit, best);
  ActorHit ah;
  if (kit::hitscan(sc, o, d, best, ah, shooter) && ah.dist < best) {
    best = ah.dist, end = ah.point, zone = ah.zone;
    hit = ah.entity && ah.entity != sc.activeFrame ? healthOwner(sc, ah.entity) : 0;   // (a body part: its owner; a prop: pushed)
    if (hit == shooter) hit = 0;
  }
  double sd;
  u32 sOwner = 0;
  dvec3 sn;
  if (shieldRay(sc, shooter, o, d, best, sd, sOwner, sn)) {   // (polishD) a raised shield in the way (its owner's too)
    end = o + d * sd;
    shieldTakesShot(sc, sOwner, shooter, w.value("damage", 20.0f), end, sn);
    zone.clear();
    return 0;
  }
  return hit;
}
void hitWith(Scene& sc, u32 shooter, const json& w, u32 target, dvec3 at, dvec3 d, const std::string& zone, float share) {
  if (!target) return;
  DamageInfo di;
  di.amount = w.value("damage", 20.0f) * share;
  di.type = w.value("type", std::string("physical"));
  di.source = shooter;
  di.point = at;
  di.hasPoint = true;
  di.zone = zone;
  di.dir = vec3(d);
  di.knockback = w.value("knockback", 1.0f) * share;
  di.pierce = w.value("pierce", 0.0f);
  di.ignoreInvuln = w.value("ignoreInvuln", true);   // (every bullet and pellet counts: the fire rate is the limit)
  di.traced = true;
  float dealt = kit::damage(sc, target, di);
  Entity* t = sc.get(target);
  Health* h = t ? t->get<Health>() : nullptr;
  if (h || dealt > 0) kit::send(sc, "shotHit", shooter, target, json{{"damage", dealt}, {"zone", di.zone}, {"killed", di.killed}});
}
void fxOut(Scene& sc, u32 shooter, const json& w, dvec3 from, const std::vector<dvec3>& ends, dvec3 vel, int except) {
  if (!net::inSession() || net::role() != NetRole::Host) return;
  json e = json::array();
  for (auto& x : ends) e.push_back(vecJson(x));
  json m = {{"shooter", shooter}, {"from", vecJson(from)}, {"ends", e}, {"sound", w.value("sound", std::string("synth:firework_blast"))}};
  if (w.value("kind", std::string()) == "projectile") m["vel"] = vecJson(vel), m["gravity"] = w.value("gravity", 0.0f);
  for (auto& p : net::players())
    if (p.peer != 0 && p.peer != except && p.local == 0) net::rpc(p.peer, "weapons.fx", m);
  (void)sc;
}
// the authority fires one shot (ammo and rate already checked)
void fireOne(Scene& sc, Entity& e, const json& w, Gun& g, dvec3 o, dvec3 d, int peer) {
  u32 seq = ++g.seq;
  dvec3 up = upAt(sc, o);
  int pellets = std::max(1, w.value("pellets", 1));
  double spread = spreadOf(sc, e.id, w, g);
  std::vector<dvec3> ends;
  dvec3 vel(0);
  for (int k = 0; k < pellets; k++) {
    dvec3 dd = spreadDir(d, spread, e.id, seq, k, up);
    if (w.value("kind", std::string("hitscan")) == "projectile") {
      Proj p;
      p.shooter = e.id;
      p.w = w;
      p.pos = o + dd * 0.4;
      p.vel = dd * w.value("speed", 60.0);
      vel = p.vel;
      projs().push_back(p);
      continue;
    }
    dvec3 end;
    std::string zone;
    u32 hit = trace(sc, e.id, peer, w, o, dd, end, zone);
    ends.push_back(end);
    if (peer <= 0) addTracer(o + dd * 0.5 - up * 0.08, end);
    if (hit) hitWith(sc, e.id, w, hit, end, dd, zone, 1.0f / (float)pellets * (pellets > 1 ? 1.6f : 1.0f));
    if (w.contains("explode")) explodeAt(sc, e.id, w, end - dd * 0.2);
  }
  g.bloom = std::min(g.bloom + (float)w.value("bloom", 0.35), (float)w.value("bloomMax", 3.0));
  if (peer <= 0) audio::playAt(w.value("sound", std::string("synth:firework_blast")), o, 1.0f);
  ai::noise(sc, o, w.value("loudness", 45.0f), e.id, "gunshot");
  kit::send(sc, "shot", e.id, 0, json{{"seq", seq}, {"pellets", pellets}});
  fxOut(sc, e.id, w, o, ends, vel, peer);
}
// the shooter's own machine (a client): what it sees of its shot at once
void showOwnShot(Scene& sc, Entity& e, const json& w, u32 seq, dvec3 o, dvec3 d) {
  dvec3 up = upAt(sc, o);
  int pellets = std::max(1, w.value("pellets", 1));
  Gun& g = local()[e.id];
  for (int k = 0; k < pellets; k++) {
    dvec3 dd = spreadDir(d, spreadOf(sc, e.id, w, g), e.id, seq, k, up);
    if (w.value("kind", std::string("hitscan")) == "projectile") {
      Proj p;
      p.shooter = e.id, p.w = w, p.pos = o + dd * 0.4, p.vel = dd * w.value("speed", 60.0), p.visual = true;
      projs().push_back(p);
      continue;
    }
    ActorHit ah;
    dvec3 end = kit::hitscan(sc, o, dd, w.value("range", 200.0), ah, e.id) ? ah.point : o + dd * w.value("range", 200.0);
    addTracer(o + dd * 0.5 - up * 0.08, end);
  }
  g.bloom = std::min(g.bloom + (float)w.value("bloom", 0.35), (float)w.value("bloomMax", 3.0));
  audio::playAt(w.value("sound", std::string("synth:firework_blast")), o, 1.0f);
}
void recoil(Entity& e, const json& w) {   // the view kicks up (the shooter's own machine)
  if (Script* s = e.get<Script>(); s && kit::localPlayerOf(e.id) >= 0) {
    double r = glm::radians(w.value("recoil", 1.0));
    s->props["pitch"] = std::clamp(s->props.value("pitch", 0.0) + r, -1.5, 1.5);
  }
}
// how many shots this frame's trigger makes (semi: one a press, auto: while held, burst: n a press), at the rate
int shotsDue(Gun& g, const json& w, bool down, bool pressed, double now) {
  std::string mode = modeOf(g, w);
  double gap = 1.0 / std::max(0.1, w.value("rate", 5.0));
  int n = 0;
  if (mode == "burst" && pressed && g.burstLeft <= 0) g.burstLeft = std::max(1, w.value("burst", 3));
  bool want = mode == "auto" ? down : mode == "burst" ? g.burstLeft > 0 : pressed;
  while (want && now >= g.nextShot && n < 4) {
    g.nextShot = now - g.nextShot > gap ? now + gap : g.nextShot + gap;   // (steady at the rate; after a pause, from now)
    n++;
    if (mode == "burst" && --g.burstLeft <= 0) break;
    if (mode == "semi") break;
  }
  return n;
}
}  // namespace

namespace weapons {
const json* def(Scene& sc, u32 id) {
  ItemStack* s = heldStack(sc, id);
  const ItemDef* d = s ? items::def(s->id) : nullptr;
  if (!d || !d->data.contains("weapon") || !d->data["weapon"].is_object()) return nullptr;
  std::string k = d->data["weapon"].value("kind", std::string());
  return k == "hitscan" || k == "projectile" ? &d->data["weapon"] : nullptr;
}
WeaponState state(Scene& sc, u32 id) {
  WeaponState st;
  const json* w = def(sc, id);
  ItemStack* s = heldStack(sc, id);
  if (!w || !s) return st;
  st.armed = true;
  st.item = s->id;
  st.magSize = w->value("mag", 0);
  st.mag = magOf(*s, *w);
  st.ammo = w->value("ammo", std::string());
  st.reserve = st.ammo.empty() ? 0 : items::count(sc, id, st.ammo);
  auto& gm = authority(sc, id) ? guns() : local();
  Gun& g = gm[id];
  st.mode = modeOf(g, *w);
  st.reloadTime = w->value("reload", 1.5f);
  st.reloadLeft = guns().count(id) ? guns()[id].reloadLeft : 0;
  if (s->tag.is_object() && s->tag.contains("reloading")) st.reloadLeft = std::max(st.reloadLeft, 0.01f);
  st.reloading = st.reloadLeft > 0;
  return st;
}
bool reload(Scene& sc, u32 id) {
  const json* w = def(sc, id);
  ItemStack* s = heldStack(sc, id);
  if (!w || !s) return false;
  if (routeOp(sc, id, json{{"op", "weapon"}, {"act", "reload"}})) return true;
  Gun& g = guns()[id];
  std::string ammo = w->value("ammo", std::string());
  int mag = magOf(*s, *w), size = w->value("mag", 0);
  if (g.reloadLeft > 0 || mag >= size || (!ammo.empty() && items::count(sc, id, ammo) <= 0)) return false;
  g.reloadLeft = w->value("reload", 1.5f);
  s->tag = s->tag.is_object() ? s->tag : json::object();
  s->tag["reloading"] = true;   // (the client's HUD hears it through the Equipment's patch)
  setMag(sc, id, *s, mag);
  if (Entity* e = sc.get(id)) audio::playAt(w->value("reloadSound", std::string("synth:chain_link")), kit::actorCenter(sc, *e), 0.8f);
  kit::send(sc, "reloadStart", id, 0, json{{"seconds", g.reloadLeft}});
  return true;
}
void nextMode(Scene& sc, u32 id) {
  const json* w = def(sc, id);
  if (!w || !w->contains("modes") || !(*w)["modes"].is_array() || (*w)["modes"].empty()) return;
  auto cycle = [&](Gun& g) {
    std::string cur = modeOf(g, *w);
    const json& ms = (*w)["modes"];
    size_t i = 0;
    for (; i < ms.size(); i++)
      if (ms[i] == cur) break;
    g.mode = ms[(i + 1) % ms.size()].get<std::string>();
    g.burstLeft = 0;
  };
  cycle(local()[id]);   // (shown here at once)
  if (routeOp(sc, id, json{{"op", "weapon"}, {"act", "mode"}})) return;
  cycle(guns()[id]);
  local()[id].mode = guns()[id].mode;
  kit::send(sc, "fireMode", id, 0, json{{"mode", guns()[id].mode}});
}
bool trigger(Scene& sc, u32 id, bool down, bool pressed, dvec3 o, dvec3 d) {
  const json* w = def(sc, id);
  Entity* e = sc.get(id);
  ItemStack* s = heldStack(sc, id);
  if (!w || !e || !s) return false;
  if (Health* h = e->get<Health>(); h && h->dead) return false;
  if (Combatant* c = e->get<Combatant>(); c && c->staggerT > 0) return false;
  if (glm::length(d) < 1e-9) eye(sc, *e, o, d);
  d = glm::normalize(d);
  double now = engine().time;
  bool auth = authority(sc, id);
  Gun& g = auth ? guns()[id] : local()[id];
  if (g.reloadLeft > 0 || (s->tag.is_object() && s->tag.value("reloading", false))) return false;
  int n = shotsDue(g, *w, down, pressed, now);
  bool fired = false;
  for (int k = 0; k < n; k++) {
    int mag = magOf(*s, *w);
    if (w->value("mag", 0) > 0 && mag <= 0) {
      if (pressed) {
        audio::playAt("synth:click", o, 0.6f);
        kit::send(sc, "dryFire", id, 0, json::object());
        if (w->value("autoReload", true)) reload(sc, id);
      }
      break;
    }
    if (auth) {
      if (w->value("mag", 0) > 0) setMag(sc, id, *s, mag - 1);
      fireOne(sc, *e, *w, g, o, d, 0);
    } else {   // a client: shown now, decided by the server
      u32 seq = ++g.seq;
      showOwnShot(sc, *e, *w, seq, o, d);
      net::rpc(0, "kits.op", json{{"op", "weapon"}, {"act", "fire"}, {"target", id}, {"o", vecJson(o)}, {"d", vecJson(d)}, {"seq", seq}});
    }
    recoil(*e, *w);
    fired = true;
  }
  g.wasDown = down;
  return fired;
}
u32 shoot(Scene& sc, u32 shooter, const json& w, dvec3 o, dvec3 d, u32 seq) {
  dvec3 end;
  std::string zone;
  u32 hit = trace(sc, shooter, 0, w, o, glm::normalize(d), end, zone);
  addTracer(o, end);
  if (hit) hitWith(sc, shooter, w, hit, end, glm::normalize(d), zone, 1.0f);
  (void)seq;
  return hit;
}
}  // namespace weapons

namespace kiti {
// kit_net.cpp: a client's gun op, on the server (fire: checked against what the server knows)
void weaponOp(Scene& sc, u32 id, const json& op, int from) {
  std::string act = op.value("act", std::string());
  if (act == "reload") weapons::reload(sc, id);
  else if (act == "mode") weapons::nextMode(sc, id);
  else if (act == "fire") {
    const json* w = weapons::def(sc, id);
    Entity* e = sc.get(id);
    ItemStack* s = heldStack(sc, id);
    if (!w || !e || !s) return;
    if (Health* h = e->get<Health>(); h && h->dead) return;
    Gun& g = guns()[id];
    double now = engine().time, gap = 1.0 / std::max(0.1, w->value("rate", 5.0));
    if (g.reloadLeft > 0 || now < g.nextShot - gap * 0.35) return;   // (faster than the gun: dropped; some slack for jitter)
    int mag = magOf(*s, *w);
    if (w->value("mag", 0) > 0 && mag <= 0) return;
    json jo = op.value("o", json()), jd = op.value("d", json());
    if (!jo.is_array() || jo.size() != 3 || !jd.is_array() || jd.size() != 3) return;
    dvec3 o(jo[0].get<double>(), jo[1].get<double>(), jo[2].get<double>()), d(jd[0].get<double>(), jd[1].get<double>(), jd[2].get<double>());
    if (!std::isfinite(o.x + o.y + o.z + d.x + d.y + d.z) || glm::length(d) < 1e-6) return;
    if (glm::distance(o, kit::actorCenter(sc, *e)) > 3.5) {   // fired from somewhere it is not
      KWARN("weapons: peer %d fired from %.1f m away from its player: ignored", from, glm::distance(o, kit::actorCenter(sc, *e)));
      return;
    }
    g.nextShot = std::max(now, g.nextShot) + gap;
    g.seq = std::max(g.seq, op.value("seq", 0u) - 1);   // (the client's shot number: the same spread on both sides)
    if (w->value("mag", 0) > 0) setMag(sc, id, *s, mag - 1);
    fireOne(sc, *e, *w, g, o, glm::normalize(d), from);
  }
}
void weaponsFrame(Scene& sc, double dt) {
  double now = engine().time;
  for (auto& [id, g] : guns()) {   // reloads, bloom
    g.bloom = std::max(0.0f, g.bloom - (float)dt * 4.0f);
    if (g.reloadLeft <= 0) continue;
    g.reloadLeft -= (float)dt;
    if (g.reloadLeft > 0) continue;
    g.reloadLeft = 0;
    const json* w = weapons::def(sc, id);
    ItemStack* s = heldStack(sc, id);
    if (!w || !s) continue;
    s->tag.erase("reloading");
    int mag = magOf(*s, *w), size = w->value("mag", 0), need = size - mag;
    std::string ammo = w->value("ammo", std::string());
    int got = ammo.empty() ? need : items::take(sc, id, ammo, need);
    setMag(sc, id, *s, mag + std::max(0, got));
    kit::send(sc, "reloaded", id, 0, json{{"mag", mag + got}});
  }
  for (auto& [id, g] : local()) g.bloom = std::max(0.0f, g.bloom - (float)dt * 4.0f);
  // projectiles: flown in steps, traced segment by segment (visual copies on other machines do no harm)
  for (size_t i = 0; i < projs().size();) {
    Proj& p = projs()[i];
    p.life += dt;
    dvec3 up = upAt(sc, p.pos);
    dvec3 next = p.pos + p.vel * dt;
    p.vel -= up * (9.81 * p.w.value("gravity", 0.0) * dt);
    ActorHit ah;
    double len = glm::distance(next, p.pos);
    bool hit = len > 1e-6 && kit::hitscan(sc, p.pos, (next - p.pos) / len, len, ah, p.shooter);
    addTracer(p.pos, hit ? ah.point : next, vec4(1.0f, 0.75f, 0.4f, 1));
    if (hit || p.life > p.w.value("life", 6.0)) {
      if (hit && !p.visual && authority(sc, p.shooter)) {
        u32 t = ah.entity && ah.entity != sc.activeFrame ? healthOwner(sc, ah.entity) : 0;
        if (t) hitWith(sc, p.shooter, p.w, t, ah.point, glm::normalize(p.vel), ah.zone, 1.0f);
        if (p.w.contains("explode")) explodeAt(sc, p.shooter, p.w, ah.point - glm::normalize(p.vel) * 0.2);
      }
      projs().erase(projs().begin() + (long)i);
      continue;
    }
    p.pos = next;
    i++;
  }
  for (auto& t : tracers()) t.t += (float)dt;
  std::erase_if(tracers(), [](const Tracer& t) { return t.t > 0.07f; });
  for (auto& t : tracers()) renderer().line(t.a, t.b, t.color);
  for (auto& h : g_hit) h.t = std::max(0.0f, h.t - (float)dt);
  (void)now;
}
void registerWeapons() {
  RpcOptions un;
  un.reliable = false;
  net::rpcRegister("weapons.fx", [](const NetCall& c) {   // someone else's shot: its sound and tracers here
    if (net::role() != NetRole::Client) return;
    Scene& sc = engine().scene;
    auto v = [](const json& a) { return a.is_array() && a.size() == 3 ? dvec3(a[0].get<double>(), a[1].get<double>(), a[2].get<double>()) : dvec3(0); };
    dvec3 from = v(c.args.value("from", json()));
    for (auto& e : c.args.value("ends", json::array())) addTracer(from, v(e));
    if (c.args.contains("vel")) {
      Proj p;
      p.shooter = c.args.value("shooter", 0u), p.pos = from, p.vel = v(c.args["vel"]), p.visual = true;
      p.w = json{{"gravity", c.args.value("gravity", 0.0f)}};
      projs().push_back(p);
    }
    audio::playAt(c.args.value("sound", std::string("synth:firework_blast")), from, 1.0f);
    (void)sc;
  }, un);
  kit::on("shotHit", [](Scene&, const kit::Event& ev) {   // a hit marker for the shooter (its own machine)
    int lp = kit::localPlayerOf(ev.entity);
    if (lp >= 0 && lp < 8) g_hit[(size_t)lp] = {0.18f, ev.args.value("killed", false)};
  });
  engine().addHud([](LocalPlayer& p, ivec4 r) {   // ammo, mode, reload, hit marker
    Scene& sc = engine().scene;
    Entity* e = sc.playing ? sc.get(p.entity) : nullptr;
    if (!e || r.z <= 0) return;
    WeaponState w = weapons::state(sc, e->id);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    float cx = r.x + r.z * 0.5f, cy = r.y + r.w * 0.5f;
    if (p.index >= 0 && p.index < 8 && g_hit[(size_t)p.index].t > 0) {
      ImU32 col = g_hit[(size_t)p.index].kill ? IM_COL32(255, 80, 60, 255) : IM_COL32(255, 255, 255, 230);
      for (int sx : {-1, 1})
        for (int sy : {-1, 1}) dl->AddLine(ImVec2(cx + sx * 5.f, cy + sy * 5.f), ImVec2(cx + sx * 11.f, cy + sy * 11.f), col, 2);
    }
    if (!w.armed) return;
    std::string t = w.magSize > 0 ? strf("%d / %d", w.mag, w.reserve) : strf("%d", w.reserve);
    if (w.reloading) t = "Reloading...";
    ImFont* f = engine().bigFont ? engine().bigFont : ImGui::GetFont();
    float size = 30;
    ImVec2 ts = f->CalcTextSizeA(size, FLT_MAX, 0, t.c_str());
    float x = r.x + r.z - ts.x - 40, y = r.y + r.w - ts.y - 34;
    dl->AddText(f, size, ImVec2(x + 2, y + 2), IM_COL32(0, 0, 0, 160), t.c_str());
    dl->AddText(f, size, ImVec2(x, y), w.mag == 0 && !w.reloading ? IM_COL32(255, 110, 90, 255) : IM_COL32(240, 240, 240, 240), t.c_str());
    std::string sub = items::name(w.item) + "  " + w.mode;
    ImVec2 ss = ImGui::CalcTextSize(sub.c_str());
    dl->AddText(ImVec2(r.x + r.z - ss.x - 40, y - 18), IM_COL32(200, 210, 220, 220), sub.c_str());
    dl->AddCircle(ImVec2(cx, cy), 2.5f, IM_COL32(255, 255, 255, 200));   // (a dot: where the shot goes, before spread)
  });
  registerCommand("weapon.give", "weapon.give <entity> <item> [ammo]: give and equip a weapon (and its ammo); adds a Combatant", [](auto& a) {
    if (a.size() < 3) return fail("weapon.give <entity> <item> [ammo]");
    Scene& sc = engine().scene;
    Entity* e = kit::entityArg(a[1]);
    const ItemDef* d = items::def(a[2]);
    if (!e || !d) return fail("no such entity or item");
    if (!e->get<Combatant>() && authority(sc, e->id)) sc.add<Combatant>(e);
    if (!e->get<Equipment>() && authority(sc, e->id)) sc.add<Equipment>(e);
    items::give(sc, e->id, a[2], 1);
    if (Inventory* inv = e->get<Inventory>())
      for (int i = 0; i < (int)inv->slots.size(); i++)
        if (inv->slots[i].id == a[2]) {
          items::equip(sc, e->id, i);
          break;
        }
    int ammo = a.size() > 3 ? (int)num(a[3], 0) : 0;
    std::string ammoId = d->data.contains("weapon") ? d->data["weapon"].value("ammo", std::string()) : "";
    if (ammo > 0 && !ammoId.empty()) items::give(sc, e->id, ammoId, ammo);
    return json{{"ok", true}, {"weapon", a[2]}, {"ammo", ammoId}};
  });
  registerCommand("weapon.fire", "weapon.fire [entity] [shots] [x y z | target]: pull the trigger (at a world point or an entity as seen here, else where it looks)", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player");
    if (!e) return fail("no such entity");
    int n = a.size() > 2 ? std::max(1, (int)num(a[2], 1)) : 1, fired = 0;
    dvec3 o, d;
    eye(sc, *e, o, d);
    if (a.size() > 5) d = glm::normalize(dvec3(num(a[3]), num(a[4]), num(a[5])) - o);
    else if (a.size() == 4)   // at an entity, where this machine sees it now
      if (Entity* t = kit::entityArg(a[3])) d = glm::normalize(kit::actorCenter(sc, *t) - o);
    for (int i = 0; i < n; i++) {
      Gun& g = authority(sc, e->id) ? guns()[e->id] : local()[e->id];
      g.nextShot = 0;   // (a test command: the rate is the caller's business)
      g.burstLeft = 0;
      fired += weapons::trigger(sc, e->id, true, true, o, d);
    }
    return json{{"fired", fired}, {"state", {{"mag", weapons::state(sc, e->id).mag}, {"reserve", weapons::state(sc, e->id).reserve}}}};
  });
  registerCommand("weapon.debug", "weapon.debug on|off: each traced shot in the log (who, how far rewound, what it hit)", [](auto& a) {
    g_debug = a.size() > 1 && a[1] == "on";
    return json{{"debug", g_debug}};
  });
  registerCommand("weapon.reload", "weapon.reload [entity]", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player");
    return e ? json{{"ok", weapons::reload(engine().scene, e->id)}} : fail("no such entity");
  });
  registerCommand("weapon.mode", "weapon.mode [entity]: the next fire mode", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player");
    if (!e) return fail("no such entity");
    weapons::nextMode(engine().scene, e->id);
    return json{{"mode", weapons::state(engine().scene, e->id).mode}};
  });
}
}  // namespace kiti

}  // namespace kosmos
