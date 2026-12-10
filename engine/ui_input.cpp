// ui_input.cpp: input for the game UI. Runs as the engine's input hook (before the editor, the game and behaviours):
//  - toggle actions of UIDocument components (Escape / Start opens the pause menu), Back (Escape / pad B)
//  - keyboard, text and mouse to the keyboard player's screen UI while a menu captures input
//  - gamepads: D-pad / left stick walk the focus (RmlUi spatial navigation, `nav: auto`), A confirms, B goes back,
//    LB/RB send "prev"/"next" events (onnext="..."); each pad drives its own player's UI (split-screen)
//  - pointing at world-space panels: the crosshair (captured mouse) or the free cursor, clicks with the mouse or
//    the "interact" action
//  - consumption: what the UI used is taken out of the engine's Input (held keys and buttons stay hidden from the
//    game until released), so gameplay never reacts to a menu press. Pauses the game for pause="true" documents.
#include <SDL.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "text.h"   // (parity1)
#include "ui_internal.h"

namespace kosmos::uii {

static Rml::Input::KeyIdentifier keyOf(int sc) {
  using namespace Rml::Input;
  if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return KeyIdentifier(KI_A + (sc - SDL_SCANCODE_A));
  if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return KeyIdentifier(KI_1 + (sc - SDL_SCANCODE_1));
  if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return KeyIdentifier(KI_F1 + (sc - SDL_SCANCODE_F1));
  if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) return KeyIdentifier(KI_NUMPAD1 + (sc - SDL_SCANCODE_KP_1));
  switch (sc) {
    case SDL_SCANCODE_0: return KI_0;
    case SDL_SCANCODE_KP_0: return KI_NUMPAD0;
    case SDL_SCANCODE_RETURN: return KI_RETURN;
    case SDL_SCANCODE_KP_ENTER: return KI_NUMPADENTER;
    case SDL_SCANCODE_ESCAPE: return KI_ESCAPE;
    case SDL_SCANCODE_BACKSPACE: return KI_BACK;
    case SDL_SCANCODE_TAB: return KI_TAB;
    case SDL_SCANCODE_SPACE: return KI_SPACE;
    case SDL_SCANCODE_LEFT: return KI_LEFT;
    case SDL_SCANCODE_RIGHT: return KI_RIGHT;
    case SDL_SCANCODE_UP: return KI_UP;
    case SDL_SCANCODE_DOWN: return KI_DOWN;
    case SDL_SCANCODE_HOME: return KI_HOME;
    case SDL_SCANCODE_END: return KI_END;
    case SDL_SCANCODE_PAGEUP: return KI_PRIOR;
    case SDL_SCANCODE_PAGEDOWN: return KI_NEXT;
    case SDL_SCANCODE_INSERT: return KI_INSERT;
    case SDL_SCANCODE_DELETE: return KI_DELETE;
    case SDL_SCANCODE_LSHIFT: return KI_LSHIFT;
    case SDL_SCANCODE_RSHIFT: return KI_RSHIFT;
    case SDL_SCANCODE_LCTRL: return KI_LCONTROL;
    case SDL_SCANCODE_RCTRL: return KI_RCONTROL;
    case SDL_SCANCODE_LALT: return KI_LMENU;
    case SDL_SCANCODE_RALT: return KI_RMENU;
    case SDL_SCANCODE_MINUS: return KI_OEM_MINUS;
    case SDL_SCANCODE_EQUALS: return KI_OEM_PLUS;
    case SDL_SCANCODE_COMMA: return KI_OEM_COMMA;
    case SDL_SCANCODE_PERIOD: return KI_OEM_PERIOD;
    case SDL_SCANCODE_SLASH: return KI_OEM_2;
    case SDL_SCANCODE_SEMICOLON: return KI_OEM_1;
    case SDL_SCANCODE_APOSTROPHE: return KI_OEM_7;
    case SDL_SCANCODE_GRAVE: return KI_OEM_3;
    case SDL_SCANCODE_LEFTBRACKET: return KI_OEM_4;
    case SDL_SCANCODE_BACKSLASH: return KI_OEM_5;
    case SDL_SCANCODE_RIGHTBRACKET: return KI_OEM_6;
    default: return KI_UNKNOWN;
  }
}
static bool exemptKey(int sc) {   // never taken from the engine: function keys (F5 stop, F11 fullscreen...)
  return (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) || sc == SDL_SCANCODE_PRINTSCREEN;
}
static bool repeatKey(int sc) {
  return sc == SDL_SCANCODE_LEFT || sc == SDL_SCANCODE_RIGHT || sc == SDL_SCANCODE_UP || sc == SDL_SCANCODE_DOWN ||
         sc == SDL_SCANCODE_BACKSPACE || sc == SDL_SCANCODE_DELETE || sc == SDL_SCANCODE_TAB;
}

