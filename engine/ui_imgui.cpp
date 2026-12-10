// ui_imgui.cpp: controllers for everything drawn with ImGui, and the on-screen keyboard.
//  - Pad navigation for ImGui menus and modals (the game-mode fallback pause menu, editor dialogs, the editor itself
//    while nothing plays). The pads reach ImGui from here only: DokuQuest's lesson (ui/theme.cpp feedNav) was that a
//    second feeder makes ImGui's input queue grow until menus "stop responding". While the game owns the pad (Play,
//    game mode without an ImGui menu) ImGui gets nothing, so a pad never walks editor panels behind the game.
//    When a menu or modal opens with the pad in hand, its first item is highlighted (DokuQuest padNavAfterScreens).
//  - The on-screen keyboard (DokuQuest ui/osk.cpp, the owner's own, redrawn in Kosmos's look): a pad types into the
//    focused text field of a player's RmlUi screen (A on a text box opens it) or into ImGui text boxes. D-pad/stick
//    move, A types, B erases, Y space, X shift (twice: caps), LT/RT change page (letters, symbols, accents), LB/RB move
//    the text cursor, Start done, Back closes. Keys typed on a real keyboard still work while it is up.
//  - ui::drawGlyph: button prompts for ImGui HUDs.
#include <SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_internal.h>

#include "ui_internal.h"

