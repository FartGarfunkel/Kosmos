// game.cpp: the game module (hot-reloaded: rebuild with `ninja -C build kosmos_game` while the editor runs and the
// change is live in about a second). Everything here is gameplay; the engine stays generic.
//   Player behaviour: moves like the engine's Character (walk, sprint, jump, crouch, swim; the suit's jetpack, zero-G
//   flight and mag boots; network prediction) through characterControl/characterCamera, plus the tools below.
//   Multitool: dig / add / flatten / paint the smooth terrain (Astroneer-style), collecting what it digs.
//   Builder: cube grids at any voxel size (2.5 cm .. 1 m); P turns a grid into a physical body that can fall.
//   Hands: push physical things; G drops a crate.
// Per-player state is kept in the Script's props (JSON), so it survives hot reloads and is saved with the world.
#include <SDL.h>

#include "kosmos.h"

using namespace kosmos;

namespace {

enum ToolId { T_DIG, T_FLATTEN, T_PAINT, T_BUILD, T_HANDS, T_COUNT };
const char* kToolName[T_COUNT] = {"Multitool", "Flatten", "Paint", "Build", "Hands"};
const char* kToolHint[T_COUNT] = {"LMB dig  |  RMB add soil  |  wheel size", "LMB level the ground to where you started",
                                  "LMB paint  |  [ ] material", "LMB place  |  RMB remove  |  wheel voxel size  |  P make it physical",
                                  "LMB push  |  G drop a crate"};
const float kGridSizes[] = {0.025f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f};
const char* kGridNames[] = {"2.5 cm", "5 cm", "10 cm", "25 cm", "50 cm", "1 m"};

dquat getQ(const json& p) {
  if (!p.contains("q")) return dquat(1, 0, 0, 0);
  auto& a = p["q"];
  return glm::normalize(dquat(a[0].get<double>(), a[1].get<double>(), a[2].get<double>(), a[3].get<double>()));
}
void setQ(json& p, dquat q) { p["q"] = {q.w, q.x, q.y, q.z}; }

dquat rotationBetween(dvec3 a, dvec3 b) {
  a = glm::normalize(a);
  b = glm::normalize(b);
  double d = glm::dot(a, b);
  if (d > 0.999999) return dquat(1, 0, 0, 0);
  if (d < -0.999999) {
    dvec3 ax = glm::cross(dvec3(1, 0, 0), a);
    if (glm::length(ax) < 1e-6) ax = glm::cross(dvec3(0, 0, 1), a);
    return glm::angleAxis(PI, glm::normalize(ax));
  }
  dvec3 c = glm::cross(a, b);
  return glm::normalize(dquat(1 + d, c.x, c.y, c.z));
}

struct Controls {
  vec2 move{0}, look{0};
  bool jump = false, jet = false, sprint = false, use = false, usePressed = false, alt = false, altPressed = false;
  int toolDelta = 0, sizeDelta = 0, matDelta = 0;
  bool crate = false, physical = false;
};

Controls readControls(Engine& en, LocalPlayer& lp) {
  Controls c;
  Input& in = en.input;
  if (en.paused) return c;
  int padIdx = lp.pad >= 0 ? lp.pad : in.sharedPad;   // player 1: keyboard and mouse, plus their gamepad
  if (lp.pad < 0 && en.gameInput) {
    c.move.y = (in.down(SDL_SCANCODE_W) ? 1.f : 0.f) - (in.down(SDL_SCANCODE_S) ? 1.f : 0.f);
    c.move.x = (in.down(SDL_SCANCODE_D) ? 1.f : 0.f) - (in.down(SDL_SCANCODE_A) ? 1.f : 0.f);
    c.look = in.mouseDelta * settings().value("mouseSensitivity", 0.12f) * 0.0174533f;
    c.jump = in.pressed(SDL_SCANCODE_SPACE);
    c.jet = in.down(SDL_SCANCODE_SPACE);
    c.sprint = in.down(SDL_SCANCODE_LSHIFT);
    c.use = in.mouseDown(SDL_BUTTON_LEFT);
    c.usePressed = in.mousePressed(SDL_BUTTON_LEFT);
    c.alt = in.mouseDown(SDL_BUTTON_RIGHT);
    c.altPressed = in.mousePressed(SDL_BUTTON_RIGHT);
    for (int i = 0; i < T_COUNT; i++)
      if (in.pressed(SDL_SCANCODE_1 + i)) c.toolDelta = 100 + i;
    if (in.pressed(SDL_SCANCODE_Q)) c.toolDelta = -1;
    if (in.pressed(SDL_SCANCODE_E)) c.toolDelta = 1;
    c.sizeDelta = in.wheel > 0 ? 1 : in.wheel < 0 ? -1 : 0;
    c.matDelta = in.pressed(SDL_SCANCODE_RIGHTBRACKET) ? 1 : in.pressed(SDL_SCANCODE_LEFTBRACKET) ? -1 : 0;
    c.crate = in.pressed(SDL_SCANCODE_G);
    c.physical = in.pressed(SDL_SCANCODE_P);
  }
  if (padIdx < 0 || padIdx >= (int)in.pads.size()) return c;
  Gamepad& p = in.pads[padIdx];
  auto orv = [](vec2 a, vec2 b) { return glm::length(b) > glm::length(a) ? b : a; };
  c.move = orv(c.move, vec2(p.axis[PAD_LX], -p.axis[PAD_LY]));
  c.look += vec2(p.axis[PAD_RX], p.axis[PAD_RY]) * (float)en.dt * 2.6f;
  c.jump |= p.pressed(PAD_A);
  c.jet |= p.btn[PAD_A];
  c.sprint |= p.btn[PAD_LS];
  c.use |= p.axis[PAD_RT] > 0.4f;
  c.usePressed |= p.axis[PAD_RT] > 0.4f && p.axisPrev[PAD_RT] <= 0.4f;   // once per pull, not every frame
  c.alt |= p.axis[PAD_LT] > 0.4f;
  c.altPressed |= p.axis[PAD_LT] > 0.4f && p.axisPrev[PAD_LT] <= 0.4f;
  if (int t = p.pressed(PAD_RB) ? 1 : p.pressed(PAD_LB) ? -1 : 0) c.toolDelta = t;
  if (int s = p.pressed(PAD_UP) ? 1 : p.pressed(PAD_DOWN) ? -1 : 0) c.sizeDelta = s;
  if (int m = p.pressed(PAD_RIGHT) ? 1 : p.pressed(PAD_LEFT) ? -1 : 0) c.matDelta = m;
  c.crate |= p.pressed(PAD_Y);
  c.physical |= p.pressed(PAD_X);
  return c;
}

void addInventory(json& props, const std::string& mat, double amount) {
  json& inv = props["inv"];
  if (!inv.is_object()) inv = json::object();
  inv[mat] = inv.value(mat, 0.0) + amount;
}

void playerStart(Scene& sc, Entity& e, Script& s) {
  Engine& en = engine();
  Character* ch = en.character(e.id);
  if (!ch) return;
  vec3 up = vec3(glm::normalize(e.pos));
  if (!s.props.contains("q")) setQ(s.props, rotationBetween(dvec3(0, 1, 0), dvec3(up)));
  if (!s.props.contains("tool")) s.props["tool"] = (int)T_DIG;
  if (s.props.contains("radius") && !s.props.contains("toolRadius")) s.props["toolRadius"] = s.props["radius"];   // (older saves)
  s.props.erase("radius");   // ("radius" is the body's: the engine character reads it)
  if (!s.props.contains("toolRadius")) s.props["toolRadius"] = 1.4;
  if (!s.props.contains("gridSize")) s.props["gridSize"] = 3;
  if (!s.props.contains("mat")) s.props["mat"] = std::max(1, materials().find("concrete"));
}

void playerUpdate(Scene& sc, Entity& e, Script& s, double dt) {
  Engine& en = engine();
  int local = s.props.value("local", 0);
  if (local >= (int)en.players.size()) return;
  LocalPlayer& lp = en.players[local];
  lp.entity = e.id;
  if (!s.props.contains("runSpeed")) s.props["runSpeed"] = 9.0;   // (this game's sprint)
  // walking, the jetpack, floating in zero-G, mag boots, swimming: the engine's character (and its network prediction)
  characterControl(sc, e, s, dt);
  Character* ch = en.character(e.id, false);
  Entity* planet = sc.get(e.parent);
  if (!ch || !planet || !e.enabled) return;
  WorldXf pxf = sc.world(planet);
  dvec3 up = dvec3(ch->up());
  Controls c = dt > 0 ? readControls(en, lp) : Controls{};
  if (ch->state().zeroG && (c.toolDelta == 1 || c.toolDelta == -1) && lp.pad < 0) c.toolDelta = 0;   // (Q/E roll while floating)
  dquat q = getQ(s.props);
  dvec3 fwd = q * dvec3(0, 0, -1);

  // tool selection and sizes
  int tool = s.props.value("tool", 0);
  if (c.toolDelta >= 100) tool = c.toolDelta - 100;
  else if (c.toolDelta) tool = (tool + c.toolDelta + T_COUNT) % T_COUNT;
  s.props["tool"] = tool;
  if (tool == T_BUILD) {
    int gs = std::clamp(s.props.value("gridSize", 3) + c.sizeDelta, 0, 5);
    s.props["gridSize"] = gs;
  } else {
    double r = std::clamp(s.props.value("toolRadius", 1.4) * (c.sizeDelta > 0 ? 1.15 : c.sizeDelta < 0 ? 1 / 1.15 : 1.0), 0.3, 6.0);
    s.props["toolRadius"] = r;
  }
  int mat = s.props.value("mat", 1);
  if (c.matDelta) mat = (mat - 1 + c.matDelta + materials().count() - 1) % (materials().count() - 1) + 1;
  s.props["mat"] = mat;

  // what are we looking at (within reach)
  dvec3 o = lp.cam.pos, d = lp.cam.forward(), hit, n;
  u32 hitId = 0;
  bool any = en.raycastWorld(o, d, 9.0, hit, n, hitId);
  Entity* he = sc.get(hitId);
  s.props["aim"] = any ? json{{"dist", glm::distance(o, hit)}, {"what", he ? he->name : ""}} : json(nullptr);
  double now = en.time;
  double last = s.props.value("lastUse", 0.0);
  bool tick = now - last > 0.07;
  Terrain* terr = he ? he->get<Terrain>() : nullptr;
  WorldXf hxf = he ? sc.world(he) : WorldXf{};
  double radius = s.props.value("toolRadius", 1.4);

  if ((tool == T_DIG || tool == T_FLATTEN || tool == T_PAINT) && terr && tick && (c.use || c.alt)) {
    dvec3 local = hxf.toLocal(hit);
    SdfEdit ed;
    ed.radius = (float)radius;
    ed.normal = vec3(glm::normalize(local));
    ed.center = local;
    ed.author = (u32)e.id;
    if (tool == T_DIG) {
      if (c.use) {
        ed.kind = EditKind::Dig;
        u8 m = terr->rt->gen().materialAt(local, nullptr);
        addInventory(s.props, materials()[m].name, 4.19 * radius * radius * radius * 0.08);
      } else {
        ed.kind = EditKind::Add;
        ed.material = MAT_SOIL;
        ed.center = local + dvec3(hxf.rot * (dvec3)n) * 0.0 + glm::normalize(local) * (radius * 0.3);
      }
    } else if (tool == T_FLATTEN && c.use) {
      if (c.usePressed || !s.props.contains("flat")) s.props["flat"] = {local.x, local.y, local.z};
      dvec3 fp(s.props["flat"][0].get<double>(), s.props["flat"][1].get<double>(), s.props["flat"][2].get<double>());
      dvec3 fnorm = glm::normalize(fp);
      ed.kind = EditKind::Flatten;
      ed.normal = vec3(fnorm);
      ed.center = local - fnorm * glm::dot(local - fp, fnorm);
      ed.strength = 0.6f;
    } else if (tool == T_PAINT && c.use) {
      ed.kind = EditKind::Paint;
      ed.material = (u8)mat;
    } else ed.radius = 0;
    if (ed.radius > 0) {
      terr->rt->edit(ed);
      s.props["lastUse"] = now;
      if (lp.pad >= 0 && lp.pad < (int)en.input.pads.size()) en.input.pads[lp.pad].rumble(0.15f, 0.3f, 60);
    }
  }
  if (!c.use) s.props.erase("flat");

  if (tool == T_BUILD && any && (c.usePressed || c.altPressed)) {
    if (Grid* g = he ? he->get<Grid>() : nullptr) {
      ivec3 cell, before;
      if (g->grid.raycast(vec3(hxf.toLocal(o)), vec3(glm::inverse(hxf.rot) * d), 9.0f, cell, before)) {
        if (c.altPressed) g->grid.set(cell, 0);
        else g->grid.set(before, (u8)mat);
      }
    } else if (terr && c.usePressed) {   // a new grid on the ground, square to the player
      dvec3 local = hxf.toLocal(hit);
      dvec3 gup = glm::normalize(local);
      Entity* ge = sc.create("Build", he->id);
      Grid* g = sc.add<Grid>(ge);
      g->voxelSize = kGridSizes[s.props.value("gridSize", 3)];
      g->grid.voxel = g->voxelSize;
      ge->pos = local - gup * (double)(g->voxelSize * 0.5f);
      dvec3 f = glm::inverse(hxf.rot) * (pxf.rot * fwd);
      f = glm::normalize(f - gup * glm::dot(f, gup));
      ge->rot = glm::quatLookAt(f, gup);
      g->grid.set({0, 0, 0}, (u8)mat);
    }
  }
  if (c.physical && he)
    if (Grid* g = he->get<Grid>()) {   // static <-> dynamic
      g->physicsMode = g->physicsMode == GridPhysics::Dynamic ? GridPhysics::Static : GridPhysics::Dynamic;
      if (g->body != NO_BODY) {
        physics().remove(g->body);
        g->body = NO_BODY;
      }
      KLOG("%s is now %s", he->name.c_str(), g->physicsMode == GridPhysics::Dynamic ? "dynamic" : "static");
    }
  if (tool == T_HANDS && c.usePressed) {
    RayHit rh;
    dvec3 lo = pxf.toLocal(o), ld = glm::inverse(pxf.rot) * d;
    if (physics().raycast(lo, vec3(ld), 6.0, rh) && rh.user) physics().addImpulse(rh.body, vec3(ld) * 400.0f);
  }
  if (c.crate) {
    Entity* ce = sc.create("Crate", planet->id);
    ce->pos = ch->position() + fwd * 1.8 + up * 1.0;
    ce->rot = q;
    RigidBody* rb = sc.add<RigidBody>(ce);
    rb->size = vec3(0.4f);
    rb->color = vec3(0.75f, 0.5f, 0.25f);
  }
}

void playerLate(Scene& sc, Entity& e, Script& s, double dt) { characterCamera(sc, e, s, dt); }   // camera, footsteps

void hud(LocalPlayer& lp, ivec4 r) {
  Engine& en = engine();
  Entity* e = en.scene.get(lp.entity);
  Script* s = e ? e->get<Script>() : nullptr;
  if (!s || pilotedBy(en.scene, e->id)) return;   // (flying: the ship's HUD)
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  ImVec2 c(r.x + r.z * 0.5f, r.y + r.w * 0.5f);
  ImU32 white = IM_COL32(235, 240, 255, 220), dim = IM_COL32(20, 24, 32, 150), accent = IM_COL32(90, 170, 255, 255);
  // crosshair
  bool aim = !s->props["aim"].is_null();
  ImU32 ch = aim ? accent : white;
  dl->AddCircle(c, 4, ch, 16, 2);
  dl->AddLine(ImVec2(c.x - 12, c.y), ImVec2(c.x - 7, c.y), ch, 2);
  dl->AddLine(ImVec2(c.x + 7, c.y), ImVec2(c.x + 12, c.y), ch, 2);
  // toolbar
  int tool = s->props.value("tool", 0);
  float w = 118, h = 40, x0 = c.x - (w * (float)T_COUNT + 6.0f * (float)(T_COUNT - 1)) * 0.5f, y0 = r.y + r.w - h - 26;
  for (int i = 0; i < T_COUNT; i++) {
    ImVec2 a(x0 + i * (w + 6), y0), b(a.x + w, a.y + h);
    dl->AddRectFilled(a, b, i == tool ? IM_COL32(40, 80, 140, 220) : dim, 6);
    if (i == tool) dl->AddRect(a, b, accent, 6, 0, 2);
    dl->AddText(ImVec2(a.x + 8, a.y + 4), white, strf("%d", i + 1).c_str());
    dl->AddText(ImVec2(a.x + 22, a.y + 12), white, kToolName[i]);
  }
  std::string info = kToolHint[tool];
  if (tool == T_BUILD) info += strf("   [voxel %s, %s]", kGridNames[s->props.value("gridSize", 3)], materials()[s->props.value("mat", 1)].name.c_str());
  else if (tool == T_PAINT) info += strf("   [%s]", materials()[s->props.value("mat", 1)].name.c_str());
  else info += strf("   [size %.1f m]", s->props.value("toolRadius", 1.4));
  ImVec2 ts = ImGui::CalcTextSize(info.c_str());
  dl->AddText(ImVec2(c.x - ts.x * 0.5f, y0 - 24), white, info.c_str());
  // jetpack fuel, mag boots, dampers
  Character* chr0 = en.character(e->id, false);
  float fuel = chr0 ? std::clamp(chr0->state().fuel / std::max(0.1f, chr0->params().suit.tank), 0.0f, 1.0f) : 1.0f;
  if (chr0 && (chr0->state().zeroG || s->props.value("mag", false) || !s->props.value("dampers", true))) {
    std::string suit = strf("%s%s%s", chr0->state().zeroG ? "ZERO-G  " : "", s->props.value("mag", false) ? (chr0->state().mag ? "MAG BOOTS (holding)  " : "MAG BOOTS  ") : "",
                            s->props.value("dampers", true) ? "" : "DAMPERS OFF");
    dl->AddText(ImVec2(r.x + 24, r.y + r.w - 76), accent, suit.c_str());
  }
  ImVec2 fa(r.x + 24, r.y + r.w - 40), fb(fa.x + 160, fa.y + 10);
  dl->AddRectFilled(fa, fb, dim, 4);
  dl->AddRectFilled(fa, ImVec2(fa.x + 160 * fuel, fb.y), IM_COL32(255, 170, 60, 230), 4);
  dl->AddText(ImVec2(fa.x, fa.y - 18), white, "JETPACK FUEL");
  // where am I
  Entity* planet = en.scene.get(e->parent);
  Character* chr = en.character(e->id, false);
  if (planet && chr && planet->get<Ship>()) {   // aboard a ship
    dl->AddText(ImVec2(r.x + 24, r.y + 18), white, strf("aboard %s", planet->name.c_str()).c_str());
  } else if (planet && chr) {
    Entity* be = en.scene.get(frames::bodyOf(en.scene, planet->id));
    Body* b = be ? be->get<Body>() : nullptr;
    double alt = glm::length(chr->position()) - (b ? b->radius : 0);
    std::string where = strf("%s   alt %.0f m   %.1f m/s%s", planet->name.c_str(), alt, glm::length(chr->velocity()), chr->onGround() ? "" : "   (air)");
    dl->AddText(ImVec2(r.x + 24, r.y + 18), white, where.c_str());
  }
  // collected
  float y = r.y + 18;
  if (s->props.contains("inv"))
    for (auto& [k, v] : s->props["inv"].items()) {
      std::string line = strf("%s  %.1f", k.c_str(), v.get<double>());
      ImVec2 sz = ImGui::CalcTextSize(line.c_str());
      dl->AddText(ImVec2(r.x + r.z - sz.x - 24, y), white, line.c_str());
      y += 18;
    }
}

}  // namespace

