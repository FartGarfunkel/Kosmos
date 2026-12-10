// editor_input.cpp: the editor's Input panel, where the game's default bindings (data/input.json and the project's
// copy) are edited. Click a slot and press a key, mouse button or pad button. Esc cancels, Backspace clears.
// Bindings that another action also uses show in red. Mode: how the action reacts (hold, toggle, double-tap, long press). Listening and the clash rules are the Options screen's own
// press-to-bind (ui_options.cpp, after DokuQuest's options.cpp). That writes a *player's* rebinding, so this panel
// then moves the result into the game's defaults and leaves the player's settings untouched. "Edit as text" is the
// raw form (key:W, mouse:left, pad:A, axis:LX+...).
#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>

#include "editor_internal.h"
#include "ui_internal.h"

namespace kosmos {

namespace {
bool padBind(const std::string& b) { return b.rfind("pad:", 0) == 0 || b.rfind("axis:", 0) == 0; }
std::string g_listening;            // the action this panel started a capture for
bool g_listenPad = false, g_add = false;
std::vector<std::string> g_before;  // its bindings when the capture started (Add keeps them)
bool g_dirty = false, g_text = false;

void moveToDefaults() {   // a finished capture (a player rebinding) -> the game's defaults
  Actions& A = actions();
  std::string a = g_listening;
  g_listening.clear();
  if (!A.customised(a)) return;   // cancelled
  std::vector<std::string> now = A.bound(a);
  if (g_add)
    for (auto& b : g_before)
      if (std::find(now.begin(), now.end(), b) == now.end()) now.push_back(b);
  json list = json::array();
  for (auto& b : now) list.push_back(b);
  A.resetBindings(a);   // (the player's own settings stay as they were)
  A.bindings()[a] = list;
  g_dirty = true;
  KLOG("input: %s = %s (Save to project keeps it)", a.c_str(), list.dump().c_str());
  for (auto& b : now)   // a clash: say so here too (the game UI's notice is not on screen in the editor)
    if (auto cl = A.clashes(a, b); !cl.empty()) toast(bindingLabel(b, engine().input.padStyle(-1)) + " is also " + cl[0], 2);
}

void slot(const std::string& a, bool pad, PadStyle st) {
  Actions& A = actions();
  std::string label, clash;
  for (auto& b : A.bound(a)) {
    if (padBind(b) != pad) continue;
    label += (label.empty() ? "" : " / ") + bindingLabel(b, st);
    for (auto& c : A.clashes(a, b)) clash += (clash.empty() ? "" : ", ") + c;
  }
  bool listening = g_listening == a && g_listenPad == pad && !uii::bindCaptureAction().empty();
  ImGui::PushID(pad ? "pad" : "kb");
  if (listening) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.55f, 0.15f, 1));
  else if (!clash.empty()) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.18f, 0.16f, 1));
  else ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyle().Colors[ImGuiCol_Button]);
  std::string text = listening ? (pad ? "press a pad button..." : "press a key or mouse button...") : label.empty() ? "-" : label;
  if (ImGui::Button((text + "##b").c_str(), ImVec2(-1, 0))) {
    g_listening = a;
    g_listenPad = pad;
    g_add = false;
    g_before = A.bound(a);
    uii::bindCaptureStart(0, a, pad);
  }
  ImGui::PopStyleColor();
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s%s", clash.empty() ? "" : ("Also used by: " + clash + "\n").c_str(),
                      "Click, then press the new one (Esc cancels, Backspace clears). Right-click: add another, or clear.");
  if (ImGui::BeginPopupContextItem("slotctx")) {
    if (ImGui::MenuItem("Add another (press it)")) {
      g_listening = a;
      g_listenPad = pad;
      g_add = true;
      g_before = A.bound(a);
      uii::bindCaptureStart(0, a, pad);
    }
    if (ImGui::MenuItem("Clear")) {
      json list = json::array();
      for (auto& b : A.bound(a))
        if (padBind(b) != pad) list.push_back(b);
      A.bindings()[a] = list;
      g_dirty = true;
    }
    ImGui::EndPopup();
  }
  ImGui::PopID();
}

// how the action reacts to its binding: the game's default mode (input.json "options"); players can still choose
// "toggle instead of hold" for toggleable actions in Accessibility
const char* kModes[] = {"press", "toggle", "double", "long"};
const char* kModeNames[] = {"Hold", "Toggle", "Double-tap", "Long press"};
const char* kModeTips[] = {"On while held (pressed() fires on the press)", "Press once for on, again for off",
                           "Two quick presses (within 0.3 s), on while the second is held", "On once held for the hold time"};