namespace kosmos {
namespace uii {

// ---- the keyboard's layout -------------------------------------------------------------------------------------------
static std::vector<std::string> splitUtf8(const std::string& s) {
  std::vector<std::string> out;
  for (size_t i = 0; i < s.size();) {
    unsigned char c = (unsigned char)s[i];
    size_t n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    out.push_back(s.substr(i, n));
    i += n;
  }
  return out;
}
static const char* kPages[3][4] = {{"1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm,.-"},
                                   {"!@#$%^&*()", "-_=+[]{}\\|", ";:\"<>/?~`'", "€£¥§°µ¿¡…·"},
                                   {"àáâäãåæçèé", "êëìíîïñòóô", "öõøùúûüýÿß", "ąćęłńśźżčš"}};
enum { K_SHIFT = 0, K_PAGE, K_SPACE, K_ERASE, K_DONE, K_SPECIALS };
static const char* kSpecial[K_SPECIALS] = {"Shift", "?123", "Space", "Erase", "Done"};

struct Osk {
  bool open = false;
  int target = 0;         // 1 an RmlUi text field of `player`, 2 an ImGui text box
  int player = 0;
  int page = 0, shift = 0;   // shift: 0 off, 1 the next key, 2 caps lock
  int row = 1, col = 0;      // rows 0-3 keys, 4 the special row
  ivec2 repDir{0};
  double repT = 0;
  int repBtn = -1;
  double repBtnT = 0;
  bool prev[PAD_BUTTONS] = {};
  vec2 prevStick{0};
};
static Osk g_osk[8];
static Osk g_imguiOsk;   // the ImGui one (one ImGui context)

static std::string keyAt(const Osk& k, int row, int col) {
  if (row >= 4) return "";
  auto keys = splitUtf8(kPages[k.page][row]);
  if (col >= (int)keys.size()) return "";
  std::string s = keys[col];
  if (k.shift && s.size() == 1 && std::isalpha((unsigned char)s[0])) s[0] = (char)std::toupper((unsigned char)s[0]);
  return s;
}
static int rowLen(int row) { return row >= 4 ? K_SPECIALS : 10; }

// ---- typing into the target -----------------------------------------------------------------------------------------
static Rml::Element* rmlField(int player) {
  Surface* s = surfaceOfPlayer(player);
  Rml::Element* f = s && s->ctx ? s->ctx->GetFocusElement() : nullptr;
  if (!f) return nullptr;
  if (f->GetTagName() == "textarea") return f;
  if (f->GetTagName() != "input") return nullptr;
  std::string t = f->GetAttribute<Rml::String>("type", "text");
  return t == "text" || t == "password" ? f : nullptr;
}
static void sendKey(Osk& k, int what) {   // what: Rml key identifier for RmlUi, mapped to ImGui keys
  if (k.target == 1) {
    Surface* s = surfaceOfPlayer(k.player);
    if (!s || !s->ctx) return;
    s->ctx->ProcessKeyDown((Rml::Input::KeyIdentifier)what, 0);
    s->ctx->ProcessKeyUp((Rml::Input::KeyIdentifier)what, 0);
  } else {
    ImGuiKey key = what == Rml::Input::KI_BACK ? ImGuiKey_Backspace : what == Rml::Input::KI_LEFT ? ImGuiKey_LeftArrow
                 : what == Rml::Input::KI_RIGHT ? ImGuiKey_RightArrow : ImGuiKey_Enter;
    ImGui::GetIO().AddKeyEvent(key, true);
    ImGui::GetIO().AddKeyEvent(key, false);
  }
}
static void sendText(Osk& k, const std::string& t) {
  if (k.target == 1) {
    Surface* s = surfaceOfPlayer(k.player);
    if (s && s->ctx) s->ctx->ProcessTextInput(t);
  } else ImGui::GetIO().AddInputCharactersUTF8(t.c_str());
}

static void press(Osk& k) {
  if (k.row < 4) {
    std::string s = keyAt(k, k.row, k.col);
    if (!s.empty()) sendText(k, s);
    if (k.shift == 1) k.shift = 0;
    return;
  }
  switch (k.col) {
    case K_SHIFT: k.shift = k.shift == 0 ? 1 : k.shift == 1 ? 2 : 0; break;
    case K_PAGE: k.page = (k.page + 1) % 3; break;
    case K_SPACE: sendText(k, " "); break;
    case K_ERASE: sendKey(k, Rml::Input::KI_BACK); break;
    case K_DONE:
      if (k.target == 2) sendKey(k, Rml::Input::KI_RETURN);
      k.open = false;
      break;
  }
}

// one frame of the pad: down = what is held now; edges from the keyboard's own memory (works on raw or latched input)
static void oskInput(Osk& k, const bool* down, vec2 stick, float lt, float rt, double dt) {
  auto edge = [&](int b) { return down[b] && !k.prev[b]; };
  double now = nowSeconds();
  ivec2 d(0);
  if (down[PAD_UP] || down[PAD_DOWN] || down[PAD_LEFT] || down[PAD_RIGHT]) d = ivec2((down[PAD_RIGHT] ? 1 : 0) - (down[PAD_LEFT] ? 1 : 0), (down[PAD_DOWN] ? 1 : 0) - (down[PAD_UP] ? 1 : 0));
  else if (std::max(std::abs(stick.x), std::abs(stick.y)) > 0.55f) {
    if (std::abs(stick.x) >= std::abs(stick.y)) d.x = stick.x > 0 ? 1 : -1;
    else d.y = stick.y > 0 ? 1 : -1;
  }
  if (d.x && d.y) d.y = 0;
  bool step = false;
  if (d != k.repDir) k.repDir = d, k.repT = now + 0.35, step = d != ivec2(0);
  else if (d != ivec2(0) && now >= k.repT) k.repT = now + 0.08, step = true;
  if (step) {
    int oldLen = rowLen(k.row);
    if (d.y) {
      k.row = (k.row + d.y + 5) % 5;
      int nl = rowLen(k.row);
      k.col = std::clamp((int)std::lround((k.col + 0.5f) * nl / (float)oldLen - 0.5f), 0, nl - 1);   // keep roughly the same column
    }
    if (d.x) k.col = (k.col + d.x + rowLen(k.row)) % rowLen(k.row);
  }
  if (edge(PAD_A)) press(k);
  // held erase / cursor keys repeat
  int rb = down[PAD_B] ? PAD_B : down[PAD_LB] ? PAD_LB : down[PAD_RB] ? PAD_RB : -1;
  bool fire = false;
  if (rb != k.repBtn) k.repBtn = rb, k.repBtnT = now + 0.4, fire = rb >= 0;
  else if (rb >= 0 && now >= k.repBtnT) k.repBtnT = now + 0.06, fire = true;
  if (fire) sendKey(k, rb == PAD_B ? Rml::Input::KI_BACK : rb == PAD_LB ? Rml::Input::KI_LEFT : Rml::Input::KI_RIGHT);
  if (edge(PAD_Y)) sendText(k, " ");
  if (edge(PAD_X)) k.shift = k.shift == 0 ? 1 : k.shift == 1 ? 2 : 0;
  static bool ltWas = false, rtWas = false;
  bool ltNow = lt > 0.5f, rtNow = rt > 0.5f;
  if ((ltNow && !ltWas) || (rtNow && !rtWas)) k.page = (k.page + (rtNow && !rtWas ? 1 : 2)) % 3;
  ltWas = ltNow, rtWas = rtNow;
  if (edge(PAD_START)) {
    if (k.target == 2) sendKey(k, Rml::Input::KI_RETURN);
    k.open = false;
  }
  if (edge(PAD_BACK)) k.open = false;
  for (int b = 0; b < PAD_BUTTONS; b++) k.prev[b] = down[b];
  (void)dt;
}

// ---- drawing (ImGui foreground, inside the player's part of the window) -------------------------------------------
static void drawOsk(const Osk& k, ImVec2 areaMin, ImVec2 areaMax, const std::string& preview) {
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  float W = areaMax.x - areaMin.x, H = areaMax.y - areaMin.y;
  float u = std::clamp(std::min(W / 1500.0f, H / 900.0f), 0.4f, 1.2f);
  float keyW = 64 * u, keyH = 50 * u, gap = 6 * u, pad = 16 * u;
  float panelW = keyW * 10 + gap * 9 + pad * 2, panelH = keyH * 5 + gap * 4 + pad * 2 + 52 * u + 26 * u;
  ImVec2 p0(areaMin.x + (W - panelW) * 0.5f, areaMax.y - panelH - 14 * u);
  ImVec2 p1(p0.x + panelW, p0.y + panelH);
  const ImU32 bg = IM_COL32(14, 22, 34, 240), line = IM_COL32(95, 212, 255, 110), keyBg = IM_COL32(26, 38, 54, 255), keyHi = IM_COL32(29, 74, 99, 255),
              accent = IM_COL32(95, 212, 255, 255), text = IM_COL32(230, 237, 245, 255), dim = IM_COL32(159, 176, 194, 255);
  dl->AddRectFilled(p0, p1, bg, 14 * u);
  dl->AddRect(p0, p1, line, 14 * u, 0, 1.5f * u);
  ImFont* f = engine().uiFont ? engine().uiFont : ImGui::GetFont();
  float fs = 26 * u;
  // the text being edited
  ImVec2 tp(p0.x + pad, p0.y + pad);
  dl->AddRectFilled(tp, ImVec2(p1.x - pad, tp.y + 40 * u), IM_COL32(11, 17, 25, 255), 6 * u);
  std::string shown = preview + "|";
  dl->AddText(f, fs, ImVec2(tp.x + 10 * u, tp.y + 7 * u), text, shown.c_str());
  float y = tp.y + 52 * u;
  for (int r = 0; r < 5; r++) {
    int n = rowLen(r);
    float rowW = r < 4 ? panelW - pad * 2 : panelW - pad * 2;
    float kw = r < 4 ? keyW : (rowW - gap * (n - 1)) / n;
    for (int c = 0; c < n; c++) {
      ImVec2 a(p0.x + pad + c * (kw + gap), y), b(a.x + kw, a.y + keyH);
      bool sel = k.row == r && k.col == c;
      bool on = r == 4 && ((c == K_SHIFT && k.shift) || (c == K_PAGE && k.page));
      dl->AddRectFilled(a, b, sel ? keyHi : keyBg, 8 * u);
      if (sel) dl->AddRect(a, b, accent, 8 * u, 0, 2.5f * u);
      else if (on) dl->AddRect(a, b, line, 8 * u, 0, 1.5f * u);
      std::string label = r < 4 ? keyAt(k, r, c) : c == K_PAGE ? (k.page == 0 ? "?123" : k.page == 1 ? "àéü" : "abc") : c == K_SHIFT && k.shift == 2 ? "CAPS" : kSpecial[c];
      ImVec2 ts = f->CalcTextSizeA(fs, FLT_MAX, 0, label.c_str());
      dl->AddText(f, fs, ImVec2((a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f), sel ? IM_COL32(255, 255, 255, 255) : text, label.c_str());
    }
    y += keyH + gap;
  }
  PadStyle st = engine().input.padStyle(k.target == 1 && k.player < (int)engine().players.size() ? engine().players[k.player].pad : -1);
  auto L = [&](int b) { return padButtonLabel(b, st); };
  std::string hint = L(PAD_A) + " type   " + L(PAD_B) + " erase   " + L(PAD_Y) + " space   " + L(PAD_X) + " shift   " + bindingLabel("axis:LT", st) + "/" +
                     bindingLabel("axis:RT", st) + " page   " + L(PAD_LB) + "/" + L(PAD_RB) + " move   " + L(PAD_START) + " done";
  ImVec2 hs = f->CalcTextSizeA(17 * u, FLT_MAX, 0, hint.c_str());
  dl->AddText(f, 17 * u, ImVec2((p0.x + p1.x - hs.x) * 0.5f, p1.y - 26 * u), dim, hint.c_str());
}

static bool playerArea(int player, ImVec2& mn, ImVec2& mx) {   // where a player's view is, in ImGui coordinates
  Engine& en = engine();
  if (en.mode == Mode::Editor) {
    ImGuiWindow* w = ImGui::FindWindowByName("Viewport");
    if (!w || !w->WasActive) return false;
    mn = w->InnerRect.Min, mx = w->InnerRect.Max;
    return true;
  }
  if (player < 0 || player >= (int)en.players.size()) return false;
  ivec2 ws = en.window.size();
  float sx = ImGui::GetIO().DisplaySize.x / std::max(1, ws.x), sy = ImGui::GetIO().DisplaySize.y / std::max(1, ws.y);
  ivec4 r = en.players[player].rect;
  mn = ImVec2(r.x * sx, (ws.y - r.y - r.w) * sy);
  mx = ImVec2(mn.x + r.z * sx, mn.y + r.w * sy);
  return true;
}

// ---- the RmlUi side (ui_input.cpp calls these) -------------------------------------------------------------------
bool oskIsOpen(int player) { return player >= 0 && player < 8 && g_osk[player].open; }
void oskOpenRml(int player) {
  if (player < 0 || player >= 8 || !rmlField(player)) return;
  Osk& k = g_osk[player];
  bool was = k.open;
  k = Osk();
  k.open = true;
  k.target = 1;
  k.player = player;
  for (bool& b : k.prev) b = true;   // the press that opened it is not a key press
  sendKey(k, Rml::Input::KI_END);    // type after what is there
  if (!was) KLOG("ui: on-screen keyboard for player %d", player + 1);
}
void oskClose(int player) {
  if (player >= 0 && player < 8) g_osk[player].open = false;
}
void oskPad(int player, const Gamepad& pad, double dt) {
  if (!oskIsOpen(player)) return;
  Osk& k = g_osk[player];
  if (!rmlField(player)) {   // the field lost focus (its screen closed)
    k.open = false;
    return;
  }
  oskInput(k, pad.btn, pad.stick(0), pad.axis[PAD_LT], pad.axis[PAD_RT], dt);
}

// ---- ImGui pads ------------------------------------------------------------------------------------------------------
static bool g_fed = false;
static bool g_wanted = false;

static bool modalOpen() {
  ImGuiContext* g = ImGui::GetCurrentContext();
  return g && ImGui::GetTopMostPopupModal() != nullptr;
}

}  // namespace uii

namespace ui {
using namespace uii;

bool imguiPadWanted() { return g_wanted; }

void imguiPadInput(bool gameMenu) {
  static bool manual = false;
  if (!manual) {   // the backend stops reading pads: they come from here (one feeder)
    ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, nullptr, 0);
    manual = true;
  }
  Engine& en = engine();
  ImGuiIO& io = ImGui::GetIO();
  Input& in = en.input;
  // gather every connected pad (ImGui menus are shared: any pad may drive them)
  bool down[PAD_BUTTONS] = {};
  vec2 l(0);
  float lt = 0, rt = 0;
  bool any = false;
  for (auto& p : in.pads) {
    if (!p.connected()) continue;
    any = true;
    for (int b = 0; b < PAD_BUTTONS; b++) down[b] |= p.btn[b];
    if (glm::length(p.stick(0)) > glm::length(l)) l = p.stick(0);
    lt = std::max(lt, p.axis[PAD_LT]), rt = std::max(rt, p.axis[PAD_RT]);
  }
  // the ImGui on-screen keyboard: an ImGui text box is being edited and the pad was the last thing used
  Osk& k = g_imguiOsk;
  bool editing = io.WantTextInput;
  bool menus = (en.mode == Mode::Editor && !en.playing()) || gameMenu || modalOpen();
  if (k.open && !editing) k.open = false;
  if (!k.open && editing && menus && in.lastWasPad && down[PAD_A] && any) {
    k = Osk();
    k.open = true;
    k.target = 2;
    for (bool& b : k.prev) b = true;
  }
  g_wanted = menus && any && !k.open && !in.setupActive;
  if (k.open) oskInput(k, down, l, lt, rt, in.dt);
  if (!g_wanted) {
    if (g_fed) {   // let go of everything once, so nothing stays held in ImGui
      static const ImGuiKey all[] = {ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight, ImGuiKey_GamepadFaceLeft, ImGuiKey_GamepadFaceUp, ImGuiKey_GamepadL1,
                                     ImGuiKey_GamepadR1, ImGuiKey_GamepadL2, ImGuiKey_GamepadR2, ImGuiKey_GamepadBack, ImGuiKey_GamepadStart, ImGuiKey_GamepadL3,
                                     ImGuiKey_GamepadR3, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight};
      for (ImGuiKey key : all) io.AddKeyEvent(key, false);
      for (ImGuiKey key : {ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight, ImGuiKey_GamepadLStickUp, ImGuiKey_GamepadLStickDown}) io.AddKeyAnalogEvent(key, false, 0);
      g_fed = false;
    }
    io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    return;
  }
  g_fed = true;
  io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
  static const ImGuiKey MAP[15] = {ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight, ImGuiKey_GamepadFaceLeft, ImGuiKey_GamepadFaceUp, ImGuiKey_GamepadBack,
                                   ImGuiKey_None, ImGuiKey_GamepadStart, ImGuiKey_GamepadL3, ImGuiKey_GamepadR3, ImGuiKey_GamepadL1, ImGuiKey_GamepadR1,
                                   ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight};
  for (int b = 0; b < 15; b++)
    if (MAP[b] != ImGuiKey_None) io.AddKeyEvent(MAP[b], down[b]);
  io.AddKeyAnalogEvent(ImGuiKey_GamepadL2, lt > 0.5f, lt);
  io.AddKeyAnalogEvent(ImGuiKey_GamepadR2, rt > 0.5f, rt);
  auto ana = [&](ImGuiKey key, float v) { io.AddKeyAnalogEvent(key, v > 0.35f, std::max(0.f, v)); };
  ana(ImGuiKey_GamepadLStickLeft, -l.x);
  ana(ImGuiKey_GamepadLStickRight, l.x);
  ana(ImGuiKey_GamepadLStickUp, -l.y);
  ana(ImGuiKey_GamepadLStickDown, l.y);
  // the highlight's repeat while a direction is held: the first step at once, the next after 0.35 s, then ten a second
  // quickening to twenty (ImGui moves at 0.72 x the delay and 0.8 x the rate it is given); keyboards keep ImGui's own
  static float held = 0;
  bool dir = down[PAD_UP] || down[PAD_DOWN] || down[PAD_LEFT] || down[PAD_RIGHT] || std::max(std::abs(l.x), std::abs(l.y)) > 0.35f;
  held = dir ? held + (float)in.dt : 0;
  if (in.lastWasPad) {
    io.KeyRepeatDelay = 0.35f / 0.72f;
    io.KeyRepeatRate = (held < 1.2f ? 0.1f : held < 2.4f ? 0.07f : 0.05f) / 0.8f;
  } else io.KeyRepeatDelay = 0.275f, io.KeyRepeatRate = 0.05f;
}

void imguiOverlay() {
  Engine& en = engine();
  ImGuiContext* c = ImGui::GetCurrentContext();
  if (!c) return;
  ImGuiContext& g = *c;
  // a menu or modal opened with the pad in hand: highlight its first item (DokuQuest's padNavAfterScreens)
  if (g_wanted && en.input.lastWasPad && g.ActiveId == 0) {
    if (g.NavId != 0 && !g.NavCursorVisible && g.NavWindow && !(g.NavWindow->Flags & ImGuiWindowFlags_NoFocusOnAppearing)) ImGui::SetNavCursorVisible(true);
    if (g.NavId == 0 && !g.NavMoveSubmitted && !g.NavInitRequest)
      for (int i = g.Windows.Size - 1; i >= 0; i--) {
        ImGuiWindow* w = g.Windows[i];
        if (!w->Active || w->Hidden || (w->Flags & (ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoNavInputs | ImGuiWindowFlags_NoInputs)))
          continue;
        if (!w->DC.NavLayersActiveMask || (w->Flags & ImGuiWindowFlags_NoFocusOnAppearing)) continue;
        ImGui::FocusWindow(w);
        ImGui::NavInitWindow(w, true);
        ImGui::SetNavCursorVisible(true);
        break;
      }
  }
  // on-screen keyboards
  for (int p = 0; p < 8; p++) {
    Osk& k = g_osk[p];
    if (!k.open) continue;
    ImVec2 mn, mx;
    Rml::Element* f = rmlField(p);
    if (!f || !playerArea(p, mn, mx)) continue;
    std::string text;
    if (auto* fc = dynamic_cast<Rml::ElementFormControl*>(f)) text = fc->GetValue();
    drawOsk(k, mn, mx, text);
  }
  if (g_imguiOsk.open) {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    std::string text;
    if (ImGuiInputTextState* st = ImGui::GetInputTextState(g.ActiveId); st && st->TextA.Data) text = std::string(st->TextA.Data, (size_t)std::max(0, st->TextLen));
    drawOsk(g_imguiOsk, vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y), text);
  }
}

float drawGlyph(ImDrawList* dl, float x, float y, float h, const std::string& action, int player) {
  std::string t = glyphText(action, player);
  Engine& en = engine();
  bool pad = player < (int)en.players.size() && en.players[player].pad >= 0 ? true : en.input.lastWasPad;
  ImFont* f = en.uiFont ? en.uiFont : ImGui::GetFont();
  float fs = h * 0.62f;
  ImVec2 ts = f->CalcTextSizeA(fs, FLT_MAX, 0, t.c_str());
  float w = std::max(h, ts.x + h * 0.6f);
  ImU32 bg = IM_COL32(45, 61, 82, 235), fg = IM_COL32(255, 255, 255, 255);
  int b = -1;
  for (auto& s : actions().bound(action))
    if (s.rfind("pad:", 0) == 0) b = padButtonByName(s.substr(4));
  if (pad && b >= PAD_A && b <= PAD_Y) {   // face buttons: round, coloured by the pad's make
    PadStyle st = en.input.padStyle(player < (int)en.players.size() ? en.players[player].pad : -1);
    static const ImU32 xbox[] = {IM_COL32(61, 168, 80, 255), IM_COL32(214, 60, 60, 255), IM_COL32(52, 120, 214, 255), IM_COL32(230, 180, 40, 255)};
    static const ImU32 ps[] = {IM_COL32(124, 178, 232, 255), IM_COL32(255, 107, 107, 255), IM_COL32(228, 138, 216, 255), IM_COL32(61, 220, 151, 255)};
    bg = st == PadStyle::Xbox ? xbox[b] : st == PadStyle::PlayStation ? IM_COL32(30, 36, 46, 255) : IM_COL32(60, 64, 72, 255);
    if (st == PadStyle::PlayStation) fg = ps[b];
    w = h;
    ImVec2 c(x + h * 0.5f, y + h * 0.5f);
    dl->AddCircleFilled(c, h * 0.5f, bg);
    if (st == PadStyle::PlayStation) {   // the shapes, not words
      float r = h * 0.24f, th = std::max(1.5f, h * 0.09f);
      if (b == PAD_A) dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), fg, th), dl->AddLine(ImVec2(c.x - r, c.y + r), ImVec2(c.x + r, c.y - r), fg, th);
      else if (b == PAD_B) dl->AddCircle(c, r, fg, 0, th);
      else if (b == PAD_X) dl->AddRect(ImVec2(c.x - r * 0.9f, c.y - r * 0.9f), ImVec2(c.x + r * 0.9f, c.y + r * 0.9f), fg, 0, 0, th);
      else dl->AddTriangle(ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y + r * 0.75f), ImVec2(c.x - r, c.y + r * 0.75f), fg, th);
      return w;
    }
  } else dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), bg, h * 0.22f);
  dl->AddText(f, fs, ImVec2(x + (w - ts.x) * 0.5f, y + (h - ts.y) * 0.5f), fg, t.c_str());
  return w;
}

}  // namespace ui
}  // namespace kosmos
