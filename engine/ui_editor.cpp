// ui_editor.cpp: the game UI's editor side: the UIDocument component type, the ui.* console/live-API commands, and
// the "UI" panel (open documents per player and world panel with their errors, a live preview you can click,
// language, scale, the RmlUi visual debugger, the data model).
#include <RmlUi/Debugger.h>
#include <SDL.h>
#include <imgui.h>
#include <imgui_stdlib.h>

#include "ui_internal.h"

namespace kosmos {

void UIDocument::onRemove(Scene&) {}   // its documents / world panel go with the next sync (ui.cpp)

namespace uii {

static json fail(const std::string& m) { return json{{"error", m}}; }

static Doc* topVisible(Surface* s) {
  Doc* best = nullptr;
  for (auto& d : S().docs)
    if (d->surf == s && d->visible && d->el && (!best || d->raised > best->raised)) best = d.get();
  return best;
}

static json focusInfo(Surface* s) {
  if (!s || !s->ctx) return nullptr;
  Rml::Element* f = s->ctx->GetFocusElement();
  if (!f) return nullptr;
  Doc* d = docOf(f);
  return json{{"id", f->GetId()}, {"tag", f->GetTagName()}, {"text", f->GetInnerRML().substr(0, 80)}, {"doc", d ? d->path : ""}};
}

static json listJson() {
  json surfaces = json::array();
  for (auto& s : S().surfaces) {
    if (!s->alive) continue;
    json docs = json::array();
    for (auto& d : S().docs)
      if (d->surf == s.get() && !d->dead)
        docs.push_back({{"id", d->id}, {"path", d->path}, {"visible", d->visible}, {"loaded", d->el != nullptr}, {"capture", d->capture},
                        {"pause", d->pause}, {"entity", d->entity}, {"error", d->error}});
    surfaces.push_back({{"name", s->name}, {"kind", s->kind == SurfaceKind::Player ? "player" : s->kind == SurfaceKind::World ? "world" : "preview"},
                        {"size", {s->size.x, s->size.y}}, {"dp", s->dp}, {"capturing", surfaceCaptures(s.get())}, {"focus", focusInfo(s.get())}, {"docs", docs}});
  }
  return json{{"surfaces", surfaces}, {"language", S().lang}, {"languages", ui::languages()}, {"available", listDocuments()}, {"ready", S().ready},
              {"cpuMs", S().cpuMs}, {"handlers", (int)S().handlers.size()}};
}

static void registerCommands() {
  registerCommand("ui.open", "ui.open <doc.rml> [player|-1]: open a game UI document (project-relative, e.g. ui/pause.rml)", [](auto& a) {
    if (a.size() < 2) return fail("ui.open <doc> [player]");
    int h = ui::open(a[1], a.size() > 2 ? std::stoi(a[2]) : 0);
    return h ? json{{"opened", a[1]}, {"handle", h}, {"_deferFrames", 2}} : fail("could not open " + a[1] + " (see ui.list / the log)");
  });
  registerCommand("ui.close", "ui.close [doc|*] [player]: close a game UI document (default: all opened by code)", [](auto& a) {
    ui::close(a.size() > 1 ? a[1] : "*", a.size() > 2 ? std::stoi(a[2]) : -1);
    return json{{"closed", a.size() > 1 ? a[1] : "*"}, {"_deferFrames", 1}};
  });
  registerCommand("ui.toggle", "ui.toggle <doc> [player]: open or close a document", [](auto& a) {
    if (a.size() < 2) return fail("ui.toggle <doc> [player]");
    ui::toggle(a[1], a.size() > 2 ? std::stoi(a[2]) : 0);
    return json{{"open", ui::isOpen(a[1], a.size() > 2 ? std::stoi(a[2]) : 0)}, {"_deferFrames", 1}};
  });
  registerCommand("ui.reload", "reload every game UI document (saving .rml/.rcss/images/lang files does it by itself)", [](auto&) {
    ui::reload();
    return json("reloaded");
  });
  registerCommand("ui.list", "game UI surfaces (players, world panels), their documents, focus and load errors", [](auto&) { return listJson(); });
  registerCommand("ui.lang", "ui.lang [code]: the UI language (data/lang/<code>.json + the project's), or list them", [](auto& a) {
    if (a.size() > 1) ui::setLanguage(a[1]);
    return json{{"language", ui::language()}, {"languages", ui::languages()}, {"example", ui::tr("ui.resume")}};
  });
  registerCommand("ui.set", "ui.set <path> <json> [player]: set a data-model value (ui.set hud.health 40)", [](auto& a) {
    if (a.size() < 3) return fail("ui.set <path> <json> [player]");
    json v = json::parse(a[2], nullptr, false);
    ui::setVar(a[1], v.is_discarded() ? json(a[2]) : v, a.size() > 3 ? std::stoi(a[3]) : -1);
    return json{{a[1], ui::getVar(a[1], a.size() > 3 ? std::max(0, std::stoi(a[3])) : 0)}, {"_deferFrames", 1}};
  });
  registerCommand("ui.get", "ui.get <path> [player]: a data-model value", [](auto& a) {
    if (a.size() < 2) return fail("ui.get <path> [player]");
    return ui::getVar(a[1], a.size() > 2 ? std::stoi(a[2]) : 0);
  });
  registerCommand("ui.nav", "ui.nav up|down|left|right|confirm|back|next|prev [player]: gamepad-style menu navigation (tests)", [](auto& a) {
    if (a.size() < 2) return fail("ui.nav <direction|confirm|back|next|prev> [player]");
    int p = a.size() > 2 ? std::stoi(a[2]) : 0;
    S().lastInputPad = true;
    navAction(p, a[1]);
    return json{{"focus", focusInfo(playerSurface(p, false))}, {"capturing", ui::capturing(p)}, {"_deferFrames", 1}};
  });
  registerCommand("ui.type", "ui.type <text> [player]: type text into the focused field of a player's UI (tests)", [](auto& a) {
    if (a.size() < 2) return fail("ui.type <text> [player]");
    Surface* s = playerSurface(a.size() > 2 ? std::stoi(a[2]) : 0, false);
    if (!s || !s->ctx) return fail("no UI for that player");
    s->ctx->ProcessTextInput(a[1]);
    return json{{"typed", a[1]}, {"focus", focusInfo(s)}, {"_deferFrames", 2}};
  });
  registerCommand("ui.preview", "ui.preview <doc>: show a document in the editor's UI panel (live, clickable)", [](auto& a) {
    if (a.size() < 2) return fail("ui.preview <doc>");
    S().previewPath = a[1];
    S().focusPanel = true;
    return json{{"preview", a[1]}, {"_deferFrames", 3}};
  });
  registerCommand("ui.focus", "ui.focus [player]: the focused element of a player's UI", [](auto& a) {
    int p = a.size() > 1 ? std::stoi(a[1]) : 0;
    return json{{"focus", focusInfo(playerSurface(p, false))}, {"capturing", ui::capturing(p)}};
  });
  registerCommand("ui.click", "ui.click <element id> [player]: click an element of a player's visible documents", [](auto& a) {
    if (a.size() < 2) return fail("ui.click <id> [player]");
    Surface* s = playerSurface(a.size() > 2 ? std::stoi(a[2]) : 0, false);
    if (!s) return fail("no UI for that player");
    std::vector<Doc*> docs;
    for (auto& d : S().docs)
      if (d->surf == s && d->visible && d->el) docs.push_back(d.get());
    std::sort(docs.begin(), docs.end(), [](Doc* x, Doc* y) { return x->raised > y->raised; });
    for (Doc* d : docs)
      if (Rml::Element* e = d->el->GetElementById(a[1])) {
        std::string path = d->path;   // the click may close the document
        e->Click();
        return json{{"clicked", a[1]}, {"doc", path}, {"_deferFrames", 2}};
      }
    return fail("no element '" + a[1] + "' in a visible document");
  });
  registerCommand("ui.emit", "ui.emit <action> [args...]: run a UI action as if a document sent it (close, open <doc>, quit...)", [](auto& a) {
    if (a.size() < 2) return fail("ui.emit <action> [args]");
    ui::Event e;
    e.action = a[1];
    e.args.assign(a.begin() + 2, a.end());
    e.type = "command";
    if (Surface* s = playerSurface(0, false))
      if (Doc* d = topVisible(s)) e.doc = d->path;
    ui::emit(e);
    return json{{"emitted", a[1]}, {"_deferFrames", 1}};
  });
  registerCommand("ui.scale", "ui.scale [factor] [screen|dpi]: game UI scale (1 = laid out for 1080 lines)", [](auto& a) {
    if (a.size() > 1) settings()["gameUiScale"] = std::clamp((float)atof(a[1].c_str()), 0.25f, 4.0f);
    if (a.size() > 2) settings()["uiScaleMode"] = a[2] == "dpi" ? "dpi" : "screen";
    return json{{"scale", settings().value("gameUiScale", 1.0f)}, {"mode", settings().value("uiScaleMode", std::string("screen"))}};
  });
  registerCommand("ui.debug", "ui.debug [player]: toggle RmlUi's visual debugger (element tree, styles, events) on a player's UI", [](auto& a) {
    Surface* s = playerSurface(a.size() > 1 ? std::stoi(a[1]) : 0, true);
    if (!s) return fail("no UI");
    S().debugger = !S().debugger;
    showDebugger(s->ctx, S().debugger);
    return json{{"debugger", S().debugger}};
  });
}

// ---- virtual gamepads for tests and agents (SDL virtual joysticks): menus, pad navigation, split-screen joins --------
struct VPad {
  SDL_Joystick* js = nullptr;
  struct Hold { bool axis; int idx; int frames; };
  std::vector<Hold> holds;
};
static std::vector<VPad> g_vpads;

static void registerVirtualPads() {
  registerCommand("input.vpad", "input.vpad add | <n> <A|B|X|Y|Back|Start|LS|RS|LB|RB|Up|Down|Left|Right> [frames] | <n> axis <LX|LY|RX|RY|LT|RT> <-1..1> [frames] | "
                                "remove <n>: a virtual gamepad for tests (Start on it joins a split-screen player)", [](auto& a) {
    if (a.size() < 2) return json{{"pads", (int)g_vpads.size()}};
    if (a[1] == "add") {
      SDL_VirtualJoystickDesc d;
      SDL_zero(d);
      d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
      d.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
      d.naxes = SDL_CONTROLLER_AXIS_MAX;
      d.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
      d.name = "Kosmos virtual pad";
      int dev = SDL_JoystickAttachVirtualEx(&d);
      SDL_Joystick* js = dev >= 0 ? SDL_JoystickOpen(dev) : nullptr;
      if (!js) return fail(std::string("virtual pad: ") + SDL_GetError());
      g_vpads.push_back({js, {}});
      return json{{"added", (int)g_vpads.size() - 1}, {"_deferFrames", 3}};
    }
    if (a[1] == "remove" && a.size() > 2) {
      int n = std::stoi(a[2]);
      if (n < 0 || n >= (int)g_vpads.size() || !g_vpads[n].js) return fail("no such virtual pad");
      SDL_JoystickID id = SDL_JoystickInstanceID(g_vpads[n].js);
      SDL_JoystickClose(g_vpads[n].js);
      g_vpads[n].js = nullptr;
      for (int i = 0; i < SDL_NumJoysticks(); i++)
        if (SDL_JoystickGetDeviceInstanceID(i) == id) SDL_JoystickDetachVirtual(i);
      return json{{"removed", n}, {"_deferFrames", 2}};
    }
    int n = std::stoi(a[1]);
    if (n < 0 || n >= (int)g_vpads.size() || !g_vpads[n].js || a.size() < 3) return fail("input.vpad <n> <button> [frames] (input.vpad add first)");
    VPad& p = g_vpads[n];
    if (a[2] == "axis") {
      static const char* axes[] = {"LX", "LY", "RX", "RY", "LT", "RT"};
      int ax = -1;
      for (int i = 0; i < 6; i++)
        if (a.size() > 3 && a[3] == axes[i]) ax = i;
      if (ax < 0 || a.size() < 5) return fail("input.vpad <n> axis LX|LY|RX|RY|LT|RT <-1..1> [frames]");
      int frames = a.size() > 5 ? std::stoi(a[5]) : 3;
      float v = std::stof(a[4]);
      if (ax >= 4) v = std::clamp(v, 0.0f, 1.0f) * 2 - 1;   // triggers: 0..1 is the joystick's whole range (they rest at its minimum)
      SDL_JoystickSetVirtualAxis(p.js, ax, (Sint16)std::clamp(v * 32767.0f, -32768.0f, 32767.0f));
      p.holds.push_back({true, ax, frames});
      return json{{"axis", a[3]}, {"frames", frames}, {"_deferFrames", frames + 2}};
    }
    static const char* names[] = {"A", "B", "X", "Y", "Back", "Guide", "Start", "LS", "RS", "LB", "RB", "Up", "Down", "Left", "Right"};
    int b = -1;
    for (int i = 0; i < 15; i++)
      if (a[2] == names[i]) b = i;
    if (b < 0) return fail("unknown button " + a[2]);
    int frames = a.size() > 3 ? std::stoi(a[3]) : 3;
    SDL_JoystickSetVirtualButton(p.js, b, 1);
    p.holds.push_back({false, b, frames});
    return json{{"button", a[2]}, {"frames", frames}, {"_deferFrames", frames + 2}};
  });
  engine().addUpdateHook([](double) {   // let go of held buttons and sticks when their frames are up
    for (auto& p : g_vpads) {
      if (!p.js) continue;
      for (auto& h : p.holds)
        if (--h.frames <= 0) {
          if (h.axis) SDL_JoystickSetVirtualAxis(p.js, h.idx, h.idx >= 4 ? -32768 : 0);
          else SDL_JoystickSetVirtualButton(p.js, h.idx, 0);
        }
      std::erase_if(p.holds, [](auto& h) { return h.frames <= 0; });
    }
  });
}

// ---- the editor panel -------------------------------------------------------------------------------------------------
static Surface* g_preview = nullptr;

static void previewPanel(float width) {
  if (S().previewPath.empty()) return;
  ImVec2 size(width, width * 9.0f / 16.0f);
  float fb = ImGui::GetIO().DisplayFramebufferScale.x;
  ivec2 px((int)(size.x * fb), (int)(size.y * fb));
  if (!g_preview || !g_preview->alive) g_preview = createSurface(SurfaceKind::Preview, "preview", px);
  if (!g_preview) return;
  Doc* d = nullptr;
  for (auto& x : S().docs)
    if (x->surf == g_preview && !x->dead) d = x.get();
  if (d && d->path != S().previewPath) closeDoc(d), d = nullptr;
  if (!d) {
    d = loadDoc(g_preview, S().previewPath, 0);
    if (d) showDoc(d, true);
  }
  g_preview->dp = dpRatio(px);
  renderOffscreen(g_preview, px);
  ImVec2 at = ImGui::GetCursorScreenPos();
  ImGui::Image((ImTextureID)(intptr_t)g_preview->tex, size, ImVec2(0, 1), ImVec2(1, 0));
  if (ImGui::IsItemHovered() && g_preview->ctx) {   // the preview takes clicks, wheel and keys
    ImVec2 m = ImGui::GetIO().MousePos;
    g_preview->ctx->ProcessMouseMove((int)((m.x - at.x) * fb), (int)((m.y - at.y) * fb), 0);
    for (int b = 0; b < 3; b++) {
      if (ImGui::IsMouseClicked(b)) g_preview->ctx->ProcessMouseButtonDown(b, 0);
      if (ImGui::IsMouseReleased(b)) g_preview->ctx->ProcessMouseButtonUp(b, 0);
    }
    if (ImGui::GetIO().MouseWheel != 0) g_preview->ctx->ProcessMouseWheel(-ImGui::GetIO().MouseWheel, 0);
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) g_preview->ctx->ProcessKeyDown(Rml::Input::KI_DOWN, 0);
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) g_preview->ctx->ProcessKeyDown(Rml::Input::KI_UP, 0);
    if (ImGui::IsKeyPressed(ImGuiKey_Enter)) g_preview->ctx->ProcessKeyDown(Rml::Input::KI_RETURN, 0);
  } else if (g_preview->ctx) g_preview->ctx->ProcessMouseLeave();
  if (d && !d->error.empty()) ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "%s", d->error.c_str());
}

