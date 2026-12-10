// kit_combat.cpp: melee, guard and stamina (kits.h §8). The moves' numbers are DokuQuest's (src/sim/attack_moves.cpp,
// the owner's own game: lengths, live windows, recovery, lunge, damage and impact multipliers, targets per blow,
// reach), and so are the guard's (src/sim/combat_rpg.cpp, balance.h: stamina 100 / regen 28 after 0.45 s, block keeps
// 35% for 14, parry window 0.18 s for 18, dodge 30 for 0.4 s, posture 2 per damage). The blade itself is swept in
// kit_melee.cpp (the hand socket's real path while an attack animation plays, else the move's arc; shields, bones,
// Jolt casts), as are tool actions and dismemberment. Runs where the kit state is decided (offline: here; in a
// session: the server); a client's presses travel as "combat.act".
#include <imgui.h>

#include "anim.h"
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
// the move as the blade sweep sees it (kit_melee.cpp): the item's edge, cut and socket, else the moveset's
MeleeSwing swingOf(Scene& sc, Entity& e, const Combatant& c, const Move& m, Moveset ms) {
  MeleeSwing s;
  s.name = m.name, s.hitFrom = m.hitFrom, s.hitTo = m.hitTo, s.impact = m.impact, s.pierce = m.pierce, s.arc = m.arc;
  s.strikes = m.strikes, s.leftHand = m.leftHand;
  s.damage = baseDamage(sc, e.id, c, ms) * m.dmg;
  s.arcLen = (ms == Fist ? 0.62f : BLADE) * m.reach;
  static const float tip[] = {0.1f, 0.95f, 0.38f, 0.75f, 0.6f, 1.35f, 1.9f, 0.75f};   // by Moveset
  static const float cut[] = {0, 1, 0.7f, 1, 0.5f, 1, 0.4f, 0};
  s.edgeA = vec3(0, ms == Fist ? 0.0f : 0.12f, 0), s.edgeB = vec3(0, tip[ms], 0);
  s.edgeRadius = ms == Fist ? 0.06f : ms == Mace ? 0.06f : 0.03f;
  s.cut = cut[ms];
  if (ms == Fist) s.socket = m.leftHand ? "hand_l left_hand" : "hand_r right_hand hand";
  const ItemDef* d = heldDef(sc, e.id);
  s.weight = d && d->weight > 0 ? d->weight : (ms == Fist ? 0.5f : 1.5f);
  if (d && d->data.contains("weapon") && d->data["weapon"].is_object()) {
    const json& w = d->data["weapon"];
    if (w.contains("edge") && w["edge"].is_array() && w["edge"].size() == 2) {
      auto v = [](const json& j, vec3 def) { return j.is_array() && j.size() == 3 ? vec3(j[0].get<float>(), j[1].get<float>(), j[2].get<float>()) : def; };
      s.edgeA = v(w["edge"][0], s.edgeA), s.edgeB = v(w["edge"][1], s.edgeB);
    }
    s.edgeRadius = w.value("edgeRadius", s.edgeRadius);
    s.cut = w.value("cut", s.cut);
    s.socket = w.value("socket", s.socket);
  }
  return s;
}
bool hasShield(Scene& sc, u32 id) {
  Entity* e = sc.get(id);
  Equipment* eq = e ? e->get<Equipment>() : nullptr;
  if (!eq) return false;
  auto it = eq->worn.find("offhand");
  const ItemDef* d = it == eq->worn.end() || it->second.empty() ? nullptr : items::def(it->second.id);
  return d && d->data.contains("shield");
}
void startMove(Scene& sc, Entity& e, Combatant& c) {
  Moveset ms = movesetOf(heldDef(sc, e.id));
  if (c.comboT > COMBO_WINDOW) c.combo = 0;
  std::string tool = meleeToolPick(sc, e, c);   // (an axe at a tree chops, at a wolf swings)
  u8 id = !tool.empty() ? (u8)(MV_TOOL1 + (c.combo & 1)) : moveFor(ms, c.combo, sprinting(sc, e.id), airborne(e.id));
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
  c.hitStop = 0;
  audio::playAt(ms == Fist ? "synth:thud" : "synth:bow", kit::actorCenter(sc, e), 0.7f);
  if (!animTrigger(e.id, "attack"))   // (a graph with an "attack" trigger swings; the blade then follows the hand)
    for (u32 ch : e.children) animTrigger(ch, "attack");
  json ev{{"move", m.name}, {"combo", c.combo}, {"length", m.len}};
  if (!tool.empty()) ev["action"] = tool, ev["target"] = c.toolTarget;
  kit::send(sc, "attackStart", e.id, 0, ev);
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
void combatStagger(Scene& sc, Entity& e, Combatant& c, float secs, const char* why) {
  c.staggerT = std::max(c.staggerT, secs);
  c.move = 0, c.blocking = false, c.posture = 0;
  kit::send(sc, "staggered", e.id, 0, json{{"seconds", secs}, {"why", why}});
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
  meleeFrame(sc, dt);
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
      float t0 = c->moveT, fm = f;
      if (c->hitStop > 0) c->hitStop = std::max(0.0f, c->hitStop - f), fm = f * 0.05f;   // hit stop: the blow's clock held
      c->moveT += fm;
      MeleeSwing sw = swingOf(sc, e, *c, m, movesetOf(heldDef(sc, e.id)));
      if (c->tool >= 0) {
        if (c->moveT >= m.hitFrom) meleeToolStrike(sc, e, *c, sw);
      } else meleeSweep(sc, e, *c, sw, t0, c->moveT);
      if (!c->move) continue;   // (stopped: parried, recoiled)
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
              KFIELD(Combatant, staggerT, FieldType::Float, 0, 10, "seconds staggered left (read-only)"),
              KFIELD(Combatant, swingPath, FieldType::Int, 0, 2, "the blade sweeps from: 0 auto (the hand socket while an attack animation plays), 1 the hand socket, 2 the move's arc")};
  registerComponentType(t);
  registerMelee();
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
    if (c->blocking && src && d.type != "explosion" && d.type != "fall" && !(d.traced && hasShield(sc, e.id))) {   // (a shield met the blade or shot already)
      dvec3 f, up, to = kit::actorCenter(sc, *src) - kit::actorCenter(sc, e);
      aim(sc, e, f, up);
      to -= up * glm::dot(to, up);
      bool front = glm::length(to) < 1e-3 || glm::dot(glm::normalize(to), f) > 0.35;
      if (front) {
        if (c->blockT < c->parryWindow && spend(*c, c->parryCost)) {   // a parry: nothing taken, the attacker reels
          d.cancel = true;
          if (Combatant* sa = src->get<Combatant>()) combatStagger(sc, *src, *sa, STAGGER_TIME * 1.2f, "parried");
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
          combatStagger(sc, e, *c, 0.8f, "guard broken");
        }
      }
    }
    if (!d.cancel && d.amount > 0 && c->staggerT <= 0) {
      c->posture += d.amount * POSTURE_PER_DMG;
      if (c->posture >= c->maxPosture) combatStagger(sc, e, *c, STAGGER_TIME, "posture");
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
