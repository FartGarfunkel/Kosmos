// editor_fields.cpp: the inspector's widgets for reflected fields and behaviour settings.
//  - editField(): one KFIELD as a widget (moved here from editor_panels.cpp), with pickers by the field's hint:
//      * asset:<kinds>: a file picker with a thumbnail, a search list, and drops from the Assets panel;
//      * entity / entityname: an entity picker with a search list, drops from the Hierarchy, and an eyedropper in
//        the viewport.
//    A field gets its hint from Field::hint, else from kHints below (fields other subsystems registered before hints
//    existed).
//  - Reset to default: the value a fresh component has (made once per type), shown when the field differs from it.
//  - Script components:
//      * a behaviour picker (registered behaviours and the project's Luau scripts);
//      * the behaviour's settings (Behaviour::props, or a Luau script's declared props) as real widgets: bool, int,
//        float, string, vec3, colour, enum, asset, entity, list, curve;
//      * the other values;
//      * an "Edit as JSON" fallback.
// The property-grid ideas (resource picker, entity input, arrays) follow Lumix property_grid.cpp (MIT); the code is
// Kosmos's own.
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <filesystem>

#include "editor_internal.h"
#include "script.h"

namespace kosmos {

// ---- hints for fields registered without one --------------------------------------------------------------------------
static const std::pair<const char*, const char*> kHints[] = {
    {"MeshRenderer.model", "asset:model"},   {"Scatter.model", "asset:model"},       {"Spline.repeatModel", "asset:model"},
    {"Animator.graph", "asset:animgraph"},   {"AudioSource.clip", "asset:audio"},    {"Sprite.texture", "asset:texture,atlas"},
    {"Sprite.normalMap", "asset:texture"},   {"Terrain.heightmap", "asset:texture"}, {"Tilemap.tileset", "asset:tileset"},
    {"UIDocument.path", "asset:ui"},         {"PrefabLink.path", "asset:prefab"},    {"Joint.other", "entity"},
    {"MeshRenderer.material", "asset:material"},
    {"Joint2D.other", "entity"},             {"Camera2D.target", "entity"},          {"NavAgent.targetEntity", "entity"},
    {"IKTarget.character", "entityname"},    {"IKTarget.pole", "entityname"},        {"LookAt.target", "entityname"}};
std::string fieldHint(const char* comp, const Field& f) {
  if (!f.hint.empty()) return f.hint;
  std::string key = std::string(comp) + "." + f.name;
  for (auto& [k, h] : kHints)
    if (key == k) return h;
  return "";
}

// ---- files of a kind ----------------------------------------------------------------------------------------------
static bool kindMatch(const std::string& file, const std::string& kind) {
  auto ends = [&](std::initializer_list<const char*> exts) {
    for (auto e : exts)
      if (file.ends_with(e)) return true;
    return false;
  };
  if (kind == "model") return ends({".glb", ".gltf", ".vox", ".fbx", ".obj"});   // (polishA: + FBX, OBJ)
  if (kind == "texture") return ends({".png", ".jpg", ".jpeg", ".tga", ".hdr", ".ktx2"});
  if (kind == "hdri") return ends({".hdr", ".exr", ".png", ".jpg", ".jpeg"});   // (polishB: Look.hdri; polishA: LDR panoramas, cubemap faces)
  if (kind == "atlas") return ends({".atlas.json"}) || (file.ends_with(".json") && file.find("/sprites/") != std::string::npos);
  if (kind == "audio") return ends({".ogg", ".wav", ".mp3", ".flac"});
  if (kind == "video") return ends({".mpg", ".mpeg"});   // (polishA: VideoPlayer)
  if (kind == "character") return ends({".character.json"});   // (polishA: CharacterLook)
  if (kind == "script") return ends({".lua", ".luau"});
  if (kind == "prefab") return ends({".prefab.json"});
  if (kind == "ui") return ends({".rml"});
  if (kind == "animgraph") return ends({".animgraph.json"});
  if (kind == "timeline") return ends({".timeline.json"});   // (polishA: Director.timeline)
  if (kind == "tileset") return ends({".tileset.json"});
  if (kind == "material") return ends({".material.json"});
  if (kind == "scene") return file.ends_with(".json") && file.find("/scenes/") != std::string::npos;
  return kind == "any" || kind.empty();
}
bool assetKindMatch(const std::string& file, const std::string& kinds) {
  size_t p = 0;
  while (p <= kinds.size()) {
    size_t c = kinds.find(',', p);
    if (c == std::string::npos) c = kinds.size();
    if (kindMatch(file, kinds.substr(p, c - p))) return true;
    p = c + 1;
  }
  return false;
}
// a file as fields store it: relative to the engine root when inside it (the asset cache, audio, UI, 2D and scripts
// all resolve that), else absolute
std::string assetRefPath(const std::string& abs) {
  const std::string& r = paths::root();
  return abs.rfind(r + "/", 0) == 0 ? abs.substr(r.size() + 1) : abs;
}
static std::string assetAbs(const std::string& v) {
  if (v.empty() || isAbsPath(v)) return v;   // (platform)
  if (fileExists(paths::root() + "/" + v)) return paths::root() + "/" + v;
  if (fileExists(paths::projectFile(v))) return paths::projectFile(v);
  return paths::root() + "/" + v;
}
std::vector<std::string> assetFilesOf(const std::string& kinds) {
  std::vector<std::string> r;
  for (auto& f : projectAssets())
    if (assetKindMatch(f, kinds)) r.push_back(f);
  if (kinds.find("ui") != std::string::npos)   // the engine's own documents
    for (auto& f : listDir(paths::data("ui")))
      if (assetKindMatch(f, kinds)) r.push_back(paths::data("ui/" + f));
  return r;
}

// ---- small widgets ------------------------------------------------------------------------------------------------
// a round-arrow button: put the value back to its default
bool resetButton(const char* id, const char* tip) {
  ImGui::SameLine();
  float h = ImGui::GetFrameHeight();
  ImVec2 p = ImGui::GetCursorScreenPos();
  bool click = ImGui::InvisibleButton(id, ImVec2(h * 0.8f, h));
  bool hov = ImGui::IsItemHovered();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 c(p.x + h * 0.4f, p.y + h * 0.5f);
  ImU32 col = hov ? IM_COL32(255, 210, 120, 255) : IM_COL32(200, 170, 110, 200);
  float r = h * 0.24f;
  dl->PathArcTo(c, r, 0.6f, 5.6f, 14);
  dl->PathStroke(col, 0, 1.6f);
  ImVec2 tip0(c.x + r * std::cos(0.6f), c.y + r * std::sin(0.6f));
  dl->AddTriangleFilled(ImVec2(tip0.x + 3, tip0.y - 1), ImVec2(tip0.x - 3, tip0.y - 2), ImVec2(tip0.x, tip0.y + 3), col);
  if (hov) ImGui::SetTooltip("%s", tip);
  return click;
}

static void thumbImage(const std::string& abs, float size) {
  bool flip = false;
  u32 tex = assetThumbnail(abs, flip);
  if (tex) ImGui::Image((ImTextureID)(intptr_t)tex, ImVec2(size, size), flip ? ImVec2(0, 1) : ImVec2(0, 0), flip ? ImVec2(1, 0) : ImVec2(1, 1));
  else {
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(size, size));
    ImGui::GetWindowDrawList()->AddRect(p, ImVec2(p.x + size, p.y + size), IM_COL32(90, 100, 120, 200), 3);
    std::string k = assetKind(abs);
    ImGui::GetWindowDrawList()->AddText(ImVec2(p.x + 3, p.y + size * 0.5f - 7), IM_COL32(150, 160, 180, 220), k.substr(0, 5).c_str());
  }
}