// ---- per-frame raw state (what the hardware / test injection says, before the UI took anything) ---------------------
struct Raw {
  bool key[512] = {}, keyPrev[512] = {}, keyLatch[512] = {};
  bool mouse[8] = {}, mousePrev[8] = {}, mouseLatch[8] = {};
};
static Raw g_raw;
struct RepeatState {
  bool held = false;
  double next = 0;
};
static std::map<std::pair<int, int>, RepeatState> g_repeat;   // (source: -1 keyboard, pad index; code)

static bool repeatFire(int src, int code, bool down, double now) {
  RepeatState& r = g_repeat[{src, code}];
  if (!down) {
    r.held = false;
    return false;
  }
  if (!r.held) {
    r.held = true;
    r.next = now + 0.38;
    return true;
  }
  if (now >= r.next) {
    r.next = now + 0.085;
    return true;
  }
  return false;
}

int kbmPlayer() {
  auto& pl = engine().players;
  for (int i = 0; i < (int)pl.size(); i++)
    if (pl[i].pad < 0) return i;
  return 0;
}

static int modifiers(const bool* k) {
  int m = 0;
  if (k[SDL_SCANCODE_LCTRL] || k[SDL_SCANCODE_RCTRL]) m |= Rml::Input::KM_CTRL;
  if (k[SDL_SCANCODE_LSHIFT] || k[SDL_SCANCODE_RSHIFT]) m |= Rml::Input::KM_SHIFT;
  if (k[SDL_SCANCODE_LALT] || k[SDL_SCANCODE_RALT]) m |= Rml::Input::KM_ALT;
  if (k[SDL_SCANCODE_LGUI] || k[SDL_SCANCODE_RGUI]) m |= Rml::Input::KM_META;
  return m;
}

// ---- navigation actions (pads, ui.nav) --------------------------------------------------------------------------------
void navAction(int player, const std::string& what) {
  Surface* s = playerSurface(player, false);
  if (!s || !s->ctx) return;
  Doc* top = topCapturing(s);
  if (!top) return;
  if (what == "back") {
    back(top);
    return;
  }
  Rml::Element* f = s->ctx->GetFocusElement();
  bool inTop = f && f != top->el && f->GetOwnerDocument() == top->el;
  if (!inTop) {   // nothing focused yet: the first press lands on the first control
    showDoc(top, true);
    if (what != "confirm") return;
    f = s->ctx->GetFocusElement();
  }
  using namespace Rml::Input;
  if (what == "confirm" && f && (f->GetTagName() == "textarea" || (f->GetTagName() == "input" && (f->GetAttribute<Rml::String>("type", "text") == "text" ||
                                                                                                 f->GetAttribute<Rml::String>("type", "text") == "password")))) {
    oskOpenRml(player);   // a pad types with the on-screen keyboard
    return;
  }
  KeyIdentifier k = what == "up" ? KI_UP : what == "down" ? KI_DOWN : what == "left" ? KI_LEFT : what == "right" ? KI_RIGHT : what == "confirm" ? KI_RETURN : KI_UNKNOWN;
  if (k != KI_UNKNOWN) {
    s->ctx->ProcessKeyDown(k, 0);
    s->ctx->ProcessKeyUp(k, 0);
  } else if ((what == "next" || what == "prev" || what == "reset") && f) f->DispatchEvent(what, Rml::Dictionary(), true, true);
}