static void panelUi() {
  if (!S().ready) {
    ImGui::TextDisabled("The game UI is not running (dedicated server).");
    return;
  }
  Engine& en = engine();
  ImGui::SetWindowSize(ImVec2(560, 820), ImGuiCond_FirstUseEver);
  if (S().focusPanel) {
    ImGui::SetWindowFocus();
    S().focusPanel = false;
  }
  // language, scale, tools
  auto langs = ui::languages();
  ImGui::SetNextItemWidth(110);
  if (ImGui::BeginCombo("Language", S().lang.c_str())) {
    for (auto& l : langs)
      if (ImGui::Selectable(l.c_str(), l == S().lang)) S().pending.push_back({"lang", l});
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  float scale = settings().value("gameUiScale", 1.0f);
  ImGui::SetNextItemWidth(120);
  if (ImGui::SliderFloat("Scale", &scale, 0.5f, 2.0f, "%.2f")) settings()["gameUiScale"] = scale;
  ImGui::SameLine();
  if (ImGui::Button("Reload all")) ui::reload();
  ImGui::SameLine();
  if (ImGui::Checkbox("Debugger", &S().debugger))
    if (Surface* s = playerSurface(0, en.playing())) showDebugger(s->ctx, S().debugger);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("RmlUi's visual debugger on player 1's UI while playing: element tree, styles, events");
  ImGui::SameLine();
  ImGui::TextDisabled("%.2f ms", S().cpuMs);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("CPU time of the game UI per frame (input, data model, layout, drawing)");

  // the live preview (pick a document below); it takes clicks, the wheel and arrows/Enter
  if (!S().previewPath.empty()) {
    ImGui::SeparatorText(("Preview: " + S().previewPath).c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("x")) S().previewPath.clear();
    else previewPanel(ImGui::GetContentRegionAvail().x);
  }

  // what is open
  ImGui::SeparatorText("Open");
  int shown = 0;
  for (auto& s : S().surfaces) {
    if (!s->alive || s->kind == SurfaceKind::Preview) continue;
    std::string label = s->kind == SurfaceKind::Player ? strf("Player %d", s->player + 1) : strf("World panel (entity %u)", s->entity);
    if (s->kind == SurfaceKind::World)
      if (Entity* e = en.scene.get(s->entity)) label = "World: " + e->name;
    ImGui::PushID(s.get());
    bool open = ImGui::TreeNodeEx(label.c_str(), ImGuiTreeNodeFlags_DefaultOpen, "%s  %dx%d  dp %.2f%s", label.c_str(), s->size.x, s->size.y, s->dp,
                                  surfaceCaptures(s.get()) ? "  [input]" : "");
    if (open) {
      Doc* closeMe = nullptr;
      for (auto& d : S().docs) {
        if (d->surf != s.get() || d->dead) continue;
        ImGui::PushID(d->id);
        bool vis = d->visible;
        if (ImGui::Checkbox("##vis", &vis) && d->el) {
          if (d->entity) setWanted(d.get(), vis);
          else showDoc(d.get(), vis);
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(d->path.c_str());
        if (d->capture || d->pause || d->entity) {
          ImGui::SameLine();
          ImGui::TextDisabled("%s%s%s", d->capture ? " capture" : "", d->pause ? " pause" : "", d->entity ? " (component)" : "");
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("preview")) S().previewPath = d->path;
        if (!d->entity) {
          ImGui::SameLine();
          if (ImGui::SmallButton("close")) closeMe = d.get();
        }
        if (!d->el) ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "not loaded");
        if (!d->error.empty()) ImGui::TextColored(ImVec4(1, 0.6f, 0.35f, 1), "%s", d->error.c_str());
        ImGui::PopID();
        shown++;
      }
      if (closeMe) closeDoc(closeMe);
      if (s->ctx)
        if (Rml::Element* f = s->ctx->GetFocusElement(); f && f != s->ctx->GetRootElement())
          ImGui::TextDisabled("focus: <%s id=\"%s\">", f->GetTagName().c_str(), f->GetId().c_str());
      ImGui::TreePop();
    }
    ImGui::PopID();
  }
  if (!shown) ImGui::TextDisabled(en.playing() ? "No documents open." : "Player UI shows while playing; world panels always.");

  // documents in the project
  ImGui::SeparatorText("Documents");
  for (auto& p : listDocuments()) {
    ImGui::PushID(p.c_str());
    if (ImGui::Selectable(p.c_str(), S().previewPath == p, 0, ImVec2(ImGui::GetContentRegionAvail().x - 60, 0))) S().previewPath = p;
    ImGui::SameLine();
    ImGui::BeginDisabled(!en.playing());
    if (ImGui::SmallButton("open")) ui::open(p, 0);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Open it for player 1 (while playing)");
    ImGui::PopID();
  }

  // the data model
  if (ImGui::CollapsingHeader("Data model")) {
    static std::string path = "hud.health", value = "50";
    ImGui::SetNextItemWidth(120);
    ImGui::InputText("##path", &path);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    ImGui::InputText("##value", &value);
    ImGui::SameLine();
    if (ImGui::Button("Set")) {
      json v = json::parse(value, nullptr, false);
      ui::setVar(path, v.is_discarded() ? json(value) : v);
    }
    for (auto& [k, v] : S().globals) ImGui::TextWrapped("%s = %s", k.c_str(), v.dump().substr(0, 300).c_str());
  }
}

}  // namespace uii

