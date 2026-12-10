// kit_combat.cpp: melee, guard and stamina (kits.h §8). The moves' numbers are DokuQuest's (src/sim/attack_moves.cpp,
// the owner's own game: lengths, live windows, recovery, lunge, damage and impact multipliers, targets per blow,
// reach), and so are the guard's (src/sim/combat_rpg.cpp, balance.h: stamina 100 / regen 28 after 0.45 s, block keeps
// 35% for 14, parry window 0.18 s for 18, dodge 30 for 0.4 s, posture 2 per damage). DokuQuest traced the blade along
// its drawn poses; here the blow sweeps an arc in front of the attacker over the live window (slashes across, thrusts
// straight out), at the attacker's pitch, so it works with any model. Runs where the kit state is decided (offline:
// here; in a session: the server); a client's presses travel as "combat.act".
#include <imgui.h>

#include "audio.h"
#include "kit_internal.h"
#include "net.h"
#include "ui.h"

namespace kosmos {
using namespace kiti;

namespace {
enum Moveset : u8 { Fist, Sword, Dagger, Axe, Tool, Greatsword, Spear, Mace };
struct Move {
  const char* name;
  float len, turnLock, hitFrom, hitTo, recovery, lunge, dmg, impact;
  u8 strikes;
  bool leftHand;
  float reach = 1, pierce = 0;
  float arc = 140;   // degrees swept across the live window (0: a thrust)
};
// DokuQuest's table (attack_moves.cpp MOVES): name len lock hitFrom hitTo recovery lunge dmg impact strikes left reach pierce
// (+ the arc each blow sweeps here; lunge in metres: DokuQuest's blocks are 1 m)
const Move MOVES[] = {
    {"none", 0, 0, 0, 0, 0, 0, 0, 0, 0, false},
    {"sword_1", 0.60f, 0.05f, 0.13f, 0.20f, 0.40f, 0.25f, 1.0f, 1.0f, 2, false, 1, 0, 140},
    {"sword_2", 0.62f, 0.08f, 0.20f, 0.25f, 0.42f, 0.60f, 1.0f, 1.0f, 2, false, 1, 0, -140},
    {"sword_3", 0.80f, 0.08f, 0.16f, 0.25f, 0.62f, 0.55f, 1.3f, 1.6f, 3, false, 1, 0, 120},
    {"sword_dash", 0.75f, 0.10f, 0.25f, 0.35f, 0.60f, 1.30f, 1.1f, 1.4f, 2, false, 1, 0, 0},
    {"sword_air", 0.70f, 0.10f, 0.25f, 0.36f, 0.52f, 0.20f, 1.5f, 1.2f, 2, false, 1, 0, 60},
    {"dagger_1", 0.42f, 0.03f, 0.10f, 0.20f, 0.24f, 0.45f, 0.8f, 0.6f, 1, false, 1, 0, 0},
    {"dagger_2", 0.45f, 0.04f, 0.13f, 0.20f, 0.26f, 0.40f, 0.8f, 0.6f, 1, false, 1, 0, -110},
    {"dagger_3", 0.70f, 0.08f, 0.25f, 0.30f, 0.45f, 0.90f, 1.2f, 1.0f, 1, false, 1, 0, 0},
    {"axe_1", 0.85f, 0.08f, 0.16f, 0.25f, 0.70f, 0.45f, 1.0f, 1.6f, 1, false, 1.f, 0.22f, 120},
    {"axe_2", 0.90f, 0.10f, 0.16f, 0.23f, 0.78f, 0.45f, 1.1f, 1.7f, 1, false, 1.f, 0.22f, -120},
    {"fist_1", 0.42f, 0.03f, 0.13f, 0.23f, 0.25f, 0.40f, 1.0f, 0.6f, 1, true, 1, 0, 0},
    {"fist_2", 0.42f, 0.03f, 0.13f, 0.23f, 0.25f, 0.40f, 1.0f, 0.7f, 1, false, 1, 0, 0},
    {"fist_3", 0.58f, 0.05f, 0.13f, 0.23f, 0.45f, 0.40f, 1.3f, 1.2f, 1, true, 1, 0, 70},
    {"tool_1", 0.60f, 0.06f, 0.15f, 0.18f, 0.40f, 0.10f, 1.0f, 1.0f, 1, false, 1, 0, 60},
    {"tool_2", 0.62f, 0.06f, 0.15f, 0.18f, 0.42f, 0.10f, 1.0f, 1.0f, 1, false, 1, 0, -60},
    {"greatsword_1", 0.86f, 0.09f, 0.36f, 0.54f, 0.66f, 0.32f, 1.0f, 1.4f, 2, false, 1.15f, 0.12f, 150},
    {"greatsword_2", 0.78f, 0.08f, 0.30f, 0.46f, 0.60f, 0.24f, 1.0f, 1.4f, 2, false, 1.15f, 0.12f, -150},
    {"spear_1", 0.85f, 0.08f, 0.28f, 0.42f, 0.58f, 0.90f, 1.0f, 1.1f, 2, false, 1.35f, 0, 0},
    {"spear_2", 0.75f, 0.08f, 0.22f, 0.36f, 0.52f, 0.40f, 1.0f, 1.1f, 2, false, 1.35f, 0, 40},
    {"mace_1", 0.85f, 0.08f, 0.16f, 0.25f, 0.70f, 0.45f, 1.0f, 1.6f, 1, false, 0.9f, 0.22f, 120},
    {"mace_2", 0.90f, 0.10f, 0.16f, 0.23f, 0.78f, 0.45f, 1.1f, 1.6f, 1, false, 0.9f, 0.22f, -120},
};
enum : u8 { MV_NONE, MV_SWORD1, MV_SWORD2, MV_SWORD3, MV_SWORD_DASH, MV_SWORD_AIR, MV_DAGGER1, MV_DAGGER2, MV_DAGGER3, MV_AXE1, MV_AXE2,
            MV_FIST1, MV_FIST2, MV_FIST3, MV_TOOL1, MV_TOOL2, MV_GS1, MV_GS2, MV_SPEAR1, MV_SPEAR2, MV_MACE1, MV_MACE2, MV_COUNT };
constexpr float COMBO_WINDOW = 0.8f, POSTURE_PER_DMG = 2.f, STAGGER_TIME = 1.0f, STAGGER_TAKE = 1.5f;
constexpr float BLADE = 1.05f;   // m: a sword's reach from the shoulder (fists 0.55)

const Move& moveOf(int id) { return MOVES[id > 0 && id < MV_COUNT ? id : 0]; }
int comboLength(Moveset m) { return m == Axe || m == Tool || m == Greatsword || m == Spear || m == Mace ? 2 : 3; }
u8 moveFor(Moveset m, int n, bool dash, bool air) {   // (attack_moves.cpp attackMoveFor)
  int k = ((n % comboLength(m)) + comboLength(m)) % comboLength(m);
  switch (m) {
    case Sword: return air ? (u8)MV_SWORD_AIR : dash ? (u8)MV_SWORD_DASH : (u8)(MV_SWORD1 + k);
    case Dagger: return air ? (u8)MV_SWORD_AIR : dash ? (u8)MV_DAGGER3 : (u8)(MV_DAGGER1 + k);
    case Axe: return air ? (u8)MV_SWORD_AIR : dash ? (u8)MV_AXE2 : (u8)(MV_AXE1 + k);
    case Fist: return dash || air ? (u8)MV_FIST2 : (u8)(MV_FIST1 + k);
    case Tool: return dash || air ? (u8)MV_TOOL1 : (u8)(MV_TOOL1 + k);
    case Greatsword: return air ? (u8)MV_SWORD_AIR : dash ? (u8)MV_AXE2 : (u8)(MV_GS1 + k);
    case Spear: return air ? (u8)MV_SWORD_AIR : dash ? (u8)MV_AXE2 : (u8)(MV_SPEAR1 + k);
    case Mace: return air ? (u8)MV_SWORD_AIR : dash ? (u8)MV_MACE2 : (u8)(MV_MACE1 + k);
  }
  return MV_FIST1;
}
const ItemDef* heldDef(Scene& sc, u32 id) {
  Entity* e = sc.get(id);
  Equipment* eq = e ? e->get<Equipment>() : nullptr;
  if (!eq) return nullptr;
  auto it = eq->worn.find("mainhand");
  return it == eq->worn.end() || it->second.empty() ? nullptr : items::def(it->second.id);
}
Moveset movesetOf(const ItemDef* d) {
  if (!d) return Fist;
  std::string m = d->data.value("moveset", std::string());
  if (m == "sword") return Sword;
  if (m == "dagger") return Dagger;
  if (m == "axe") return Axe;
  if (m == "greatsword") return Greatsword;
  if (m == "spear") return Spear;
  if (m == "mace") return Mace;
  if (m == "tool") return Tool;
  if (d->hasTag("weapon")) return Sword;
  return Fist;
}
float baseDamage(Scene& sc, u32 id, const Combatant& c, Moveset m) {
  const ItemDef* d = heldDef(sc, id);
  if (d && d->data.contains("weapon") && d->data["weapon"].contains("damage")) return d->data["weapon"]["damage"].get<float>();
  return m == Fist ? c.fistDamage : m == Dagger ? 10 : m == Greatsword ? 22 : m == Axe || m == Mace ? 18 : m == Tool ? 8 : 14;
}
Character* charOf(u32 id) { return engine().character(id, false); }
bool airborne(u32 id) {
  Character* c = charOf(id);
  return c && !c->onGround();
}
bool sprinting(Scene& sc, u32 id) {
  Character* c = charOf(id);
  return c && glm::length(c->velocity()) > 5.5f && !airborne(id) && sc.get(id);
}
// facing and pitch: a player's body faces where it looks (Script props "pitch"); others: their rotation
void aim(Scene& sc, Entity& e, dvec3& fwd, dvec3& up) {
  WorldXf w = sc.world(&e);
  up = upAt(sc, w.pos);
  fwd = w.rot * dvec3(0, 0, -1);
  fwd -= up * glm::dot(fwd, up);
  fwd = glm::length(fwd) > 1e-6 ? glm::normalize(fwd) : dvec3(1, 0, 0);
  if (Script* s = e.get<Script>()) {
    double p = s->props.value("pitch", 0.0);
    fwd = glm::normalize(fwd * std::cos(p) + up * std::sin(p));
  }
}
bool spend(Combatant& c, float n) {
  if (c.stamina < n) return false;
  c.stamina -= n;
  c.sinceSpend = 0;
  return true;
}
// shortest distance between segments p1q1 and p2q2
double segSeg(dvec3 p1, dvec3 q1, dvec3 p2, dvec3 q2) {
  dvec3 d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
  double a = glm::dot(d1, d1), e = glm::dot(d2, d2), f = glm::dot(d2, r), s = 0, t = 0;
  if (a < 1e-12 && e < 1e-12) return glm::length(r);
  if (a < 1e-12) t = std::clamp(f / e, 0.0, 1.0);
  else {
    double c = glm::dot(d1, r);
    if (e < 1e-12) s = std::clamp(-c / a, 0.0, 1.0);
    else {
      double b = glm::dot(d1, d2), den = a * e - b * b;
      s = den > 1e-12 ? std::clamp((b * f - c * e) / den, 0.0, 1.0) : 0.0;
      t = (b * s + f) / e;
      if (t < 0) t = 0, s = std::clamp(-c / a, 0.0, 1.0);
      else if (t > 1) t = 1, s = std::clamp((b - c) / a, 0.0, 1.0);
    }
  }
  return glm::length((p1 + d1 * s) - (p2 + d2 * t));
}
// the blade at move time t (world): from the shoulder out, swept across the arc over the live window
void bladeAt(Scene& sc, Entity& e, const Move& m, float t, Moveset ms, dvec3& a, dvec3& b) {
  dvec3 fwd, up;
  aim(sc, e, fwd, up);
  dvec3 right = glm::normalize(glm::cross(fwd, up));
  ActorShape s;
  kit::actorShape(sc, e, s);
  dvec3 shoulder = s.base + s.up * (double)(s.height * 0.78f) + right * (m.leftHand ? -0.25 : 0.25);
  float k = m.hitTo > m.hitFrom ? std::clamp((t - m.hitFrom) / (m.hitTo - m.hitFrom), 0.0f, 1.0f) : 1.0f;
  double ang = glm::radians((double)m.arc * (0.5 - k));
  dvec3 dir = glm::normalize(fwd * std::cos(ang) + right * std::sin(ang));
  double len = (ms == Fist ? 0.62 : BLADE) * m.reach * (m.arc == 0 ? 0.75 + 0.25 * k : 1.0);
  a = shoulder + dir * 0.15;
  b = shoulder + dir * len;
}
void stagger(Scene& sc, Entity& e, Combatant& c, float secs, const char* why) {
  c.staggerT = std::max(c.staggerT, secs);
  c.move = 0, c.blocking = false, c.posture = 0;
  kit::send(sc, "staggered", e.id, 0, json{{"seconds", secs}, {"why", why}});
}
// the live window of the running move: whoever the blade passes through (up to `strikes` a move)
void meleeHits(Scene& sc, Entity& e, Combatant& c, float t0, float t1) {
  const Move& m = moveOf(c.move);
  if (t1 < m.hitFrom || t0 > m.hitTo) return;
  Moveset ms = movesetOf(heldDef(sc, e.id));
  float dmg = baseDamage(sc, e.id, c, ms) * m.dmg;
  for (float t = std::max(t0, m.hitFrom); (int)c.hitThisMove.size() < m.strikes; t += 1.0f / 120) {
    float tt = std::min(t, std::min(t1, m.hitTo));
    dvec3 a, b;
    bladeAt(sc, e, m, tt, ms, a, b);
    for (u32 id : frameLists(sc).actors) {
      if (id == e.id || std::find(c.hitThisMove.begin(), c.hitThisMove.end(), id) != c.hitThisMove.end()) continue;
      Entity* o = sc.get(id);
      ActorShape s;
      if (!o || !kit::actorShape(sc, *o, s)) continue;
      if (Health* h = o->get<Health>(); h && h->dead) continue;
      dvec3 ca = s.base + s.up * (double)s.radius, cb = s.base + s.up * (double)std::max(s.radius, s.height - s.radius);
      if (segSeg(a, b, ca, cb) > s.radius + 0.08) continue;
      c.hitThisMove.push_back(id);
      DamageInfo d;
      d.amount = dmg;
      d.type = "physical";
      d.source = e.id;
      d.point = b;
      d.hasPoint = true;
      d.dir = vec3(glm::normalize(b - a));
      d.knockback = 2.2f * m.impact;
      d.pierce = m.pierce;
      float dealt = kit::damage(sc, id, d);
      kit::send(sc, "attackHit", e.id, id, json{{"move", m.name}, {"damage", dealt}, {"zone", d.zone}});
      if ((int)c.hitThisMove.size() >= m.strikes) break;
    }
    if (tt >= std::min(t1, m.hitTo)) break;
  }
}
void startMove(Scene& sc, Entity& e, Combatant& c) {
  Moveset ms = movesetOf(heldDef(sc, e.id));
  if (c.comboT > COMBO_WINDOW) c.combo = 0;
  u8 id = moveFor(ms, c.combo, sprinting(sc, e.id), airborne(e.id));
  const Move& m = moveOf(id);
  if (!spend(c, 6 + 6 * m.dmg)) {
    kit::send(sc, "tooTired", e.id, 0, json::object());
    return;
  }
  c.move = id;
  c.moveT = 0;
  c.comboT = 0;   // (a press queued during this move chains on; 0.8 s after its end the chain starts again)
  c.combo++;
  c.queued = false;
  c.hitThisMove.clear();
  c.blocking = false;
  if (m.lunge > 0) {   // a lunge: the body is carried forward over the strike
    dvec3 fwd, up;
    aim(sc, e, fwd, up);
    fwd -= up * glm::dot(fwd, up);
    if (glm::length(fwd) > 1e-6) {
      dvec3 v = glm::normalize(fwd) * (double)(m.lunge / std::max(0.1f, m.hitTo));
      if (Character* ch = charOf(e.id)) ch->setVelocity(ch->velocity() + vec3(glm::inverse(frameXf(sc).rot) * v));
      pushRemote(sc, e, v);
    }
  }
  audio::playAt(ms == Fist ? "synth:thud" : "synth:bow", kit::actorCenter(sc, e), 0.7f);
  kit::send(sc, "attackStart", e.id, 0, json{{"move", m.name}, {"combo", c.combo}, {"length", m.len}});
}
Combatant* comb(Scene& sc, u32 id) {
  Entity* e = sc.get(id);
  return e ? e->get<Combatant>() : nullptr;
}
}  // namespace

namespace combat {
std::string moveName(int m) { return moveOf(m).name; }
float stamina(Scene& sc, u32 id) {
  Combatant* c = comb(sc, id);
  return c ? c->stamina : 0;
}
bool attack(Scene& sc, u32 id) {
  Combatant* c = comb(sc, id);
  if (!c) return false;
  if (routeOp(sc, id, json{{"op", "combat"}, {"act", "attack"}})) return true;
  Entity* e = sc.get(id);
  if (Health* h = e->get<Health>(); h && h->dead) return false;
  if (c->staggerT > 0) return false;
  if (c->move) {   // a press during a move is kept for its recovery point
    c->queued = true;   // (taken at the move's recovery point: DokuQuest keeps an early press for then)
    return true;
  }
  startMove(sc, *e, *c);
  return c->move != 0;
}
void block(Scene& sc, u32 id, bool raised) {
  Combatant* c = comb(sc, id);
  if (!c) return;
  if (routeOp(sc, id, json{{"op", "combat"}, {"act", raised ? "block" : "unblock"}})) return;
  if (raised && !c->blocking && c->staggerT <= 0 && !c->move) c->blocking = true, c->blockT = 0;
  if (!raised) c->blocking = false;
}
bool dodge(Scene& sc, u32 id, dvec3 dir) {
  Combatant* c = comb(sc, id);
  Entity* e = sc.get(id);
  if (!c || !e) return false;
  if (!authority(sc, id)) {   // (the push is ours to make at once: the server makes the same one)
    routeOp(sc, id, json{{"op", "combat"}, {"act", "dodge"}, {"dir", vecJson(dir)}});
    if (Character* ch = charOf(id); ch && c->stamina >= c->dodgeCost) ch->setVelocity(ch->velocity() + vec3(glm::inverse(frameXf(sc).rot) * (glm::normalize(dir) * 7.0)));
    return true;
  }
  if (c->staggerT > 0 || c->dodgeT > 0 || !spend(*c, c->dodgeCost)) return false;
  dvec3 up = upAt(sc, sc.world(e).pos);
  dir -= up * glm::dot(dir, up);
  if (glm::length(dir) < 1e-6) {
    dvec3 f;
    aim(sc, *e, f, up);
    dir = -f;
  }
  dir = glm::normalize(dir);
  c->dodgeT = c->dodgeTime;
  c->move = 0, c->blocking = false;
  if (Character* ch = charOf(id)) ch->setVelocity(ch->velocity() + vec3(glm::inverse(frameXf(sc).rot) * (dir * 7.0)));
  pushRemote(sc, *e, dir * 7.0);
  kit::send(sc, "dodged", id, 0, json::object());
  return true;
}
}  // namespace combat

namespace kiti {
void combatOp(Scene& sc, u32 id, const json& op) {   // kit_net.cpp: a client's press, on the server
  std::string act = op.value("act", std::string());
  if (act == "attack") combat::attack(sc, id);
  else if (act == "block") combat::block(sc, id, true);
  else if (act == "unblock") combat::block(sc, id, false);
  else if (act == "dodge") {
    json d = op.value("dir", json::array({0, 0, 0}));
    combat::dodge(sc, id, d.is_array() && d.size() == 3 ? dvec3(d[0].get<double>(), d[1].get<double>(), d[2].get<double>()) : dvec3(0));
  }
}
void combatFrame(Scene& sc, double dt) {
  // local players' presses (the kit reads the actions only for players with a Combatant)
  Engine& en = engine();
  if (sc.playing && !en.server)
    for (auto& pv : localPlayers()) {
      Entity* e = sc.get(pv.entity);
      Combatant* c = e ? e->get<Combatant>() : nullptr;
      if (!c || ui::capturing(pv.index)) continue;
      bool kbm = kbmFor(pv.pad);
      const Actions& A = actions();
      bool gun = weapons::def(sc, e->id) != nullptr;
      bool atk = A.pressed("attack", en.input, pv.pad, kbm), atkDown = A.down("attack", en.input, pv.pad, kbm);
      if (gun) weapons::trigger(sc, e->id, atkDown, atk, pv.eye, pv.fwd);
      else if (atk) combat::attack(sc, e->id);
      bool blk = A.down("block", en.input, pv.pad, kbm);
      static std::array<bool, 8> was{};
      if (pv.index >= 0 && pv.index < 8 && blk != was[(size_t)pv.index] && !gun) combat::block(sc, e->id, blk), was[(size_t)pv.index] = blk;
      if (A.pressed("dodge", en.input, pv.pad, kbm)) {
        Character* ch = charOf(e->id);
        dvec3 v = ch ? fromFrame(sc, ch->position() + dvec3(ch->velocity())) - fromFrame(sc, ch->position()) : dvec3(0);
        combat::dodge(sc, e->id, v);
      }
      if (gun && A.pressed("reload", en.input, pv.pad, kbm)) weapons::reload(sc, e->id);
      if (gun && A.pressed("fire_mode", en.input, pv.pad, kbm)) weapons::nextMode(sc, e->id);
    }
  if (dt <= 0) return;
  for (auto& [id, ep] : sc.entities()) {
    Combatant* c = ep->get<Combatant>();
    if (!c || !authority(sc, id)) continue;
    Entity& e = *ep;
    float f = (float)dt;
    c->comboT += f;
    c->dodgeT = std::max(0.0f, c->dodgeT - f);
    c->staggerT = std::max(0.0f, c->staggerT - f);
    c->sinceSpend += f;
    if (c->blocking) c->blockT += f;
    if (c->sinceSpend >= c->staminaDelay && !c->blocking) c->stamina = std::min(c->maxStamina, c->stamina + c->staminaRegen * f);
    if (c->staggerT <= 0) c->posture = std::max(0.0f, c->posture - c->postureDecay * f);
    if (c->move) {
      const Move& m = moveOf(c->move);
      float t0 = c->moveT;
      c->moveT += f;
      meleeHits(sc, e, *c, t0, c->moveT);
      if (c->queued && c->moveT >= m.recovery) startMove(sc, e, *c);
      else if (c->moveT >= m.len) c->move = 0, c->comboT = 0;
    }
  }
}
void registerCombat() {
  ComponentType t{"Combatant", "Gameplay", "Fights: melee moves and combos, stamina, block/parry, dodge, posture. Guns: what the main hand holds (items' \"weapon\").",
                  {}, [] { return std::make_unique<Combatant>(); }};
  t.fields = {KFIELD(Combatant, stamina, FieldType::Float, 0, 1000), KFIELD(Combatant, maxStamina, FieldType::Float, 1, 1000),
              KFIELD(Combatant, staminaRegen, FieldType::Float, 0, 1000, "per second"), KFIELD(Combatant, posture, FieldType::Float, 0, 1000),
              KFIELD(Combatant, maxPosture, FieldType::Float, 1, 1000), KFIELD(Combatant, blockKeep, FieldType::Float, 0, 1, "share of a blow a guard lets through"),
              KFIELD(Combatant, parryWindow, FieldType::Float, 0, 1, "seconds after raising the guard"), KFIELD(Combatant, dodgeTime, FieldType::Float, 0, 2),
              KFIELD(Combatant, fistDamage, FieldType::Float, 0, 1000), KFIELD(Combatant, hud, FieldType::Bool),
              KFIELD(Combatant, move, FieldType::Int, 0, 64, "the melee move running (read-only)"), KFIELD(Combatant, blocking, FieldType::Bool),
              KFIELD(Combatant, staggerT, FieldType::Float, 0, 10, "seconds staggered left (read-only)")};
  registerComponentType(t);
  json& b = actions().bindings();
  if (!b.contains("attack")) b["attack"] = json::array({"mouse:left", "axis:RT"});
  if (!b.contains("block")) b["block"] = json::array({"mouse:right", "axis:LT"});
  if (!b.contains("dodge")) b["dodge"] = json::array({"key:LeftAlt", "pad:B"});
  if (!b.contains("reload")) b["reload"] = json::array({"key:R", "pad:Left"});
  if (!b.contains("fire_mode")) b["fire_mode"] = json::array({"key:X"});
  // incoming blows: dodge, guard (block / parry), posture
  kit::onDamage([](Scene& sc, Entity& e, DamageInfo& d) {
    Combatant* c = e.get<Combatant>();
    if (!c) return;
    if (c->dodgeT > 0 && d.type != "fall" && d.type != "drown") {
      d.cancel = true;
      kit::send(sc, "dodged", e.id, d.source, json{{"blow", d.amount}});
      return;
    }
    if (c->staggerT > 0) d.amount *= STAGGER_TAKE;   // (an opening)
    Entity* src = sc.get(d.source);
    if (c->blocking && src && d.type != "explosion" && d.type != "fall") {
      dvec3 f, up, to = kit::actorCenter(sc, *src) - kit::actorCenter(sc, e);
      aim(sc, e, f, up);
      to -= up * glm::dot(to, up);
      bool front = glm::length(to) < 1e-3 || glm::dot(glm::normalize(to), f) > 0.35;
      if (front) {
        if (c->blockT < c->parryWindow && spend(*c, c->parryCost)) {   // a parry: nothing taken, the attacker reels
          d.cancel = true;
          if (Combatant* sa = src->get<Combatant>()) stagger(sc, *src, *sa, STAGGER_TIME * 1.2f, "parried");
          audio::playAt("synth:hook_clank", kit::actorCenter(sc, e), 0.9f);
          kit::send(sc, "parried", e.id, d.source, json{{"blow", d.amount}});
          return;
        }
        if (spend(*c, c->blockCost)) {
          d.amount *= c->blockKeep;
          d.knockback *= 0.3f;
          audio::playAt("synth:hit", kit::actorCenter(sc, e), 0.8f);
          kit::send(sc, "blocked", e.id, d.source, json{{"blow", d.amount / std::max(0.01f, c->blockKeep)}, {"kept", d.amount}});
        } else {
          kit::send(sc, "guardBroken", e.id, d.source, json::object());
          stagger(sc, e, *c, 0.8f, "guard broken");
        }
      }
    }
    if (!d.cancel && d.amount > 0 && c->staggerT <= 0) {
      c->posture += d.amount * POSTURE_PER_DMG;
      if (c->posture >= c->maxPosture) stagger(sc, e, *c, STAGGER_TIME, "posture");
    }
  });
  engine().addHud([](LocalPlayer& p, ivec4 r) {   // stamina (and the gun's ammo: kit_weapons.cpp) under the crosshair
    Scene& sc = engine().scene;
    Entity* e = sc.playing ? sc.get(p.entity) : nullptr;
    Combatant* c = e ? e->get<Combatant>() : nullptr;
    if (!c || !c->hud || r.z <= 0) return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    float w = 160, x = r.x + r.z * 0.5f - w * 0.5f, y = r.y + r.w * 0.5f + 60;
    if (c->stamina < c->maxStamina - 0.5f) {
      dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + 6), IM_COL32(0, 0, 0, 140), 3);
      dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w * c->stamina / c->maxStamina, y + 6), IM_COL32(240, 200, 70, 230), 3);
    }
    if (c->posture > 1) {
      dl->AddRectFilled(ImVec2(x, y + 9), ImVec2(x + w, y + 13), IM_COL32(0, 0, 0, 120), 2);
      dl->AddRectFilled(ImVec2(x, y + 9), ImVec2(x + w * std::min(1.0f, c->posture / c->maxPosture), y + 13), IM_COL32(230, 90, 60, 220), 2);
    }
    if (c->staggerT > 0) dl->AddText(ImVec2(x + w * 0.5f - 30, y - 22), IM_COL32(255, 120, 90, 255), "Staggered");
    if (c->blocking) dl->AddText(ImVec2(x + w * 0.5f - 18, y - 22), IM_COL32(160, 210, 255, 255), "Guard");
  });
  registerCommand("combat.attack", "combat.attack [entity]: a melee press (the next move of its combo)", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player");
    return e ? json{{"ok", combat::attack(engine().scene, e->id)}} : fail("no such entity");
  });
  registerCommand("combat.block", "combat.block <entity> on|off", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player");
    if (!e) return fail("no such entity");
    combat::block(engine().scene, e->id, a.size() < 3 || a[2] != "off");
    return json{{"ok", true}};
  });
  registerCommand("combat.dodge", "combat.dodge [entity]: dodge backwards", [](auto& a) {
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player");
    return e ? json{{"ok", combat::dodge(engine().scene, e->id, dvec3(0))}} : fail("no such entity");
  });
  registerCommand("combat.status", "combat.status [entity]: stamina, posture, the move running, guard, the held weapon", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = kit::entityArg(a.size() > 1 ? a[1] : "player");
    Combatant* c = e ? e->get<Combatant>() : nullptr;
    if (!c) return fail("no Combatant on that entity");
    WeaponState w = weapons::state(sc, e->id);
    return json{{"stamina", c->stamina}, {"posture", c->posture}, {"move", combat::moveName(c->move)}, {"moveT", c->moveT}, {"combo", c->combo},
                {"blocking", c->blocking}, {"staggered", c->staggerT}, {"dodging", c->dodgeT}, {"moveset", heldDef(sc, e->id) ? heldDef(sc, e->id)->id : "fists"},
                {"gun", w.armed}, {"mag", w.mag}, {"magSize", w.magSize}, {"reserve", w.reserve}, {"reloading", w.reloading}, {"mode", w.mode}};
  });
  registerCommand("combat.moves", "combat.moves: the melee move table (DokuQuest's numbers)", [](auto&) {
    json r = json::array();
    for (int i = 1; i < MV_COUNT; i++) {
      const Move& m = MOVES[i];
      r.push_back(json{{"name", m.name}, {"len", m.len}, {"live", {m.hitFrom, m.hitTo}}, {"recovery", m.recovery}, {"dmg", m.dmg}, {"impact", m.impact},
                       {"strikes", m.strikes}, {"reach", m.reach}});
    }
    return r;
  });
}
}  // namespace kiti

}  // namespace kosmos