static const char* NAV[][2] = {{"ui_up", "up"}, {"ui_down", "down"}, {"ui_left", "left"}, {"ui_right", "right"}, {"ui_confirm", "confirm"},
                               {"ui_back", "back"}, {"ui_next", "next"}, {"ui_prev", "prev"}, {"ui_reset", "reset"}};

// ---- the editor's play viewport: where it is on screen (from the editor's ImGui window) -------------------------------
static bool editorViewport(vec2& min, vec2& size, bool& hovered, bool& focused) {
  ImGuiWindow* w = ImGui::FindWindowByName("Viewport");
  if (!w || !w->WasActive) return false;
  min = vec2(w->InnerRect.Min.x, w->InnerRect.Min.y);
  size = vec2(w->InnerRect.GetWidth(), w->InnerRect.GetHeight());
  ImGuiContext& g = *ImGui::GetCurrentContext();
  hovered = g.HoveredWindow == w;
  focused = g.NavWindow && g.NavWindow->RootWindow == w->RootWindow;
  return size.x > 1 && size.y > 1;
}

// ---- world panels ------------------------------------------------------------------------------------------------------
static Surface* g_worldHover[8] = {};

static void pointWorld(int player, const Camera& cam, ivec2 viewSize, vec2 pixel, bool pressed, bool released, bool& used) {
  if (player < 0 || player >= 8) return;
  dvec3 o, d;
  Surface* hit = nullptr;
  vec2 px(0);
  if (worldRay(cam, viewSize, pixel, o, d)) {
    double dist = 0;
    hit = pickWorld(o, d, 1e9, px, dist);
    if (hit && dist > hit->interactDistance) hit = nullptr;
    if (hit) {   // something solid in front of the panel (not the panel's own entity or what holds it)
      dvec3 wh, wn;
      u32 ent = 0;
      if (engine().raycastWorld(o, d, dist, wh, wn, ent) && glm::distance(wh, o) < dist - 0.05) {
        Entity* pe = engine().scene.get(hit->entity);
        if (ent != hit->entity && !(pe && ent == pe->parent)) hit = nullptr;
      }
    }
  }
  Surface*& prev = g_worldHover[player];
  if (prev && prev != hit && prev->ctx) {
    if (prev->mouseDown) prev->ctx->ProcessMouseButtonUp(0, 0), prev->mouseDown = false;
    prev->ctx->ProcessMouseLeave();
    prev->hovered = false;
  }
  prev = hit;
  if (!hit || !hit->ctx) return;
  hit->hovered = true;
  hit->ctx->ProcessMouseMove((int)px.x, (int)px.y, 0);
  if (pressed) {
    hit->ctx->ProcessMouseButtonDown(0, 0);
    hit->mouseDown = true;
    used = true;
  }
  if (released && hit->mouseDown) {
    hit->ctx->ProcessMouseButtonUp(0, 0);
    hit->mouseDown = false;
    used = true;
  }
}

// ---- toggles (UIDocument.toggleAction) and Back ------------------------------------------------------------------------
static bool typing(Surface* s) {   // a text field has the keyboard: letters are text, not toggle keys
  Rml::Element* f = s && s->ctx ? s->ctx->GetFocusElement() : nullptr;
  if (!f) return false;
  if (f->GetTagName() == "textarea") return true;
  if (f->GetTagName() != "input") return false;
  std::string t = f->GetAttribute<Rml::String>("type", "text");
  return t == "text" || t == "password";
}

static bool handleToggles(int player, int pad, bool& backHandled) {
  Engine& en = engine();
  Surface* s = playerSurface(player, false);
  if (!s || (pad < 0 && ui::capturing(player) && typing(s))) return false;
  bool any = false;
  for (auto& [id, e] : en.scene.entities()) {
    UIDocument* c = e->get<UIDocument>();
    if (!c || c->worldSpace || c->toggleAction.empty() || !e->enabled) continue;
    if (c->player >= 0 && c->player != player) continue;
    if (!actions().pressed(c->toggleAction, en.input, pad)) continue;
    Doc* d = nullptr;
    for (auto& x : S().docs)
      if (x->entity == id && x->surf == s && !x->dead) d = x.get();
    if (!d || !d->el) continue;
    Doc* top = topCapturing(s);
    if (d->want) {
      if (top && top != d) continue;   // a menu above it: Back closes that one first
      setWanted(d, false);
    } else {
      if (top) continue;               // another menu is open: don't stack this one on it
      setWanted(d, true);
    }
    any = true;
    backHandled = true;
  }
  return any;
}

