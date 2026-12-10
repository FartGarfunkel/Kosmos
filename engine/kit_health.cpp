// kit_health.cpp: the health and damage kit (kits.h §2). The pipeline follows DokuQuest's combat.cpp: immune /
// invulnerable moment -> hooks -> resistance by type -> armour (3.2% a point, at most 80%) -> hit zone (head 1.75,
// limbs 0.85, tail 0.7: creature_rig.cpp creatureBodyHit) -> damage taken -> knockback -> "hurt" / "died" / "killed".
// explode() is DokuQuest's explosion.cpp on Kosmos's physics and terrain: an SdfEdit crater, impulses on bodies and
// characters, linear damage falloff. Dead players come back after Health.respawnTime at a SpawnPoint.
#include <set>

#include "audio.h"
#include "kit_internal.h"
#include "nav.h"
#include "net.h"

namespace kosmos {
using namespace kiti;

namespace {
struct DHook { kit::DamageHook fn; u64 epoch; };
struct DeathHook { std::function<void(Scene&, Entity&, const DamageInfo&)> fn; u64 epoch; };
std::vector<DHook>& damageHooks() { static std::vector<DHook> v; return v; }
std::vector<DeathHook>& deathHooks() { static std::vector<DeathHook> v; return v; }
struct Knock { dvec3 vel; float t; };
std::unordered_map<u32, Knock>& knocks() { static std::unordered_map<u32, Knock> m; return m; }   // agents being pushed
std::unordered_map<u32, dvec3>& homes() { static std::unordered_map<u32, dvec3> m; return m; }    // where actors began (respawn)

float resistOf(const Health& h, const std::string& type) {
  static std::string lastStr;
  static std::map<std::string, float> cache;
  if (h.resist.empty()) return 0;
  if (h.resist != lastStr) lastStr = h.resist, cache = parsePairs(h.resist);
  auto it = cache.find(type);
  return it == cache.end() ? 0.0f : it->second;
}
// the zone's multiplier: the longest zone name found in the (lower-case) zone or bone name
float zoneMult(const Health& h, const std::string& zone) {
  if (zone.empty()) return 1;
  std::string z = lower(zone);
  float m = 1;
  size_t best = 0;
  for (auto& [k, v] : parsePairs(h.zones))
    if (k.size() > best && z.find(lower(k)) != std::string::npos) best = k.size(), m = v;
  return m;
}
vec4 typeColor(const std::string& t) {
  if (t == "fire" || t == "explosion") return vec4(1.0f, 0.65f, 0.35f, 1);
  if (t == "frost" || t == "cold") return vec4(0.6f, 0.9f, 1.0f, 1);
  if (t == "poison") return vec4(0.6f, 1.0f, 0.4f, 1);
  if (t == "magic") return vec4(0.85f, 0.6f, 1.0f, 1);
  return vec4(1, 1, 1, 1);
}
BodyId bodyOf(const Entity& e) {
  if (RigidBody* rb = e.get<RigidBody>(); rb && rb->motion == Motion::Dynamic) return rb->body;
  if (Grid* g = e.get<Grid>(); g && g->physicsMode == GridPhysics::Dynamic) return g->body;
  return NO_BODY;
}
// a push of `dv` m/s (world) on whatever moves the entity
void push(Scene& sc, Entity& e, dvec3 dv) {
  if (glm::length(dv) < 1e-4) return;
  pushRemote(sc, e, dv);   // (the server pushing a client's player: its machine moves it)
  vec3 df = vec3(glm::inverse(frameXf(sc).rot) * dv);
  if (Character* ch = engine().character(e.id, false)) {
    ch->setVelocity(ch->velocity() + df);
    return;
  }
  BodyId b = bodyOf(e);
  if (b != NO_BODY && physics().exists(b)) {
    physics().addImpulse(b, df * physics().mass(b));
    return;
  }
  if (e.get<NavAgent>()) {   // kinematic agents slide over the navmesh for a moment (frame-local, along the ground)
    dvec3 upF = glm::inverse(frameXf(sc).rot) * upAt(sc, sc.world(&e).pos), v = dvec3(df);
    Knock& k = knocks()[e.id];
    k.vel = v - upF * glm::dot(v, upF);
    k.t = 0.35f;
  }
}
void knockback(Scene& sc, Entity& e, Health* h, const DamageInfo& d) {
  float k = d.knockback * (h ? h->knockbackScale : 1.0f) * (1 - std::clamp(statOr(sc, e.id, "knockbackResist", 0), 0.0f, 1.0f));
  if (k <= 0) return;
  dvec3 c = kit::actorCenter(sc, e), dir = dvec3(d.dir);
  if (glm::length(dir) < 1e-6) {
    Entity* s = sc.get(d.source);
    dir = s ? c - kit::actorCenter(sc, *s) : d.hasPoint ? c - d.point : dvec3(0);
  }
  dvec3 up = upAt(sc, c);
  if (glm::length(dir) < 1e-6) dir = up;
  dir = glm::normalize(glm::normalize(dir) + up * 0.35);
  push(sc, e, dir * (double)k);
}
void die(Scene& sc, Entity& e, Health& h, DamageInfo& d) {
  h.current = 0;
  h.dead = true;
  h.deadFor = 0;
  d.killed = true;
  if (NavAgent* na = e.get<NavAgent>(); na && na->mode != NavMode::Idle) navStop(e.id);
  if (Character* ch = engine().character(e.id, false)) {   // a dead player stops where it fell
    ch->setVelocity(vec3(0));
    ch->setEnabled(false);
  }
  if (!h.deathSound.empty()) fx(sc, kit::actorCenter(sc, e), "", vec4(1), h.deathSound, 1.0f);
  json args = {{"type", d.type}, {"amount", d.dealt}, {"zone", d.zone}};
  kit::send(sc, "died", e.id, d.source, args);
  if (d.source && sc.get(d.source)) kit::send(sc, "killed", d.source, e.id, args);
  std::vector<DeathHook> hs = deathHooks();
  for (auto& f : hs)
    if (Entity* again = sc.get(e.id)) f.fn(sc, *again, d);
}
// ray against a capsule (base, up, height, radius): the nearest t >= 0, or -1 (Inigo Quilez's capIntersect)
double rayCapsule(dvec3 ro, dvec3 rd, dvec3 pa, dvec3 pb, double r) {
  dvec3 ba = pb - pa, oa = ro - pa;
  double baba = glm::dot(ba, ba), bard = glm::dot(ba, rd), baoa = glm::dot(ba, oa), rdoa = glm::dot(rd, oa), oaoa = glm::dot(oa, oa);
  double a = baba - bard * bard, b = baba * rdoa - baoa * bard, c = baba * oaoa - baoa * baoa - r * r * baba, h = b * b - a * c;
  if (h >= 0.0 && a > 1e-12) {
    double t = (-b - std::sqrt(h)) / a, y = baoa + t * bard;
    if (y > 0.0 && y < baba) return t;
    dvec3 oc = y <= 0.0 ? oa : ro - pb;
    b = glm::dot(rd, oc);
    c = glm::dot(oc, oc) - r * r;
    h = b * b - c;
    if (h > 0.0) return -b - std::sqrt(h);
  } else {   // parallel to the axis: the end caps
    for (dvec3 p : {pa, pb}) {
      dvec3 oc = ro - p;
      double bb = glm::dot(rd, oc), cc = glm::dot(oc, oc) - r * r, hh = bb * bb - cc;
      if (hh > 0) return -bb - std::sqrt(hh);
    }
  }
  return -1;
}
bool isActor(Scene& sc, u32 id) {
  auto& a = frameLists(sc).actors;
  return std::binary_search(a.begin(), a.end(), id);
}
}  // namespace

namespace kit {
void onDamage(DamageHook fn) { damageHooks().push_back({std::move(fn), moduleEpoch()}); }
void onDeath(std::function<void(Scene&, Entity&, const DamageInfo&)> fn) { deathHooks().push_back({std::move(fn), moduleEpoch()}); }

float damage(Scene& sc, u32 target, DamageInfo& d) {
  d.dealt = 0;
  Entity* e = sc.get(target);
  if (!e || d.amount <= 0) return 0;
  if (routeOp(sc, target, damageOp(d))) return 0;   // another machine owns it: it applies the damage
  Health* h = e->get<Health>();
  if (!h) {   // no health: only pushed
    knockback(sc, *e, nullptr, d);
    return 0;
  }
  if (h->dead || h->invulnerable) return 0;
  if (!d.ignoreInvuln && h->invulnLeft > 0) return 0;
  if (d.source && d.source != target) d.amount *= 1 + statOr(sc, d.source, "damageDealt", 0);
  std::vector<DHook> hooks = damageHooks();
  for (auto& hk : hooks) {
    hk.fn(sc, *e, d);
    if (d.cancel || !sc.get(target)) return 0;
  }
  float amt = d.amount;
  if (amt <= 0) return 0;
  float res = resistOf(*h, d.type) + statOr(sc, target, "resist." + d.type, 0);
  amt *= 1 - std::min(res, 1.0f);   // 1 = immune, negative = weak to it
  if (!d.ignoreArmour) {
    float pts = std::max(0.0f, h->armour + statOr(sc, target, "armour", 0)) * (1 - std::clamp(d.pierce, 0.0f, 1.0f));
    amt *= 1 - std::min(0.8f, pts * 0.032f);
  }
  if (d.zone.empty() && d.hasPoint) {   // from the hit point: the top of the shape is the head
    ActorShape s;
    if (actorShape(sc, *e, s) && s.height > 0.5f) {
      double f = glm::dot(d.point - s.base, s.up) / s.height;
      d.zone = f >= 0.86 ? "head" : f <= 0.3 ? "leg" : "body";
    }
  }
  d.multiplier = zoneMult(*h, d.zone);
  amt *= d.multiplier * (1 + statOr(sc, target, "damageTaken", 0));
  if (amt <= 0) return 0;
  h->current -= amt;
  d.dealt = amt;
  h->invulnLeft = h->invulnTime;
  h->sinceHit = 0;
  h->lastAttacker = d.source;
  h->lastType = d.type;
  knockback(sc, *e, h, d);
  dvec3 at = d.hasPoint ? d.point : actorCenter(sc, *e);
  {   // numbers and the hurt sound: here, and from the server on every machine (kiti::fx)
    vec4 col = typeColor(d.type);
    if (d.multiplier > 1.2f) col = vec4(1.0f, 0.9f, 0.3f, 1);
    bool num = h->numbers && settings().value("damageNumbers", true);
    fx(sc, at, num ? strf(amt < 10 ? "%.1f" : "%.0f", amt) : "", col, h->current > 0 ? h->hurtSound : "", 0.9f, 0.9f);
  }
  json args = {{"amount", amt}, {"type", d.type}, {"zone", d.zone}, {"current", std::max(0.0f, h->current)}, {"max", h->max}};
  if (d.hasPoint) args["point"] = vecJson(d.point);
  send(sc, "hurt", target, d.source, args);
  if ((e = sc.get(target)) && (h = e->get<Health>()) && !h->dead && h->current <= 0) die(sc, *e, *h, d);
  return amt;
}
float damage(Scene& sc, u32 target, float amount, const std::string& type, u32 source) {
  DamageInfo d;
  d.amount = amount;
  d.type = type;
  d.source = source;
  return damage(sc, target, d);
}
float heal(Scene& sc, u32 target, float amount, u32 source) {
  Entity* e = sc.get(target);
  Health* h = e ? e->get<Health>() : nullptr;
  if (!h || h->dead || amount <= 0) return 0;
  if (routeOp(sc, target, json{{"op", "heal"}, {"amount", amount}, {"source", source}})) return 0;
  float before = h->current;
  h->current = std::min(h->max, h->current + amount);
  float got = h->current - before;
  if (got > 0) {
    if (h->numbers && settings().value("damageNumbers", true)) fx(sc, actorCenter(sc, *e) + upAt(sc, actorCenter(sc, *e)) * 0.1, strf("+%.0f", got), vec4(0.45f, 1, 0.5f, 1), "", 0);
    send(sc, "healed", target, source, json{{"amount", got}, {"current", h->current}});
  }
  return got;
}
void kill(Scene& sc, u32 target, u32 source, const std::string& type) {
  Entity* e = sc.get(target);
  Health* h = e ? e->get<Health>() : nullptr;
  if (!h || h->dead) return;
  if (routeOp(sc, target, json{{"op", "kill"}, {"source", source}, {"type", type}})) return;
  DamageInfo d;
  d.source = source;
  d.type = type;
  d.dealt = h->current;
  die(sc, *e, *h, d);
}
void revive(Scene& sc, u32 target, float fraction) {
  Entity* e = sc.get(target);
  Health* h = e ? e->get<Health>() : nullptr;
  if (!h) return;
  if (routeOp(sc, target, json{{"op", "revive"}, {"fraction", fraction}})) return;
  bool was = h->dead;
  h->dead = false;
  h->deadFor = 0;
  h->current = std::max(1.0f, h->max * std::clamp(fraction, 0.0f, 1.0f));
  h->invulnLeft = 1.0f;
  if (Character* ch = engine().character(e->id, false)) ch->setEnabled(true);
  if (was) send(sc, "revived", target, 0, json{{"current", h->current}});
}

int explode(Scene& sc, dvec3 w, const ExplodeOpts& o) {
  if (toServer(json{{"op", "explode"}, {"pos", vecJson(w)}, {"radius", o.radius}, {"damage", o.damage}, {"impulse", o.impulse}, {"dig", o.dig},
                    {"source", o.source}, {"type", o.type}}))
    return 0;   // the server blows it up (terrain edits, everyone's damage)
  float R = std::max(0.1f, o.radius);
  WorldXf fx = frameXf(sc);
  dvec3 local = fx.toLocal(w), up = upAt(sc, w);
  if (o.dig > 0)
    if (Entity* f = sc.get(sc.activeFrame))
      if (Terrain* t = f->get<Terrain>(); t && t->rt) {
        SdfEdit ed;
        ed.kind = EditKind::Dig;
        ed.center = local;
        ed.radius = o.dig;
        ed.normal = vec3(t->rt->upAt(local));
        ed.author = o.source;
        t->rt->edit(ed);
      }
  std::set<u32> pushed;
  if (physics().ready() && sc.playing) {   // loose bodies: a push away from the centre
    std::vector<RayHit> hits;
    physics().overlapSphere(local, R, hits);
    for (auto& hh : hits) {
      float m = physics().mass(hh.body);
      if (m <= 0) continue;
      dvec3 p;
      dquat q;
      physics().transform(hh.body, p, q);
      dvec3 d = p - local;
      double dist = glm::length(d);
      double k = std::clamp(1.0 - dist / R, 0.0, 1.0);
      dvec3 dir = dist > 1e-3 ? d / dist : glm::inverse(fx.rot) * up;
      dir = glm::normalize(dir + glm::inverse(fx.rot) * up * 0.3);
      physics().addImpulse(hh.body, vec3(dir * (double)(o.impulse * k * m)));
      if (hh.user) pushed.insert((u32)hh.user);
    }
  }
  int hurt = 0;
  std::vector<u32> actors = frameLists(sc).actors;
  for (u32 id : actors) {
    Entity* e = sc.get(id);
    if (!e) continue;
    ActorShape s;
    if (!actorShape(sc, *e, s)) continue;
    // nearest point of the actor's axis to the centre
    double along = std::clamp(glm::dot(w - s.base, s.up), 0.0, (double)s.height);
    dvec3 near = s.base + s.up * along;
    double dist = std::max(0.0, glm::distance(near, w) - s.radius);
    if (dist > R) continue;
    float k = 1.0f - (float)(dist / R);
    DamageInfo d;
    d.amount = id == o.source && !o.selfDamage ? 0.0f : o.damage * k;
    d.type = o.type;
    d.source = o.source;
    d.point = near;
    d.hasPoint = false;
    d.dir = vec3(glm::length(near - w) > 1e-3 ? glm::normalize(near - w) : up);
    d.knockback = pushed.count(id) ? 0.0f : o.impulse * k;
    d.ignoreInvuln = true;
    if (d.amount > 0 && damage(sc, id, d) > 0) hurt++;
    else if (d.knockback > 0 && (e = sc.get(id))) knockback(sc, *e, e->get<Health>(), d);
  }
  if (o.sound) audio::playAt("synth:explode", w, 1.0f);
  ai::noise(sc, w, R * 8, o.source, "explosion");
  send(sc, "explosion", 0, o.source, json{{"pos", vecJson(w)}, {"radius", R}, {"damage", o.damage}, {"dig", o.dig}, {"hurt", hurt}});
  return hurt;
}

bool hitscan(Scene& sc, dvec3 o, dvec3 dir, double maxDist, ActorHit& out, u32 ignore) {
  if (glm::length(dir) < 1e-9) return false;
  dir = glm::normalize(dir);
  double best = maxDist;
  bool found = false;
  if (physics().ready() && sc.playing) {   // the world (actors' own bodies are tested as capsules below)
    WorldXf fx = frameXf(sc);
    std::vector<RayHit> hits;
    physics().raycastAll(fx.toLocal(o), vec3(glm::inverse(fx.rot) * dir), maxDist, hits);
    for (auto& h : hits) {
      u32 u = (u32)h.user;
      if (u && (u == ignore || isActor(sc, u))) continue;
      if (h.dist < best) {
        best = h.dist;
        out = ActorHit{};
        out.entity = u ? u : sc.activeFrame;
        out.point = fx.toWorld(h.pos);
        out.normal = fx.rot * dvec3(h.normal);
        out.dist = h.dist;
        found = true;
      }
      break;
    }
  }
  for (u32 id : frameLists(sc).actors) {
    if (id == ignore) continue;
    Entity* e = sc.get(id);
    ActorShape s;
    if (!e || !actorShape(sc, *e, s)) continue;
    double r = s.radius;
    dvec3 a = s.base + s.up * r, b = s.base + s.up * std::max(r, (double)s.height - r);
    double t = rayCapsule(o, dir, a, b, r);
    if (t < 0 || t >= best) continue;
    best = t;
    out = ActorHit{};
    out.entity = id;
    out.point = o + dir * t;
    out.dist = t;
    out.actor = true;
    double along = glm::dot(out.point - s.base, s.up);
    dvec3 axis = s.base + s.up * std::clamp(along, r, std::max(r, (double)s.height - r));
    out.normal = glm::length(out.point - axis) > 1e-6 ? glm::normalize(out.point - axis) : -dir;
    double f = along / s.height;
    out.zone = f >= 0.86 ? "head" : f <= 0.3 ? "leg" : "body";
    found = true;
  }
  return found;
}
}  // namespace kit

namespace kiti {
void spawnPointFor(Scene& sc, Entity& e, dvec3& pos) {
  for (auto& [id, s] : sc.entities())
    if (s->get<SpawnPoint>()) {
      pos = toFrame(sc, sc.world(s.get()).pos);
      if (Entity* f = sc.get(sc.activeFrame))
        if (Terrain* t = f->get<Terrain>(); t && t->rt) pos = t->rt->groundBelow(pos) + t->rt->upAt(pos) * 1.2;
      return;
    }
  auto it = homes().find(e.id);
  if (it != homes().end()) pos = it->second;
}

void healthFrame(Scene& sc, double dt) {
  if (dt <= 0) return;
  std::vector<u32> gone;
  for (auto& [id, e] : sc.entities()) {
    Health* h = e->get<Health>();
    if (!h || !e->enabled || !authority(sc, id)) continue;   // (the server decides clients' players' health too)
    if (!homes().count(id)) homes()[id] = e->pos;
    if (hasStat(sc, id, "maxHealth")) {
      float m = std::max(1.0f, statOr(sc, id, "maxHealth", h->max));
      if (m != h->max) h->current = h->current * m / std::max(1.0f, h->max), h->max = m;
    }
    h->invulnLeft = std::max(0.0f, h->invulnLeft - (float)dt);
    h->sinceHit += (float)dt;
    if (h->dead) {
      h->deadFor += (float)dt;
      bool player = kit::localPlayerOf(id) >= 0 || engine().character(id, false);
      if (h->respawnTime > 0 && h->deadFor >= h->respawnTime) {
        dvec3 p = e->pos;
        spawnPointFor(sc, *e, p);
        if (Character* ch = engine().character(id, false)) {
          ch->setEnabled(true);
          ch->setPosition(p);
          ch->setVelocity(vec3(0));
        }
        e->pos = p;
        net::place(id);   // (a client's player: its machine puts it there too)
        kit::revive(sc, id, 1);
      } else if (!player && h->destroyAfter >= 0 && h->deadFor >= h->destroyAfter) gone.push_back(id);
      continue;
    }
    float regen = h->regen + statOr(sc, id, "healthRegen", 0);
    if (regen > 0 && h->sinceHit >= h->regenDelay && h->current < h->max) h->current = std::min(h->max, h->current + regen * (float)dt);
    if (h->current > h->max) h->current = h->max;
    // falls: the character's "landed" event (controllers.cpp, with the landing speed into the ground) does the damage
  }
  for (u32 id : gone) sc.destroy(id);
  // agents pushed by knockback slide over the navmesh
  for (auto it = knocks().begin(); it != knocks().end();) {
    Entity* e = sc.get(it->first);
    it->second.t -= (float)dt;
    if (!e || it->second.t <= 0) {
      it = knocks().erase(it);
      continue;
    }
    u32 f = navFrameOf(e->id);
    dvec3 to = e->pos + it->second.vel * dt, out;
    if (f && navMoveAlong(f, e->pos, to, out)) e->pos = out;
    it->second.vel *= std::exp(-5.0 * dt);
    ++it;
  }
}

void registerHealth() {
  kit::on("landed", [](Scene& sc, const kit::Event& ev) {   // a character landing faster than fallSpeed gets hurt
    Entity* e = sc.get(ev.entity);
    Health* h = e ? e->get<Health>() : nullptr;
    float v = ev.args.value("speed", 0.0f);
    if (h && !h->dead && h->fallDamage > 0 && v > h->fallSpeed) kit::damage(sc, ev.entity, (v - h->fallSpeed) * h->fallDamage, "fall");
  });
  ComponentType t{"Health", "Gameplay", "Hit points, regeneration, armour, resistances by damage type, hit zones, death and respawn. Damage: kit::damage, health.damage, Luau health.damage.", {}, [] { return std::make_unique<Health>(); }};
  t.fields = {KFIELD(Health, max, FieldType::Float, 1, 100000),
              KFIELD(Health, current, FieldType::Float, 0, 100000),
              KFIELD(Health, regen, FieldType::Float, 0, 1000, "per second"),
              KFIELD(Health, regenDelay, FieldType::Float, 0, 60, "seconds after a hit"),
              KFIELD(Health, armour, FieldType::Float, 0, 100, "3.2% less damage a point, at most 80%"),
              KFIELD(Health, resist, FieldType::String, 0, 0, "fire:0.5 poison:1 explosion:-0.5 (share taken off; negative = weak)"),
              KFIELD(Health, zones, FieldType::String, 0, 0, "hit zone multipliers by zone or bone name"),
              KFIELD(Health, invulnTime, FieldType::Float, 0, 5, "seconds immune after a hit"),
              KFIELD(Health, invulnerable, FieldType::Bool),
              KFIELD(Health, dead, FieldType::Bool),
              KFIELD(Health, respawnTime, FieldType::Float, 0, 600, "seconds; 0 = stays dead"),
              KFIELD(Health, destroyAfter, FieldType::Float, -1, 600, "non-players: removed this long after death (-1 never)"),
              KFIELD(Health, knockbackScale, FieldType::Float, 0, 10),
              KFIELD(Health, fallDamage, FieldType::Float, 0, 100, "per m/s over fallSpeed (characters)"),
              KFIELD(Health, fallSpeed, FieldType::Float, 0, 100, "m/s"),
              KFIELD(Health, hurtSound, FieldType::String),
              KFIELD(Health, deathSound, FieldType::String),
              KFIELD(Health, numbers, FieldType::Bool, 0, 0, "floating damage numbers")};
  registerComponentType(t);
  onEpochDrop([](u64 ep) {
    std::erase_if(damageHooks(), [ep](auto& h) { return h.epoch == ep; });
    std::erase_if(deathHooks(), [ep](auto& h) { return h.epoch == ep; });
  });
  engine().addUpdateHook([](double) {   // stopped playing: forget positions and pushes
    if (!engine().playing()) knocks().clear(), homes().clear();
  });

  registerCommand("health.get", "health.get <entity>: its Health", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player");
    Health* h = e ? e->get<Health>() : nullptr;
    if (!h) return fail("no Health on that entity");
    return json{{"entity", e->id}, {"current", h->current}, {"max", h->max}, {"dead", h->dead}, {"armour", h->armour + statOr(engine().scene, e->id, "armour", 0)},
                {"lastAttacker", h->lastAttacker}, {"lastType", h->lastType}, {"invulnLeft", h->invulnLeft}};
  });
  registerCommand("health.damage", "health.damage <entity> <amount> [type] [source] [zone]: hurt it through the damage pipeline", [](auto& a) {
    if (a.size() < 3) return fail("health.damage <entity> <amount> [type] [source] [zone]");
    Entity* e = kit::entityArg(a[1]);
    if (!e) return fail("no such entity");
    DamageInfo d;
    d.amount = (float)num(a[2]);
    if (a.size() > 3) d.type = a[3];
    if (a.size() > 4)
      if (Entity* s = kit::entityArg(a[4])) d.source = s->id;
    if (a.size() > 5) d.zone = a[5];
    float dealt = kit::damage(engine().scene, e->id, d);
    Health* h = e->get<Health>();
    return json{{"dealt", dealt}, {"zone", d.zone}, {"multiplier", d.multiplier}, {"killed", d.killed}, {"current", h ? h->current : 0}};
  });
  registerCommand("health.heal", "health.heal <entity> <amount>", [](auto& a) {
    if (a.size() < 3) return fail("health.heal <entity> <amount>");
    Entity* e = kit::entityArg(a[1]);
    if (!e) return fail("no such entity");
    return json{{"healed", kit::heal(engine().scene, e->id, (float)num(a[2]))}};
  });
  registerCommand("health.kill", "health.kill <entity>", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "");
    if (!e) return fail("no such entity");
    kit::kill(engine().scene, e->id);
    return json{{"ok", true}};
  });
  registerCommand("health.revive", "health.revive <entity> [fraction]", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "");
    if (!e) return fail("no such entity");
    kit::revive(engine().scene, e->id, a.size() > 2 ? (float)num(a[2], 1) : 1.0f);
    return json{{"ok", true}};
  });
  registerCommand("explode", "explode [x y z | ahead] [radius] [damage] [impulse] [dig]: an explosion (world point; ahead = 6 m in front of player 1)", [](auto& a) {
    Scene& sc = engine().scene;
    size_t i = 1;
    dvec3 w(0);
    if (a.size() >= 4 && a[1] != "ahead") w = dvec3(num(a[1]), num(a[2]), num(a[3])), i = 4;
    else {
      if (a.size() > 1 && a[1] == "ahead") i = 2;
      if (engine().players.empty()) return fail("no player: give x y z");
      auto& cam = engine().players[0].cam;
      ActorHit hit;
      w = kit::hitscan(sc, cam.pos, cam.forward(), 6, hit, kit::playerEntity(0)) ? hit.point : cam.pos + cam.forward() * 6.0;
    }
    ExplodeOpts o;
    if (a.size() > i) o.radius = (float)num(a[i]);
    if (a.size() > i + 1) o.damage = (float)num(a[i + 1]);
    if (a.size() > i + 2) o.impulse = (float)num(a[i + 2]);
    if (a.size() > i + 3) o.dig = (float)num(a[i + 3]);
    int n = kit::explode(sc, w, o);
    return json{{"hurt", n}, {"pos", vecJson(w)}};
  });
  registerCommand("hitscan", "hitscan [player]: what player 1's view ray hits (entity, distance, zone)", [](auto& a) {
    int p = a.size() > 1 ? std::atoi(a[1].c_str()) : 0;
    if (p >= (int)engine().players.size()) return fail("no such player");
    auto& cam = engine().players[p].cam;
    ActorHit h;
    if (!kit::hitscan(engine().scene, cam.pos, cam.forward(), 200, h, kit::playerEntity(p))) return json{{"hit", false}};
    Entity* e = engine().scene.get(h.entity);
    return json{{"hit", true}, {"entity", h.entity}, {"name", e ? e->name : ""}, {"dist", h.dist}, {"actor", h.actor}, {"zone", h.zone}, {"point", vecJson(h.point)}};
  });
}
}  // namespace kiti

}  // namespace kosmos