void uii::registerUiEditor() {
  ComponentType t{"UIDocument", "UI",
                  "A game UI document (.rml): on screen while playing (HUD, menus; toggleAction opens/closes it) or, with "
                  "worldSpace, on a quad at this entity facing +Z (screens, signs; the crosshair clicks it).",
                  {}, [] { return std::make_unique<UIDocument>(); }};
  auto named = [](Field f, const char* name) {   // KFIELD names a field by its last member ("size.x" -> "x")
    f.name = name;
    return f;
  };
  t.fields = {KFIELD(UIDocument, path, FieldType::String, 0, 0, "project-relative .rml, e.g. ui/hud.rml (the engine's data/ui is the fallback)"),
              KFIELD(UIDocument, visible, FieldType::Bool, 0, 0, "screen: shown while playing; world: drawn"),
              KFIELD(UIDocument, order, FieldType::Int, -100, 100, "higher draws on top"),
              KFIELD(UIDocument, worldSpace, FieldType::Bool, 0, 0, "on a quad in the world at this entity (faces +Z)"),
              inGroup(named(KFIELD(UIDocument, size.x, FieldType::Float, 0.05f, 20, "world: width in metres (size.x)"), "width"), "World space"),
              inGroup(named(KFIELD(UIDocument, size.y, FieldType::Float, 0.05f, 20, "world: height in metres (size.y)"), "height"), "World space"),
              inGroup(KFIELD(UIDocument, pixelsPerMetre, FieldType::Float, 50, 2000, "world: texture resolution (documents lay out at 600 dp per metre)"), "World space"),
              inGroup(KFIELD(UIDocument, interactive, FieldType::Bool, 0, 0, "world: the crosshair / mouse can click it"), "World space"),
              inGroup(KFIELD(UIDocument, interactDistance, FieldType::Float, 0.5f, 50, "world: metres"), "World space"),
              inGroup(KFIELD(UIDocument, emissive, FieldType::Float, 0, 1, "world: 0 lit by the scene like a printed sign (dark at night, in shadow), 1 glows like a screen"), "World space"),
              inGroup(KFIELD(UIDocument, player, FieldType::Int, -1, 3, "screen: local player (-1 every player)"), "Screen"),
              inGroup(KFIELD(UIDocument, toggleAction, FieldType::String, 0, 0, "screen: input action that shows/hides it, e.g. menu, inventory"), "Screen")};
  registerComponentType(t);
  registerCommands();
  if (!engine().server) registerVirtualPads();
  editorAddPanel("UI", panelUi);
}

}  // namespace kosmos