// ---- play starts / stops ----------------------------------------------------------------------------------------------
static void onPlayStopped() {
  Engine& en = engine();
  std::vector<Doc*> docs;   // every screen document goes (the next play starts from the scene's components again)
  for (auto& d : S().docs)
    if (d->surf && d->surf->kind == SurfaceKind::Player) docs.push_back(d.get());
  for (Doc* d : docs) closeDoc(d);
  S().everyPlayerDocs.clear();
  if (S().pausedByUi) en.paused = false;
  S().pausedByUi = false;
  S().releasedMouse = false;
  for (auto& w : g_worldHover) w = nullptr;
  memset(g_raw.keyLatch, 0, sizeof g_raw.keyLatch);
  memset(g_raw.mouseLatch, 0, sizeof g_raw.mouseLatch);
  S().padLatch.clear();
}

void inputHook() {
  if (!S().ready) return;
  CpuTimer timer;
  std::erase_if(S().docs, [](auto& d) { return d->dead; });   // documents closed last frame
  Engine& en = engine();
  Input& in = en.input;
  runPending();
  pollHotReload();
  bool playing = en.playing();
  if (S().wasPlaying && !playing) onPlayStopped();
  S().wasPlaying = playing;
  syncComponents();
  S().lastInputPad = in.lastWasPad;   // prompts follow the device used last (menus set it too, below)
  optionsFrame();                     // settings, wizard, calibration (ui_options.cpp)
  shellFrame();                       // the game shell, captions, notices (ui_shell.cpp)
  for (auto& d : S().docs)            // focus back where it was after a reload (ui::reload): after the controllers chose theirs
    if (d->restoreFrames > 0 && d->el && !d->dead) {
      d->restoreFrames--;
      Rml::Element* f = d->el->GetElementById(d->restoreFocus);
      if (!f || !f->IsVisible(true)) continue;
      if (d->visible && d->surf && d->surf->ctx && topCapturing(d->surf) == d.get()) {
        if (d->surf->ctx->GetFocusElement() != f) f->Focus(true), f->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest));
      } else d->savedFocus = f->GetObserverPtr();   // a menu under another: its focus when that one closes
    }
  playing = en.playing();             // (quit to title plays again)
  for (auto& s : S().surfaces)
    if (s->alive) updateBuiltinVars(s.get());
  if (!playing) return;

  // raw state: keys and buttons the UI took earlier stay "down" while the hardware still holds them
  const Uint8* sdlKeys = SDL_GetKeyboardState(nullptr);
  Uint32 sdlMouse = SDL_GetMouseState(nullptr, nullptr);
  memcpy(g_raw.keyPrev, g_raw.key, sizeof g_raw.key);
  memcpy(g_raw.mousePrev, g_raw.mouse, sizeof g_raw.mouse);
  for (int k = 0; k < 512; k++) {
    g_raw.key[k] = in.key[k] || (g_raw.keyLatch[k] && k < SDL_NUM_SCANCODES && sdlKeys[k]);
    if (!g_raw.key[k]) g_raw.keyLatch[k] = false;
  }
  for (int b = 1; b < 8; b++) {
    g_raw.mouse[b] = in.mouse[b] || (g_raw.mouseLatch[b] && (sdlMouse & SDL_BUTTON(b)));
    if (!g_raw.mouse[b]) g_raw.mouseLatch[b] = false;
  }
  if (S().padLatch.size() < in.pads.size()) S().padLatch.resize(in.pads.size());
  for (size_t i = 0; i < in.pads.size(); i++)
    for (int b = 0; b < PAD_BUTTONS; b++)
      if (S().padLatch[i][b] && !in.pads[i].btn[b]) S().padLatch[i][b] = false;
  // pads as the hardware has them (menu navigation repeats while a direction is held, latched or not)
  static Input padIn;
  static std::vector<std::array<bool, PAD_BUTTONS>> padPrev;
  padIn.frame = in.frame;
  padIn.pads = in.pads;
  padPrev.resize(in.pads.size());
  for (size_t i = 0; i < in.pads.size(); i++) {
    for (int b = 0; b < PAD_BUTTONS; b++) padIn.pads[i].prev[b] = padPrev[i][b];
    for (int b = 0; b < PAD_BUTTONS; b++) padPrev[i][b] = in.pads[i].btn[b];
  }
  // press-to-bind listens: it gets the raw input, nothing else does (ui_options.cpp)
  if (bindCaptureActive()) {
    bindCaptureFrame(g_raw.key, g_raw.keyPrev, g_raw.mouse, g_raw.mousePrev, in);
    for (int k = 0; k < 512; k++)
      if (g_raw.key[k]) g_raw.keyLatch[k] = true, in.key[k] = in.keyPrev[k] = false;
    for (int b = 1; b < 8; b++)
      if (g_raw.mouse[b]) g_raw.mouseLatch[b] = true, in.mouse[b] = in.mousePrev[b] = false;
    for (size_t i = 0; i < in.pads.size(); i++) {
      for (int b = 0; b < PAD_BUTTONS; b++)
        if (in.pads[i].btn[b]) S().padLatch[i][b] = true, in.pads[i].btn[b] = in.pads[i].prev[b] = false;
      for (float& a : in.pads[i].axis) a = 0;
    }
    in.text.clear();
    in.mouseDelta = vec2(0);
    in.wheel = 0;
    in.uiWantsKeyboard = in.uiWantsMouse = true;
    return;
  }
  // keys and buttons the UI already holds stay hidden from everything below too (a held key must not look pressed again)
  for (int k = 0; k < 512; k++)
    if (g_raw.keyLatch[k]) in.key[k] = in.keyPrev[k] = false;
  for (int b = 1; b < 8; b++)
    if (g_raw.mouseLatch[b]) in.mouse[b] = in.mousePrev[b] = false;
  for (size_t i = 0; i < in.pads.size(); i++)
    for (int b = 0; b < PAD_BUTTONS; b++)
      if (S().padLatch[i][b]) in.pads[i].btn[b] = in.pads[i].prev[b] = false;

  int nPlayers = std::max(1, (int)en.players.size());
  int kp = kbmPlayer();
  std::vector<bool> capBefore(nPlayers);
  for (int p = 0; p < nPlayers; p++) capBefore[p] = ui::capturing(p);
  double now = nowSeconds();

  // the keyboard player's routing: game mode always (unless ImGui types), the editor when its viewport has focus
  bool editor = en.mode == Mode::Editor;
  vec2 vpMin(0), vpSize(0);
  bool vpHover = false, vpFocus = false;
  bool haveVp = editor && editorViewport(vpMin, vpSize, vpHover, vpFocus);
  bool kbRoute = editor ? (haveVp && (vpFocus || in.relativeMouse())) : !ImGui::GetIO().WantTextInput;
  std::vector<bool> keyUsed(nPlayers, false), padUsed(nPlayers, false);
  bool mouseUsed = false;

  // 1. toggles and Back, per player (keyboard player: keys; others: their pad)
  for (int p = 0; p < nPlayers; p++) {
    int pad = p < (int)en.players.size() ? en.players[p].pad : -1;
    if (pad < 0 && !kbRoute) {   // the editor without the viewport focused: player 1's pad may still open the pause menu
      if (editor && !capBefore[p] && actions().pressed("menu", in, -1, false) && ui::openShell("pause", p)) padUsed[p] = true;
      continue;
    }
    bool backHandled = false;
    if (handleToggles(p, pad, backHandled)) (pad < 0 ? keyUsed : padUsed)[p] = true;
    bool used = false;
    Doc* top = capBefore[p] ? topCapturing(playerSurface(p, false)) : nullptr;
    if (oskIsOpen(p)) {   // the on-screen keyboard has this player's pad (B erases there); Escape closes it
      if (pad < 0 && in.pressed(SDL_SCANCODE_ESCAPE)) oskClose(p), used = true;
    } else if (!backHandled && capBefore[p] && actions().pressed("ui_back", in, pad)) {
      if (!optionsBack(p)) back(top);
      used = true;
    } else if (!backHandled && top && top->el && top->el->HasAttribute("onmenu") && actions().pressed("menu", in, pad)) {
      runActions(top->el->GetAttribute<Rml::String>("onmenu", ""), top->el, nullptr, top);   // Start closes the pause menu too
      used = true;
    } else if (!backHandled && !capBefore[p] && actions().pressed("menu", in, pad, !editor || pad >= 0 || (en.playing() && in.relativeMouse()))) {
      // the engine's pause menu: game mode Escape / Start; editor Play: pads, and Escape while the game has the mouse
      // (the menu frees the cursor; Resume or Escape again gives it back to the game)
      used = ui::openShell("pause", p) != 0;
    }
    if (used) (pad < 0 ? keyUsed : padUsed)[p] = true;
  }

  // 2. keyboard, text and mouse -> the keyboard player's screen UI
  Surface* ks = playerSurface(kp, false);
  if (ks && ks->ctx && kbRoute && ui::capturing(kp)) {
    int mods = modifiers(g_raw.key);
    for (int k = 0; k < 512; k++) {
      Rml::Input::KeyIdentifier ki = keyOf(k);
      if (ki == Rml::Input::KI_UNKNOWN || ki == Rml::Input::KI_ESCAPE) continue;   // Escape is Back (above)
      bool down = g_raw.key[k], was = g_raw.keyPrev[k];
      if (down && (!was || (repeatKey(k) && repeatFire(-1, k, true, now)))) {
        if (!was) repeatFire(-1, k, true, now);
        ks->ctx->ProcessKeyDown(ki, mods);
        S().lastInputPad = false;
      } else if (!down && was) {
        repeatFire(-1, k, false, now);
        ks->ctx->ProcessKeyUp(ki, mods);
      }
    }
    for (auto& ed : in.imeEdits) kosmos::text::imeEdit(ed.text, ed.start, ed.length);   // (parity1) IME compositions, before the typed text
    if (!in.text.empty()) ks->ctx->ProcessTextInput(in.text);
    keyUsed[kp] = true;
  }
  // the free cursor over the keyboard player's view
  if (ks && ks->ctx && !in.relativeMouse() && kp < (int)en.players.size()) {
    vec2 local(-1);
    bool inside = false;
    if (editor) {
      if (haveVp && vpHover) {
        local = (vec2(ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y) - vpMin) * ImGui::GetIO().DisplayFramebufferScale.x;
        inside = true;
      }
    } else {
      ivec2 ws = en.window.size();
      int ww = 1, wh = 1;
      SDL_GetWindowSize(en.window.sdl(), &ww, &wh);
      vec2 px = in.mousePos * vec2(ws.x / (float)std::max(1, ww), ws.y / (float)std::max(1, wh));
      ivec4 r = en.players[kp].rect;
      local = px - vec2((float)r.x, (float)(ws.y - (r.y + r.w)));
      inside = local.x >= 0 && local.y >= 0 && local.x < r.z && local.y < r.w;
    }
    if (inside) {
      int mods = modifiers(g_raw.key);
      static vec2 last(-1);
      if (local != last) ks->ctx->ProcessMouseMove((int)local.x, (int)local.y, mods);
      last = local;
      static const int map[4] = {0, 0, 2, 1};   // SDL left/middle/right -> RmlUi 0/2/1
      for (int b = 1; b <= 3; b++) {
        if (g_raw.mouse[b] && !g_raw.mousePrev[b]) ks->ctx->ProcessMouseButtonDown(map[b], mods);
        if (!g_raw.mouse[b] && g_raw.mousePrev[b]) ks->ctx->ProcessMouseButtonUp(map[b], mods);
      }
      if (in.wheel != 0) ks->ctx->ProcessMouseWheel(-in.wheel, mods);
      Rml::Element* h = ks->ctx->GetHoverElement();
      // over a (non click-through) element of a visible document: the click is the UI's
      if (ui::capturing(kp) || (h && h != ks->ctx->GetRootElement() && h->GetOwnerDocument() && h->GetOwnerDocument()->IsVisible())) mouseUsed = true;
      if (g_raw.mouse[1] && !g_raw.mousePrev[1]) S().lastInputPad = false;
    } else ks->ctx->ProcessMouseLeave();
  }

  // 3. gamepads: each drives its own player's UI; pads nobody has joined with drive the keyboard player's
  for (int i = 0; i < (int)in.pads.size(); i++) {
    int owner = -1;
    for (int p = 0; p < (int)en.players.size(); p++)
      if (en.players[p].pad == i) owner = p;
    int p = owner >= 0 ? owner : kp;
    if (!ui::capturing(p)) continue;
    if (oskIsOpen(p)) {   // the on-screen keyboard has this pad
      S().lastInputPad = true;
      oskPad(p, padIn.pads[i], in.dt);
      padUsed[p] = true;
      continue;
    }
    for (auto& n : NAV) {
      if (std::string(n[1]) == "back" && (owner >= 0 || kbRoute)) continue;   // handled with the toggles (above; player 1's pads too)
      float v = actions().value(n[0], padIn, i);
      bool rep = std::string(n[1]) == "up" || std::string(n[1]) == "down" || std::string(n[1]) == "left" || std::string(n[1]) == "right";
      bool fire = rep ? repeatFire(i, (int)(&n - NAV), v > 0.5f, now) : actions().pressed(n[0], padIn, i);
      if (fire) {
        S().lastInputPad = true;
        navAction(p, n[1]);
      }
    }
    padUsed[p] = true;
  }

  // 4. pointing at world-space panels (crosshair when the mouse is captured, else the cursor; pads: their centre)
  for (int p = 0; p < (int)en.players.size() && p < 8; p++) {
    LocalPlayer& lp = en.players[p];
    if (ui::capturing(p) || lp.view.size.x <= 0) {
      bool dummy = false;
      if (g_worldHover[p]) pointWorld(p, lp.cam, lp.view.size, vec2(-1e6f), false, false, dummy);
      continue;
    }
    bool pressed = false, released = false;
    vec2 pixel = vec2(lp.view.size) * 0.5f;
    if (lp.pad < 0) {
      if (!in.relativeMouse() && !(editor && !vpHover)) {   // the free cursor
        if (editor) pixel = (vec2(ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y) - vpMin) * ImGui::GetIO().DisplayFramebufferScale.x;
        else {
          ivec2 ws = en.window.size();
          int ww = 1, wh = 1;
          SDL_GetWindowSize(en.window.sdl(), &ww, &wh);
          pixel = in.mousePos * vec2(ws.x / (float)std::max(1, ww), ws.y / (float)std::max(1, wh)) - vec2((float)lp.rect.x, (float)(ws.y - (lp.rect.y + lp.rect.w)));
        }
      } else if (editor && !in.relativeMouse()) continue;
      pressed = (g_raw.mouse[SDL_BUTTON_LEFT] && !g_raw.mousePrev[SDL_BUTTON_LEFT]) || actions().pressed("interact", in, -1);
      released = (!g_raw.mouse[SDL_BUTTON_LEFT] && g_raw.mousePrev[SDL_BUTTON_LEFT]) || (actions().value("interact", in, -1) < 0.5f && g_worldHover[p] && g_worldHover[p]->mouseDown && !g_raw.mouse[SDL_BUTTON_LEFT]);
    } else {
      pressed = actions().pressed("interact", in, lp.pad);
      released = g_worldHover[p] && g_worldHover[p]->mouseDown && actions().value("interact", in, lp.pad) < 0.5f;
    }
    bool used = false;
    pointWorld(p, lp.cam, lp.view.size, pixel, pressed, released, used);
    if (used) {
      if (lp.pad < 0) mouseUsed = keyUsed[p] = true;
      else padUsed[p] = true;
    }
  }

  // 5. take what the UI used out of the engine's input
  for (int p = 0; p < nPlayers; p++) {
    bool cap = capBefore[p] || ui::capturing(p);
    int pad = p < (int)en.players.size() ? en.players[p].pad : -1;
    if (pad < 0 || p == kp) {
      if (cap || keyUsed[p]) {
        for (int k = 0; k < 512; k++) {
          if (exemptKey(k)) continue;
          if (cap ? g_raw.key[k] : (g_raw.key[k] && !g_raw.keyPrev[k])) g_raw.keyLatch[k] = true;
        }
      }
      if (cap) {
        in.text.clear();
        in.mouseDelta = vec2(0);
        in.wheel = 0;
        in.uiWantsKeyboard = in.uiWantsMouse = true;
        for (int b = 1; b < 8; b++)
          if (g_raw.mouse[b]) g_raw.mouseLatch[b] = true;
      }
      if (mouseUsed && !cap) {
        for (int b = 1; b < 8; b++)
          if (g_raw.mouse[b] && !g_raw.mousePrev[b]) g_raw.mouseLatch[b] = true;
        in.wheel = 0;
        in.uiWantsMouse = true;
      }
    }
    if (pad >= 0 && pad < (int)in.pads.size() && (cap || padUsed[p])) {
      for (int b = 0; b < PAD_BUTTONS; b++)
        if (in.pads[pad].btn[b] && (cap || !in.pads[pad].prev[b])) S().padLatch[pad][b] = true;
      if (cap)
        for (float& a : in.pads[pad].axis) a = 0;
    }
  }
  for (int i = 0; i < (int)in.pads.size(); i++) {   // unjoined pads that navigated the keyboard player's menu
    bool owned = false;
    for (auto& lp : en.players) owned |= lp.pad == i;
    if (!owned && (ui::capturing(kp) || capBefore[kp]))   // (Start stays for joining, except on player 1's own pad)
      for (int b = 0; b < PAD_BUTTONS; b++)
        if (in.pads[i].btn[b] && (b != PAD_START || i == in.sharedPad)) S().padLatch[i][b] = true;
  }
  for (int k = 0; k < 512; k++)
    if (g_raw.keyLatch[k]) in.key[k] = in.keyPrev[k] = false;
  for (int b = 1; b < 8; b++)
    if (g_raw.mouseLatch[b]) in.mouse[b] = in.mousePrev[b] = false;
  for (size_t i = 0; i < in.pads.size(); i++)
    for (int b = 0; b < PAD_BUTTONS; b++)
      if (S().padLatch[i][b]) in.pads[i].btn[b] = in.pads[i].prev[b] = false;

  // 6. pause and the mouse: menus pause (pause="true") and free the captured mouse; it comes back when they close
  bool anyPause = false, kbCap = ui::capturing(kp);
  for (auto& d : S().docs) anyPause |= d->visible && d->pause && d->surf && d->surf->kind == SurfaceKind::Player;
  if (anyPause && !S().pausedByUi) en.paused = true, S().pausedByUi = true;
  if (!anyPause && S().pausedByUi) en.paused = false, S().pausedByUi = false;
  if (kbCap && in.relativeMouse()) {
    in.setRelativeMouse(false);
    S().releasedMouse = true;
  }
  if (!kbCap && S().releasedMouse) {
    in.setRelativeMouse(true);
    S().releasedMouse = false;
  }

  // 7. two-way bindings: values the UI changed go back to the model and out as "var:<name>" events
  if (takeModelWrites()) {
    for (auto& s : S().surfaces) {
      if (!s->alive) continue;
      for (auto& [k, v] : s->vars) {
        auto it = s->seen.find(k);
        if (it != s->seen.end() && it->second == v) continue;
        s->seen[k] = v;
        if (k == "ui") continue;
        S().globals[k] = v;
        ui::Event e;
        e.action = "var:" + k;
        e.type = "var";
        e.value = v;
        e.player = s->kind == SurfaceKind::Player ? s->player : -1;
        ui::emit(e);
      }
    }
  }
}

}  // namespace kosmos::uii