void modeCell(const std::string& a) {
  Actions& A = actions();
  json o = A.options().contains(a) && A.options()[a].is_object() ? A.options()[a] : json::object();
  bool changed = false;
  std::string m = o.value("mode", std::string("press"));
  int cur = 0;
  for (int i = 0; i < 4; i++)
    if (m == kModes[i]) cur = i;
  float w = ImGui::GetContentRegionAvail().x;
  ImGui::SetNextItemWidth(cur == 3 ? w * 0.58f : -1);
  if (ImGui::BeginCombo("##mode", kModeNames[cur])) {
    for (int i = 0; i < 4; i++) {
      if (ImGui::Selectable(kModeNames[i], i == cur)) {
        if (i == 0) o.erase("mode");
        else o["mode"] = kModes[i];
        changed = true;
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kModeTips[i]);
    }
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kModeTips[cur]);
  if (cur == 3) {
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    float ht = o.value("holdTime", 0.45f);
    if (ImGui::DragFloat("##hold", &ht, 0.01f, 0.1f, 3.0f, "%.2f s")) o["holdTime"] = ht, changed = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("How long it must be held");
  }
  if (!changed) return;
  g_dirty = true;
  if (o.empty()) A.editOptions().erase(a);
  else A.editOptions()[a] = o;
}

void panelInput() {
  Actions& A = actions();
  if (!g_listening.empty() && uii::bindCaptureAction().empty()) moveToDefaults();   // the capture finished
  PadStyle st = engine().input.padStyle(-1);
  ImGui::BeginDisabled(!g_dirty);
  if (ImGui::Button(g_dirty ? "Save to project *" : "Save to project")) g_dirty = !A.save();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Write the bindings into the project's %s", A.projectFile.c_str());
  ImGui::SameLine();
  if (ImGui::Button("Reload")) {
    A.load();
    g_dirty = false;
  }
  ImGui::SameLine();
  ImGui::Checkbox("Edit as text", &g_text);
  ImGui::SameLine();
  static std::string filter;
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##if", "filter actions", &filter);
  ImGui::TextDisabled("Click a slot and press the key or button. Red: another action uses it too. These are the game's defaults; players "
                      "change theirs in the game's Options.");
  json& m = A.bindings();
  if (ImGui::BeginTable("acts", g_text ? 3 : 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY)) {
    ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 1);
    ImGui::TableSetupColumn(g_text ? "Bindings" : "Keyboard and mouse", ImGuiTableColumnFlags_WidthStretch, g_text ? 3.0f : 1.4f);
    if (!g_text) ImGui::TableSetupColumn("Gamepad", ImGuiTableColumnFlags_WidthStretch, 1.4f);
    ImGui::TableSetupColumn("Mode", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableHeadersRow();
    for (auto& a : A.names()) {
      if (!filter.empty() && fuzzyScore(filter, a) < 0) continue;
      ImGui::PushID(a.c_str());
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      const ActionInfo& info = A.info(a);
      ImGui::TextUnformatted(a.c_str());
      if (ImGui::IsItemHovered() && !info.label.empty()) ImGui::SetTooltip("%s", info.label.c_str());
      if (g_text) {   // the raw form
        ImGui::TableNextColumn();
        std::string joined;
        for (auto& b : A.bound(a)) joined += (joined.empty() ? "" : ", ") + b;
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputText("##t", &joined, ImGuiInputTextFlags_EnterReturnsTrue)) {
          json nl = json::array();
          for (size_t p = 0; p < joined.size();) {
            size_t e = joined.find(',', p);
            if (e == std::string::npos) e = joined.size();
            std::string b = joined.substr(p, e - p);
            b.erase(0, b.find_first_not_of(' '));
            b.erase(b.find_last_not_of(' ') + 1);
            if (!b.empty()) nl.push_back(b);
            p = e + 1;
          }
          m[a] = nl;
          g_dirty = true;
        }
      } else {
        ImGui::TableNextColumn();
        slot(a, false, st);
        ImGui::TableNextColumn();
        slot(a, true, st);
      }
      ImGui::TableNextColumn();
      modeCell(a);
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
}
}  // namespace

// the start of the editor frame: while this panel listens outside Play (the game UI's input hook only runs in Play),
// the key or button goes to the capture and nowhere else (not the editor's shortcuts)
void inputPanelFrame() {
  Engine& en = engine();
  if (g_listening.empty() || en.playing() || uii::bindCaptureAction().empty()) return;
  Input& in = en.input;
  uii::bindCaptureFrame(in.key, in.keyPrev, in.mouse, in.mousePrev, in);
  for (int k = 0; k < 512; k++) in.key[k] = in.keyPrev[k] = false;
  for (int b = 0; b < 8; b++) in.mouse[b] = in.mousePrev[b] = false;
}

void registerInputPanel() { editorAddPanel("Input", panelInput); }

}  // namespace kosmos
