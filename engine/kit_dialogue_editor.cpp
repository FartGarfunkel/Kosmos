// kit_dialogue_editor.cpp: the "Dialogue & Quests" editor panel. Dialogues as a tree: pick a file, its nodes listed
// (start node first), each node's speaker, text, voice clip, background, next node, conditions and actions, and its
// choices (text, next node from a list, condition and action JSON). Links that point nowhere are shown in red. Saved
// back to the file (a new dialogue goes into the project's data/dialogue/). Quests: their JSON with a check. "Play it"
// starts the dialogue for player 1 while playing.
#include <imgui.h>

#include "kit_internal.h"

namespace kosmos {
using namespace kiti;

namespace {
struct Ed {
  std::string id, file, sel, err;
  json g;
  bool dirty = false;
  char newName[64] = "";
  std::string quest;
  std::string questText;
  std::string questErr;
};
Ed g_ed;

bool inputStr(const char* label, std::string& s, bool multi = false, float h = 0) {
  char buf[4096];
  snprintf(buf, sizeof buf, "%s", s.c_str());
  bool ch = multi ? ImGui::InputTextMultiline(label, buf, sizeof buf, ImVec2(-1, h)) : ImGui::InputText(label, buf, sizeof buf);
  if (ch) s = buf;
  return ch;
}
// a JSON field edited as text (kept if it parses)
bool inputJson(const char* label, json& obj, const char* key) {
  std::string t = obj.contains(key) ? obj[key].dump() : "";
  char buf[2048];
  snprintf(buf, sizeof buf, "%s", t.c_str());
  if (!ImGui::InputText(label, buf, sizeof buf, ImGuiInputTextFlags_EnterReturnsTrue)) {
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("JSON; Enter to apply (see kits.h for conditions and actions)");
    return false;
  }
  if (!buf[0]) {
    obj.erase(key);
    return true;
  }
  json v = json::parse(buf, nullptr, false);
  if (v.is_discarded()) {
    g_ed.err = std::string(key) + ": not JSON";
    return false;
  }
  obj[key] = v;
  g_ed.err.clear();
  return true;
}
std::string strOf(const json& o, const char* k) { return o.contains(k) && o[k].is_string() ? o[k].get<std::string>() : ""; }
bool nextCombo(const char* label, json& obj, const char* key, const json& nodes) {
  std::string cur = strOf(obj, key);
  bool missing = !cur.empty() && cur != "end" && !nodes.contains(cur);
  if (missing) ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 110, 110, 255));
  bool ch = false;
  if (ImGui::BeginCombo(label, cur.empty() ? "(none)" : cur.c_str())) {
    if (ImGui::Selectable("(none)", cur.empty())) obj.erase(key), ch = true;
    if (ImGui::Selectable("end", cur == "end")) obj[key] = "end", ch = true;
    for (auto& [n, v] : nodes.items())
      if (ImGui::Selectable(n.c_str(), n == cur)) obj[key] = n, ch = true;
    ImGui::EndCombo();
  }
  if (missing) ImGui::PopStyleColor();
  return ch;
}
void open(const std::string& id) {
  g_ed = Ed{};
  for (auto& f : dataFiles("dialogue")) {
    json j;
    std::string base = f.substr(f.find_last_of('/') + 1);
    base = base.substr(0, base.size() - 5);
    if (loadJson(f, j) && (j.value("id", base) == id || base == id)) g_ed.g = j, g_ed.file = f;
  }
  g_ed.id = id;
  if (!g_ed.g.contains("nodes")) g_ed.g["nodes"] = json::object();
  g_ed.sel = g_ed.g.value("start", std::string());
}
void dialogueEditor() {
  auto ids = dialogue::assets();
  ImGui::SetNextItemWidth(200);
  if (ImGui::BeginCombo("Dialogue", g_ed.id.empty() ? "(pick one)" : g_ed.id.c_str())) {
    for (auto& id : ids)
      if (ImGui::Selectable(id.c_str(), id == g_ed.id)) open(id);
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(140);
  ImGui::InputTextWithHint("##new", "new dialogue id", g_ed.newName, sizeof g_ed.newName);
  ImGui::SameLine();
  if (ImGui::Button("New") && g_ed.newName[0]) {
    std::string id = g_ed.newName;
    g_ed = Ed{};
    g_ed.id = id;
    g_ed.file = paths::projectFile("data/dialogue/" + id + ".json");
    g_ed.g = json{{"id", id}, {"start", "start"}, {"speakers", json::object()},
                  {"nodes", {{"start", {{"speaker", "self"}, {"text", "Hello."}, {"choices", json::array({json{{"text", "Bye."}, {"next", "end"}}})}}}}}};
    g_ed.sel = "start";
    g_ed.dirty = true;
  }
  if (g_ed.id.empty()) return;
  json& g = g_ed.g;
  json& nodes = g["nodes"];
  ImGui::TextDisabled("%s", g_ed.file.c_str());
  if (ImGui::Button(g_ed.dirty ? "Save *" : "Save")) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(g_ed.file).parent_path(), ec);
    if (saveJson(g_ed.file, g)) g_ed.dirty = false, g_ed.err.clear();
    else g_ed.err = "could not write " + g_ed.file;
  }
  ImGui::SameLine();
  if (ImGui::Button("Play it") && engine().scene.playing && kit::playerEntity(0)) dialogue::start(engine().scene, kit::playerEntity(0), g_ed.id);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("while playing: start it for player 1 (save first)");
  if (!g_ed.err.empty()) ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "%s", g_ed.err.c_str());
  std::string start = strOf(g, "start");
  if (nextCombo("Start node", g, "start", nodes)) g_ed.dirty = true;
  if (ImGui::TreeNode("Speakers")) {
    if (!g.contains("speakers") || !g["speakers"].is_object()) g["speakers"] = json::object();
    std::string gone;
    for (auto& [k, v] : g["speakers"].items()) {
      ImGui::PushID(k.c_str());
      ImGui::Text("%s", k.c_str());
      ImGui::SameLine();
      std::string n = strOf(v, "name"), p = strOf(v, "portrait");
      ImGui::SetNextItemWidth(140);
      if (inputStr("name", n)) v["name"] = n, g_ed.dirty = true;
      ImGui::SameLine();
      ImGui::SetNextItemWidth(200);
      if (inputStr("portrait", p)) v["portrait"] = p, g_ed.dirty = true;
      ImGui::SameLine();
      bool say = v.value("say", false);
      if (ImGui::Checkbox("say", &say)) v["say"] = say, g_ed.dirty = true;
      ImGui::SameLine();
      if (ImGui::SmallButton("x")) gone = k;
      ImGui::PopID();
    }
    if (!gone.empty()) g["speakers"].erase(gone), g_ed.dirty = true;
    static char sp[48] = "";
    ImGui::SetNextItemWidth(120);
    ImGui::InputTextWithHint("##sp", "speaker key", sp, sizeof sp);
    ImGui::SameLine();
    if (ImGui::SmallButton("Add speaker") && sp[0]) g["speakers"][sp] = json{{"name", sp}}, sp[0] = 0, g_ed.dirty = true;
    ImGui::TreePop();
  }
  ImGui::Separator();
  // nodes: the list (start first), and the selected one's editor
  ImGui::BeginChild("nodes", ImVec2(170, 0), true);
  std::vector<std::string> order;
  if (nodes.contains(start)) order.push_back(start);
  for (auto& [n, v] : nodes.items())
    if (n != start) order.push_back(n);
  for (auto& n : order) {
    int nc = nodes[n].contains("choices") ? (int)nodes[n]["choices"].size() : 0;
    if (ImGui::Selectable(strf("%s%s (%d)", n == start ? "> " : "", n.c_str(), nc).c_str(), n == g_ed.sel)) g_ed.sel = n;
  }
  static char nn[48] = "";
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##nn", "new node", nn, sizeof nn);
  if (ImGui::Button("Add node") && nn[0] && !nodes.contains(nn)) nodes[nn] = json{{"speaker", "self"}, {"text", ""}}, g_ed.sel = nn, nn[0] = 0, g_ed.dirty = true;
  ImGui::EndChild();
  ImGui::SameLine();
  ImGui::BeginChild("node", ImVec2(0, 0), true);
  if (nodes.contains(g_ed.sel)) {
    json& n = nodes[g_ed.sel];
    ImGui::Text("Node %s", g_ed.sel.c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Delete node")) {
      nodes.erase(g_ed.sel);
      g_ed.sel.clear();
      g_ed.dirty = true;
      ImGui::EndChild();
      return;
    }
    std::string sp = strOf(n, "speaker"), tx = strOf(n, "text"), clip = strOf(n, "clip"), bg = strOf(n, "bg");
    if (inputStr("speaker", sp)) n["speaker"] = sp, g_ed.dirty = true;
    if (inputStr("text", tx, true, 70)) n["text"] = tx, g_ed.dirty = true;
    if (inputStr("voice clip", clip)) n["clip"] = clip, g_ed.dirty = true;
    if (inputStr("background", bg)) n["bg"] = bg, g_ed.dirty = true;
    if (nextCombo("next", n, "next", nodes)) g_ed.dirty = true;
    if (inputJson("if (node)", n, "if")) g_ed.dirty = true;
    if (inputJson("do (on entering)", n, "do")) g_ed.dirty = true;
    ImGui::SeparatorText("Choices");
    if (!n.contains("choices") || !n["choices"].is_array()) n["choices"] = json::array();
    int gone = -1;
    for (int i = 0; i < (int)n["choices"].size(); i++) {
      json& c = n["choices"][(size_t)i];
      ImGui::PushID(i);
      std::string ct = strOf(c, "text");
      ImGui::SetNextItemWidth(-60);
      if (inputStr("##text", ct)) c["text"] = ct, g_ed.dirty = true;
      ImGui::SameLine();
      if (ImGui::SmallButton("x")) gone = i;
      ImGui::Indent();
      if (nextCombo("-> next", c, "next", nodes)) g_ed.dirty = true;
      if (inputJson("if", c, "if")) g_ed.dirty = true;
      if (inputJson("do", c, "do")) g_ed.dirty = true;
      if (std::string to = strOf(c, "next"); !to.empty() && nodes.contains(to) && ImGui::SmallButton(("go to " + to).c_str())) g_ed.sel = to;
      ImGui::Unindent();
      ImGui::PopID();
    }
    if (gone >= 0) n["choices"].erase((size_t)gone), g_ed.dirty = true;
    if (ImGui::Button("Add choice")) n["choices"].push_back(json{{"text", "..."}, {"next", "end"}}), g_ed.dirty = true;
  } else ImGui::TextDisabled("pick a node");
  ImGui::EndChild();
}
void questEditor() {
  auto ids = quests::all();
  ImGui::SetNextItemWidth(200);
  if (ImGui::BeginCombo("Quest", g_ed.quest.empty() ? "(pick one)" : g_ed.quest.c_str())) {
    for (auto& id : ids)
      if (ImGui::Selectable(id.c_str(), id == g_ed.quest)) {
        g_ed.quest = id;
        json d = *quests::def(id);
        d.erase("_file");
        g_ed.questText = d.dump(2);
        g_ed.questErr.clear();
      }
    ImGui::EndCombo();
  }
  if (g_ed.quest.empty()) return;
  const json* d = quests::def(g_ed.quest);
  std::string file = d ? d->value("_file", std::string()) : "";
  ImGui::TextDisabled("%s", file.c_str());
  static std::vector<char> buf;
  buf.assign(g_ed.questText.begin(), g_ed.questText.end());
  buf.resize(buf.size() + 8192, 0);
  if (ImGui::InputTextMultiline("##q", buf.data(), buf.size(), ImVec2(-1, 320))) g_ed.questText = buf.data();
  if (ImGui::Button("Save quest")) {
    json q = json::parse(g_ed.questText, nullptr, false);
    json f;
    if (q.is_discarded() || !q.contains("id")) g_ed.questErr = "not a quest (JSON with an id)";
    else if (loadJson(file, f) && f.is_array()) {   // (a file of several quests: this one replaced)
      for (auto& x : f)
        if (x.value("id", "") == g_ed.quest) x = q;
      g_ed.questErr = saveJson(file, f) ? "saved" : "could not write";
    } else g_ed.questErr = saveJson(file, q) ? "saved" : "could not write";
  }
  if (!g_ed.questErr.empty()) ImGui::SameLine(), ImGui::TextUnformatted(g_ed.questErr.c_str());
}
}  // namespace

namespace kiti {
void registerDialogueEditor() {
  editorAddPanel("Dialogue & Quests", [] {
    if (ImGui::BeginTabBar("dq")) {
      if (ImGui::BeginTabItem("Dialogue")) {
        dialogueEditor();
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem("Quests")) {
        questEditor();
        ImGui::EndTabItem();
      }
      ImGui::EndTabBar();
    }
  });
}
}  // namespace kiti

}  // namespace kosmos