// a file field: thumbnail, the path, "..." opens a searchable list of matching files; Assets-panel drops land here
bool assetPicker(const char* label, std::string& value, const std::string& kinds) {
  bool changed = false;
  ImGui::PushID(label);
  std::string abs = assetAbs(value);
  bool exists = !value.empty() && fileExists(abs);
  float th = ImGui::GetFrameHeight() * 1.6f;
  ImGui::BeginGroup();
  if (!value.empty()) {
    thumbImage(abs, th);
    ImGui::SameLine();
  }
  ImGui::BeginGroup();
  float w = ImGui::CalcItemWidth() - (value.empty() ? 0 : th + 8);
  ImGui::SetNextItemWidth(std::max(60.0f, w - ImGui::GetFrameHeight() - 4));
  if (!exists && !value.empty() && value.find(':') == std::string::npos) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.55f, 0.45f, 1));
  else ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_Text]);
  std::string edit = value;
  if (ImGui::InputTextWithHint("##path", "(none: pick or drop a file)", &edit, ImGuiInputTextFlags_EnterReturnsTrue)) {
    editorPushUndo(label);
    value = edit;
    changed = true;
  }
  ImGui::PopStyleColor();
  if (ImGui::IsItemHovered() && !value.empty()) ImGui::SetTooltip("%s%s", abs.c_str(), exists || value.find(':') != std::string::npos ? "" : "\n(file not found)");
  ImGui::SameLine(0, 4);
  if (ImGui::Button("...", ImVec2(ImGui::GetFrameHeight(), 0))) ImGui::OpenPopup("pick");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pick a %s file", kinds.c_str());
  ImGui::SameLine();
  ImGui::TextUnformatted(label);
  ImGui::EndGroup();
  ImGui::EndGroup();
  if (ImGui::BeginDragDropTarget()) {   // from the Assets panel
    if (auto* pl = ImGui::AcceptDragDropPayload("ASSET")) {
      std::string p = (const char*)pl->Data;
      if (assetKindMatch(p, kinds) || kinds.find("any") != std::string::npos) {
        editorPushUndo(label);
        value = assetRefPath(p);
        changed = true;
      } else toast("That is not a " + kinds + " file", 2);
    }
    ImGui::EndDragDropTarget();
  }
  ImGui::SetNextWindowSize(ImVec2(420, 360), ImGuiCond_Appearing);
  if (ImGui::BeginPopup("pick")) {
    static std::string q;
    if (ImGui::IsWindowAppearing()) {
      q.clear();
      ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##q", "search", &q);
    if (ImGui::Selectable("(none)")) {
      editorPushUndo(label);
      value.clear();
      changed = true;
    }
    ImGui::BeginChild("files", ImVec2(0, 0));
    for (auto& f : assetFilesOf(kinds)) {
      std::string rel = assetRefPath(f);
      if (!q.empty() && fuzzyScore(q, rel) < 0) continue;
      ImGui::PushID(f.c_str());
      if (ImGui::Selectable("##f", rel == value, 0, ImVec2(0, 34))) {
        editorPushUndo(label);
        value = rel;
        changed = true;
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine(4);
      thumbImage(f, 32);
      ImGui::SameLine();
      ImGui::BeginGroup();
      ImGui::TextUnformatted(f.substr(f.find_last_of('/') + 1).c_str());
      ImGui::TextDisabled("%s", rel.c_str());
      ImGui::EndGroup();
      ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::EndPopup();
  }
  ImGui::PopID();
  return changed;
}

// an entity field: "#12 Crate" (click: a searchable list), drop from the Hierarchy, the eyedropper picks in the view
static u32 g_pickResult = 0;
static std::string g_pickFor;   // which picker the eyedropper works for (its ImGui id path)
bool entityPicker(const char* label, u32& id, bool byName, std::string* name) {
  bool changed = false;
  Scene& sc = engine().scene;
  ImGui::PushID(label);
  std::string forKey = strf("%u", ImGui::GetID("pick"));
  if (!g_pickFor.empty() && g_pickFor == forKey && g_pickResult) {   // the eyedropper picked one
    editorPushUndo(label);
    id = g_pickResult;
    if (byName && name) name->assign(sc.get(id) ? sc.get(id)->name : "");
    g_pickFor.clear();
    g_pickResult = 0;
    changed = true;
  }
  Entity* e = sc.get(id);
  std::string shown = id == 0 ? (byName && name && !name->empty() ? *name : "(none)") : e ? strf("#%u  %s", id, e->name.c_str()) : strf("#%u (gone)", id);
  float eye = ImGui::GetFrameHeight();
  if (ImGui::Button((shown + "##ent").c_str(), ImVec2(std::max(60.0f, ImGui::CalcItemWidth() - eye - 4), 0))) ImGui::OpenPopup("ents");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click: choose an entity. Or drag one here from the Hierarchy.");
  if (ImGui::BeginDragDropTarget()) {
    if (auto* pl = ImGui::AcceptDragDropPayload("ENTS"))
      if (pl->DataSize >= (int)sizeof(u32)) {
        editorPushUndo(label);
        id = *(const u32*)pl->Data;
        if (byName && name) name->assign(sc.get(id) ? sc.get(id)->name : "");
        changed = true;
      }
    ImGui::EndDragDropTarget();
  }
  ImGui::SameLine(0, 4);
  bool picking = g_pickFor == forKey;
  if (picking) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyle().Colors[ImGuiCol_ButtonActive]);
  if (ImGui::Button("o##eye", ImVec2(eye, 0))) {
    g_pickFor = picking ? "" : forKey;
    g_pickResult = 0;
  }
  if (picking) ImGui::PopStyleColor();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip(picking ? "Click an entity in the viewport (Esc cancels)" : "Pick it in the viewport");
  ImGui::SameLine();
  ImGui::TextUnformatted(label);
  ImGui::SetNextWindowSize(ImVec2(320, 320), ImGuiCond_Appearing);
  if (ImGui::BeginPopup("ents")) {
    static std::string q;
    if (ImGui::IsWindowAppearing()) {
      q.clear();
      ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##q", "search", &q);
    if (ImGui::Selectable("(none)")) {
      editorPushUndo(label);
      id = 0;
      if (name) name->clear();
      changed = true;
    }
    std::vector<std::pair<int, u32>> hits;
    for (auto& [eid, en] : sc.entities())
      if (int s = q.empty() ? 1 : fuzzyScore(q, en->name); s >= 0) hits.push_back({-s, eid});
    std::sort(hits.begin(), hits.end());
    for (auto& [s, eid] : hits) {
      Entity* x = sc.get(eid);
      if (ImGui::Selectable(strf("%s%s  #%u##%u", entityIcon(*x), x->name.c_str(), eid, eid).c_str(), eid == id)) {
        editorPushUndo(label);
        id = eid;
        if (byName && name) *name = x->name;
        changed = true;
      }
    }
    ImGui::EndPopup();
  }
  ImGui::PopID();
  return changed;
}
bool entityPickActive() { return !g_pickFor.empty(); }
void entityPickDone(u32 id) {   // the viewport's click while the eyedropper is on (0: cancelled)
  if (!id) g_pickFor.clear();
  g_pickResult = id;
}

// ---- reflected fields ---------------------------------------------------------------------------------------------
bool editField(Component* c, const Field& f) {
  void* p = f.ptr(c);
  const char* n = f.name.c_str();
  bool ch = false;
  float spd = f.max > f.min ? (f.max - f.min) / 400.0f : 0.05f;
  std::string hint = fieldHint(c->typeName(), f);
  if (hint.rfind("asset:", 0) == 0 && f.type == FieldType::String) {
    ch = assetPicker(n, *(std::string*)p, hint.substr(6));
    if (!f.tip.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", f.tip.c_str());
    return ch;
  }
  if (hint == "entity" && (f.type == FieldType::Int || f.type == FieldType::U64)) {
    u32 id = f.type == FieldType::Int ? (u32)std::max(0, *(int*)p) : (u32)*(u64*)p;
    if (entityPicker(n, id, false, nullptr)) {
      if (f.type == FieldType::Int) *(int*)p = (int)id;
      else *(u64*)p = id;
      ch = true;
    }
    return ch;
  }
  if (hint == "entityname" && f.type == FieldType::String) {
    std::string& s = *(std::string*)p;
    Entity* e = s.empty() ? nullptr : std::all_of(s.begin(), s.end(), ::isdigit) ? engine().scene.get((u32)std::stoul(s)) : engine().scene.find(s);
    u32 id = e ? e->id : 0;
    std::string nm = s;
    if (entityPicker(n, id, true, &nm)) {
      s = nm;
      ch = true;
    }
    return ch;
  }
  switch (f.type) {
    case FieldType::Bool: ch = ImGui::Checkbox(n, (bool*)p); break;
    case FieldType::Int: ch = f.max > f.min ? ImGui::SliderInt(n, (int*)p, (int)f.min, (int)f.max) : ImGui::DragInt(n, (int*)p); break;
    case FieldType::Float: ch = f.max > f.min ? ImGui::SliderFloat(n, (float*)p, f.min, f.max) : ImGui::DragFloat(n, (float*)p, spd); break;
    case FieldType::Double: {
      double mn = f.min, mx = f.max;
      ch = f.max > f.min ? ImGui::SliderScalar(n, ImGuiDataType_Double, p, &mn, &mx, "%.4g", ImGuiSliderFlags_Logarithmic)
                         : ImGui::DragScalar(n, ImGuiDataType_Double, p, std::max(0.001, std::abs(*(double*)p) * 0.002), nullptr, nullptr, "%.6g");
      break;
    }
    case FieldType::Angle: {
      float deg = (float)glm::degrees(*(double*)p);
      ch = ImGui::SliderFloat(n, &deg, f.min, f.max, "%.2f deg");
      if (ch) *(double*)p = glm::radians((double)deg);
      break;
    }
    case FieldType::U64: {
      std::string s = std::to_string(*(u64*)p);
      if (ImGui::InputText(n, &s, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsDecimal)) {
        try {
          *(u64*)p = std::stoull(s);
          ch = true;
        } catch (...) {}
      }
      ImGui::SameLine();
      if (ImGui::SmallButton((std::string("dice##") + n).c_str())) {
        editorPushUndo(n);
        *(u64*)p = Rng((u64)(nowSeconds() * 1e6)).next() % 1000000000ULL;
        ch = true;
      }
      break;
    }
    case FieldType::Vec3: ch = ImGui::DragFloat3(n, (float*)p, spd); break;
    case FieldType::Color: ch = ImGui::ColorEdit3(n, (float*)p, ImGuiColorEditFlags_Float); break;
    case FieldType::DVec3: ch = ImGui::DragScalarN(n, ImGuiDataType_Double, p, 3, 0.05f); break;
    case FieldType::String: ch = ImGui::InputText(n, (std::string*)p, ImGuiInputTextFlags_EnterReturnsTrue); break;
    case FieldType::Enum: {
      u8& v = *(u8*)p;
      const char* cur = v < f.enumNames.size() ? f.enumNames[v].c_str() : "?";
      if (ImGui::BeginCombo(n, cur)) {
        for (size_t i = 0; i < f.enumNames.size(); i++)
          if (ImGui::Selectable(f.enumNames[i].c_str(), v == i)) {
            editorPushUndo(n);
            v = (u8)i;
            ch = true;
          }
        ImGui::EndCombo();
      }
      break;
    }
  }
  if (ImGui::IsItemActivated()) editorPushUndo(f.name.c_str());
  if (!f.tip.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", f.tip.c_str());
  return ch;
}

// what a fresh component of the type has in each field (reset to default), made once per type
const json& fieldDefaults(const std::string& type) {
  static std::unordered_map<std::string, std::pair<double, json>> cache;
  auto it = cache.find(type);
  if (it != cache.end() && nowSeconds() - it->second.first < 10) return it->second.second;
  json d = json::object();
  if (const ComponentType* t = componentType(type); t && t->make) {
    std::unique_ptr<Component> c = t->make();
    for (auto& f : t->fields) d[f.name] = fieldGet(c.get(), f);
  }
  auto& slot = cache[type];
  slot = {nowSeconds(), d};
  return slot.second;
}

// ---- behaviour settings (JSON values) ----------------------------------------------------------------------------
static std::string inferType(const std::string& name, const json& v) {
  std::string low = name;
  std::transform(low.begin(), low.end(), low.begin(), ::tolower);
  if (v.is_boolean()) return "bool";
  if (v.is_number_integer()) return low.find("entity") != std::string::npos || low == "target" ? "entity" : "int";
  if (v.is_number()) return "float";
  if (v.is_string()) {
    std::string s = v.get<std::string>();
    for (const char* k : {"model", "texture", "audio", "script", "prefab", "ui", "animgraph"})
      if (assetKindMatch(s, k)) return std::string("asset:") + k;
    return "string";
  }
  if (v.is_array()) {
    bool nums = std::all_of(v.begin(), v.end(), [](const json& x) { return x.is_number(); });
    if (nums && (v.size() == 3 || v.size() == 4) && (low.find("color") != std::string::npos || low.find("colour") != std::string::npos)) return "color";
    if (nums && v.size() == 3) return "vec3";
    bool pairs = !v.empty() && std::all_of(v.begin(), v.end(), [](const json& x) { return x.is_array() && x.size() == 2 && x[0].is_number() && x[1].is_number(); });
    if (pairs || low.find("curve") != std::string::npos) return "curve";
    return "list";
  }
  return "json";
}

// a curve: points [x, y], x ascending. Drag points; double-click adds one; right-click a point removes it.
bool curveEditor(const char* label, json& pts, float ymin, float ymax) {
  bool changed = false;
  if (!pts.is_array()) pts = json::array({json::array({0.0, 0.0}), json::array({1.0, 1.0})});
  ImGui::PushID(label);
  float w = std::max(120.0f, ImGui::CalcItemWidth()), h = 90;
  ImVec2 p0 = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("curve", ImVec2(w, h));
  bool hov = ImGui::IsItemHovered();
  ImGui::SameLine();
  ImGui::TextUnformatted(label);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), IM_COL32(25, 30, 40, 255), 4);
  dl->AddRect(p0, ImVec2(p0.x + w, p0.y + h), IM_COL32(70, 80, 100, 255), 4);
  float xmin = 0, xmax = 1;
  for (auto& q : pts)
    if (q.is_array() && q.size() == 2) xmin = std::min(xmin, q[0].get<float>()), xmax = std::max(xmax, q[0].get<float>());
  if (ymax <= ymin) {
    ymin = 0, ymax = 1;
    for (auto& q : pts)
      if (q.is_array() && q.size() == 2) ymin = std::min(ymin, q[1].get<float>()), ymax = std::max(ymax, q[1].get<float>());
  }
  auto toS = [&](float x, float y) { return ImVec2(p0.x + (x - xmin) / (xmax - xmin) * w, p0.y + h - (y - ymin) / (ymax - ymin) * h); };
  auto fromS = [&](ImVec2 s) { return ImVec2(xmin + (s.x - p0.x) / w * (xmax - xmin), ymin + (p0.y + h - s.y) / h * (ymax - ymin)); };
  for (size_t i = 1; i < pts.size(); i++)
    dl->AddLine(toS(pts[i - 1][0].get<float>(), pts[i - 1][1].get<float>()), toS(pts[i][0].get<float>(), pts[i][1].get<float>()), IM_COL32(120, 190, 255, 255), 2);
  static int dragging = -1;
  static ImGuiID dragOwner = 0;
  ImGuiID me = ImGui::GetID("curve");
  ImVec2 m = ImGui::GetMousePos();
  int hit = -1;
  for (size_t i = 0; i < pts.size(); i++) {
    ImVec2 s = toS(pts[i][0].get<float>(), pts[i][1].get<float>());
    bool on = std::abs(s.x - m.x) < 6 && std::abs(s.y - m.y) < 6;
    if (on) hit = (int)i;
    dl->AddCircleFilled(s, on || (dragging == (int)i && dragOwner == me) ? 5.5f : 4, IM_COL32(255, 210, 120, 255));
  }
  if (hov && hit >= 0 && ImGui::IsMouseClicked(0)) {
    editorPushUndo(label);
    dragging = hit;
    dragOwner = me;
  }
  if (dragging >= 0 && dragOwner == me) {
    if (ImGui::IsMouseDown(0) && dragging < (int)pts.size()) {
      ImVec2 v = fromS(ImVec2(std::clamp(m.x, p0.x, p0.x + w), std::clamp(m.y, p0.y, p0.y + h)));
      pts[dragging] = json::array({v.x, v.y});
      changed = true;
    } else dragging = -1;
  }
  if (hov && hit < 0 && ImGui::IsMouseDoubleClicked(0)) {
    editorPushUndo(label);
    ImVec2 v = fromS(m);
    pts.push_back(json::array({v.x, v.y}));
    changed = true;
  }
  if (hov && hit >= 0 && ImGui::IsMouseClicked(1) && pts.size() > 2) {
    editorPushUndo(label);
    pts.erase(pts.begin() + hit);
    changed = true;
  }
  if (changed) std::sort(pts.begin(), pts.end(), [](const json& a, const json& b) { return a[0].get<float>() < b[0].get<float>(); });
  if (hov) ImGui::SetTooltip("drag a point; double-click adds one; right-click a point removes it");
  ImGui::PopID();
  return changed;
}

// one JSON value as a widget (by spec type, else inferred)
bool editJsonValue(const char* label, json& v, const PropSpec* spec) {
  std::string type = spec && !spec->type.empty() ? spec->type : inferType(label, spec && !spec->def.is_null() ? spec->def : v);
  float mn = spec ? spec->min : 0, mx = spec ? spec->max : 0;
  bool ch = false;
  if (type == "bool") {
    bool b = v.is_boolean() ? v.get<bool>() : v.is_number() && v.get<double>() != 0;
    if ((ch = ImGui::Checkbox(label, &b))) v = b;
  } else if (type == "int") {
    int i = v.is_number() ? v.get<int>() : 0;
    ch = mx > mn ? ImGui::SliderInt(label, &i, (int)mn, (int)mx) : ImGui::DragInt(label, &i);
    if (ch) v = i;
  } else if (type == "float") {
    float f = v.is_number() ? v.get<float>() : 0;
    ch = mx > mn ? ImGui::SliderFloat(label, &f, mn, mx) : ImGui::DragFloat(label, &f, std::max(0.01f, std::abs(f) * 0.01f));
    if (ch) v = f;
  } else if (type == "string") {
    std::string s = v.is_string() ? v.get<std::string>() : v.dump();
    if ((ch = ImGui::InputText(label, &s, ImGuiInputTextFlags_EnterReturnsTrue))) v = s;
  } else if (type == "vec3") {
    float f[3] = {0, 0, 0};
    for (int i = 0; i < 3 && v.is_array() && i < (int)v.size(); i++) f[i] = v[i].get<float>();
    if ((ch = ImGui::DragFloat3(label, f, 0.05f))) v = json::array({f[0], f[1], f[2]});
  } else if (type == "color") {
    float f[4] = {1, 1, 1, 1};
    size_t n = v.is_array() ? std::min<size_t>(v.size(), 4) : 0;
    for (size_t i = 0; i < n; i++) f[i] = v[i].get<float>();
    ch = n == 4 ? ImGui::ColorEdit4(label, f, ImGuiColorEditFlags_Float) : ImGui::ColorEdit3(label, f, ImGuiColorEditFlags_Float);
    if (ch) v = n == 4 ? json::array({f[0], f[1], f[2], f[3]}) : json::array({f[0], f[1], f[2]});
  } else if (type == "enum") {
    std::string cur = v.is_string() ? v.get<std::string>() : v.dump();
    if (ImGui::BeginCombo(label, cur.c_str())) {
      for (auto& o : spec ? spec->options : std::vector<std::string>{})
        if (ImGui::Selectable(o.c_str(), o == cur)) {
          editorPushUndo(label);
          v = o;
          ch = true;
        }
      ImGui::EndCombo();
    }
  } else if (type.rfind("asset", 0) == 0) {
    std::string s = v.is_string() ? v.get<std::string>() : "";
    if ((ch = assetPicker(label, s, type.size() > 6 ? type.substr(6) : "any"))) v = s;
    return ch;
  } else if (type == "entity") {
    u32 id = v.is_number() ? v.get<u32>() : 0;
    if ((ch = entityPicker(label, id, false, nullptr))) v = id;
    return ch;
  } else if (type == "curve") {
    return curveEditor(label, v, mn, mx);
  } else if (type == "list") {
    if (!v.is_array()) v = json::array();
    if (ImGui::TreeNodeEx(label, ImGuiTreeNodeFlags_DefaultOpen, "%s (%d)", label, (int)v.size())) {
      PropSpec item;
      if (spec && spec->def.is_array() && !spec->def.empty()) item.def = spec->def[0];
      else if (!v.empty()) item.def = v[0];
      int remove = -1;
      for (size_t i = 0; i < v.size(); i++) {
        ImGui::PushID((int)i);
        ImGui::SetNextItemWidth(ImGui::CalcItemWidth() - 30);
        ch |= editJsonValue(strf("[%d]", (int)i).c_str(), v[i], item.def.is_null() ? nullptr : &item);
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove = (int)i;
        ImGui::PopID();
      }
      if (remove >= 0) {
        editorPushUndo(label);
        v.erase(v.begin() + remove);
        ch = true;
      }
      if (ImGui::SmallButton("+ Add")) {
        editorPushUndo(label);
        v.push_back(!v.empty() ? v.back() : item.def.is_null() ? json(0.0) : item.def);
        ch = true;
      }
      ImGui::TreePop();
    }
    return ch;
  } else {   // anything else: as JSON text
    std::string s = v.dump();
    if (ImGui::InputText(label, &s, ImGuiInputTextFlags_EnterReturnsTrue)) {
      try {
        v = json::parse(s);
        ch = true;
      } catch (...) {
        toast(std::string(label) + ": not valid JSON", 2);
      }
    }
  }
  if (ImGui::IsItemActivated()) editorPushUndo(label);
  return ch;
}

// ---- the Script section ------------------------------------------------------------------------------------------------
std::vector<PropSpec> behaviourProps(const std::string& name) {
  if (name.rfind("lua:", 0) == 0) {   // a Luau script's declared props (cached until the file changes)
    static std::unordered_map<std::string, std::pair<i64, std::vector<PropSpec>>> cache;
    std::string rel = name.substr(4);
    std::string abs = fileExists(paths::projectFile(rel)) ? paths::projectFile(rel) : paths::root() + "/" + rel;
    i64 mt = fileMTime(abs);
    auto it = cache.find(name);
    if (it != cache.end() && it->second.first == mt) return it->second.second;
    auto specs = script::declaredProps(rel);
    cache[name] = {mt, specs};
    return specs;
  }
  const Behaviour* b = findBehaviour(name);
  return b ? b->props : std::vector<PropSpec>{};
}

static std::vector<std::string> luaScripts() {
  std::vector<std::string> r;
  for (auto& f : projectAssets())
    if ((f.ends_with(".lua") || f.ends_with(".luau")) && f.find("/scripts/") != std::string::npos) {
      std::string rel = f.rfind(paths::project() + "/", 0) == 0 ? f.substr(paths::project().size() + 1) : f;
      r.push_back("lua:" + rel);
    }
  return r;
}

// write one prop on this Script (and the other selected entities running the same behaviour); a running Luau script
// gets it through script.props so its live `self.props` changes too
static void setProp(Entity* e, Script* s, const std::string& key, const json& v, bool erase) {
  Engine& en = engine();
  std::vector<std::pair<Entity*, Script*>> targets{{e, s}};
  for (u32 id : E.selection)
    if (Entity* o = en.scene.get(id); o && o != e)
      if (Script* os = o->get<Script>(); os && os->behaviour == s->behaviour) targets.push_back({o, os});
  for (auto& [te, ts] : targets) {
    if (!ts->props.is_object()) ts->props = json::object();
    if (en.playing() && ts->behaviour.rfind("lua:", 0) == 0) runCommand(strf("script.props %u %s %s", te->id, key.c_str(), (erase ? json() : v).dump().c_str()));
    if (erase) ts->props.erase(key);
    else ts->props[key] = v;
  }
}

void scriptSection(Entity* e, Script* s, bool multi, const std::string& filter) {
  Engine& en = engine();
  const Behaviour* b = findBehaviour(s->behaviour);
  // the behaviour
  std::string cur = s->behaviour.empty() ? "(none)" : s->behaviour;
  if (!b && !s->behaviour.empty()) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.55f, 0.45f, 1));
  else ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_Text]);
  bool open = ImGui::BeginCombo("Behaviour", cur.c_str(), ImGuiComboFlags_HeightLarge);
  ImGui::PopStyleColor();
  if (ImGui::IsItemHovered() && !open) ImGui::SetTooltip("What this entity does: a C++ behaviour (engine or game code) or a Luau script");
  if (open) {
    auto pick = [&](const std::string& name, const std::string& help) {
      if (ImGui::Selectable(name.c_str(), name == s->behaviour)) {
        editorPushUndo("behaviour");
        for (u32 id : E.selection)
          if (Entity* o = en.scene.get(id))
            if (Script* os = o->get<Script>()) os->behaviour = name;
        s->behaviour = name;
      }
      if (ImGui::IsItemHovered() && !help.empty()) ImGui::SetTooltip("%s", help.c_str());
    };
    ImGui::SeparatorText("Behaviours (C++)");
    for (auto& x : behaviours()) pick(x.name, x.help);
    ImGui::SeparatorText("Scripts (Luau)");
    for (auto& l : luaScripts()) pick(l, "");
    ImGui::EndCombo();
  }
  if (b && !b->help.empty() && filter.empty()) ImGui::TextWrapped("%s", b->help.c_str());
  if (!b && !s->behaviour.empty()) ImGui::TextColored(ImVec4(1, 0.6f, 0.45f, 1), "Not found: build the game code (F7), or check the script's path.");
  if (multi) ImGui::TextDisabled("edits apply to every selected entity running %s", s->behaviour.c_str());
  // its settings
  auto specs = behaviourProps(s->behaviour);
  if (!s->props.is_object()) s->props = json::object();
  std::string group;
  for (auto& sp : specs) {
    if (!filter.empty() && fuzzyScore(filter, sp.name) < 0 && fuzzyScore(filter, sp.tip) < 0) continue;
    if (sp.group != group) {
      group = sp.group;
      if (!group.empty()) ImGui::SeparatorText(group.c_str());
    }
    ImGui::PushID(sp.name.c_str());
    bool has = s->props.contains(sp.name);
    json v = has ? s->props[sp.name] : sp.def;
    if (editJsonValue(sp.name.c_str(), v, &sp)) setProp(e, s, sp.name, v, false);
    if (!sp.tip.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", sp.tip.c_str());
    if (has && s->props[sp.name] != sp.def && resetButton("reset", ("Back to the default: " + sp.def.dump()).c_str())) {
      editorPushUndo(("reset " + sp.name).c_str());
      setProp(e, s, sp.name, sp.def, true);
    }
    ImGui::PopID();
  }
  // values the behaviour did not declare (its state, or settings it reads without declaring them)
  std::vector<std::string> extra;
  for (auto& [k, v] : s->props.items())
    if (std::none_of(specs.begin(), specs.end(), [&](const PropSpec& p) { return p.name == k; })) extra.push_back(k);
  if (!extra.empty() && filter.empty() && ImGui::TreeNode("other", "Other values (%d)", (int)extra.size())) {
    for (auto& k : extra) {
      ImGui::PushID(k.c_str());
      json v = s->props[k];
      if (editJsonValue(k.c_str(), v, nullptr)) setProp(e, s, k, v, false);
      ImGui::SameLine();
      if (ImGui::SmallButton("x")) {
        editorPushUndo(("remove " + k).c_str());
        setProp(e, s, k, json(), true);
      }
      ImGui::PopID();
    }
    ImGui::TreePop();
  }
  if (specs.empty() && s->props.empty() && filter.empty()) ImGui::TextDisabled("(no settings)");
  // everything as JSON (for what the widgets cannot show)
  static u32 jsonFor = 0;
  static std::string text;
  if (filter.empty()) {
    bool asJson = jsonFor == e->id;
    if (ImGui::Checkbox("Edit as JSON", &asJson)) {
      jsonFor = asJson ? e->id : 0;
      text = s->props.dump(2);
    }
    if (jsonFor == e->id) {
      ImGui::PushFont(en.monoFont);
      ImGui::InputTextMultiline("##propsjson", &text, ImVec2(-1, 110));
      ImGui::PopFont();
      if (ImGui::Button("Apply")) {
        try {
          json j = json::parse(text);
          if (!j.is_object()) throw std::runtime_error("not an object");
          editorPushUndo("script props");
          std::vector<std::string> gone;
          for (auto& [k, v] : s->props.items())
            if (!j.contains(k)) gone.push_back(k);
          for (auto& [k, v] : j.items()) setProp(e, s, k, v, false);
          for (auto& k : gone) setProp(e, s, k, json(), true);
        } catch (std::exception& ex) {
          toast(std::string("props: ") + ex.what(), 2);
        }
      }
    }
  }
}

}  // namespace kosmos