void registerGameSounds(Engine* en);   // sounds.cpp

KOSMOS_GAME_EXPORT int kosmos_game_api() { return KOSMOS_GAME_API; }

KOSMOS_GAME_EXPORT void kosmos_game_load(Engine* en, bool reload) {
  registerBehaviour({"Player", "A player: walks round planets, multitool, builder, hands; jetpack, zero-G, mag boots.", playerStart, nullptr, playerUpdate, nullptr, playerLate});
  registerCharacterMover("Player");   // predicted online like the engine's Character
  en->addHud(hud);
  registerGameSounds(en);
  registerCommand("player.info", "where the first player is and what it is doing", [](auto&) {
    Engine& en = engine();
    if (en.players.empty()) return json{{"error", "no players"}};
    Entity* e = en.scene.get(en.players[0].entity);
    Character* c = e ? en.character(e->id, false) : nullptr;
    if (!e || !c) return json{{"error", "not playing"}};
    dvec3 p = c->position();
    Script* s = e->get<Script>();
    return json{{"planet", en.scene.get(e->parent) ? en.scene.get(e->parent)->name : ""}, {"local", {p.x, p.y, p.z}}, {"r", glm::length(p)},
                {"onGround", c->onGround()}, {"speed", glm::length(c->velocity())}, {"props", s ? s->props : json()}};
  });
  registerCommand("player.tool", "player.tool <0-4>: pick a tool", [](auto& a) {
    Engine& en = engine();
    Entity* e = en.players.empty() ? nullptr : en.scene.get(en.players[0].entity);
    if (!e || a.size() < 2) return json{{"error", "player.tool <n> while playing"}};
    e->get<Script>()->props["tool"] = std::stoi(a[1]);
    return json("ok");
  });
  registerCommand("player.look", "player.look <yawDeg> <pitchDeg>: turn the first player", [](auto& a) {
    Engine& en = engine();
    Entity* e = en.players.empty() ? nullptr : en.scene.get(en.players[0].entity);
    if (!e || a.size() < 3) return json{{"error", "player.look <yaw> <pitch> while playing"}};
    Script* s = e->get<Script>();
    dquat q = getQ(s->props);
    dvec3 up = q * dvec3(0, 1, 0);
    setQ(s->props, glm::normalize(glm::angleAxis(glm::radians(std::stod(a[1])), up) * q));
    s->props["pitch"] = glm::radians(std::stod(a[2]));
    return json("ok");
  });
  KLOG("game module %s: Player behaviour, HUD, player.* commands", reload ? "reloaded" : "loaded");
}

KOSMOS_GAME_EXPORT void kosmos_game_unload(Engine*) {}
