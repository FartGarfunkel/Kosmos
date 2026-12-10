// editor_materials.cpp: the material editor (materials.h). Under a MeshRenderer in the Inspector: its material asset
// (new from a template, open its shader, its status and compile errors) and one control per shader parameter, made
// from the surface file's uniforms (sliders for "[lo, hi]", colour pickers, texture slots). Editing a value shows at
// once and is saved to the .material.json when the control lets go (one undo step, the file included).
// Commands: material.new, material.info, material.set, material.templates.
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include "editor_internal.h"
#include "graphics.h"
#include "materials.h"

namespace kosmos {
void editorUndoFile(const std::string& absPath, const std::string& before, const std::string& after);   // editor_undo.cpp
std::string assetRefPath(const std::string& abs);   // editor_fields.cpp

namespace {
std::string fileText(const std::string& abs) {
  std::string s;
  readFile(abs, s);
  return s;
}
std::string g_before;   // the material file when a drag began

// the edit's end: save, one undo step (the file before / after)
void commit(u32 h, const std::string& what) {
  const matassets::Info* mi = matassets::info(h);
  if (!mi) return;
  std::string before = g_before.empty() ? fileText(mi->abs) : g_before;
  editorPushUndo(("material " + what).c_str());
  matassets::save(h);
  editorUndoFile(mi->abs, before, fileText(mi->abs));
  g_before.clear();
}

void newMaterialPopup(Scene& sc, Entity* e, MeshRenderer* mr) {
  static std::string name;
  static int templ = 0;
  if (ImGui::IsWindowAppearing()) name = e->name.empty() ? "material" : e->name;
  ImGui::TextUnformatted("A material asset: a surface shader + its parameters,");
  ImGui::TextUnformatted("shared by every model that uses it.");
  ImGui::SetNextItemWidth(220);
  ImGui::InputText("name", &name);
  auto ts = matassets::templates();
  ImGui::SetNextItemWidth(220);
  if (ImGui::BeginCombo("template", ts[templ].substr(0, ts[templ].find(':')).c_str())) {
    for (int i = 0; i < (int)ts.size(); i++)
      if (ImGui::Selectable(ts[i].c_str(), i == templ)) templ = i;
    ImGui::EndCombo();
  }
  ImGui::TextDisabled("materials/%s.material.json + .surface.glsl", name.c_str());
  if (ImGui::Button("Create") && !name.empty()) {
    std::string out;
    std::string t = ts[templ].substr(0, ts[templ].find(':'));
    if (matassets::create(name, t, out)) {
      editorPushUndo("set material");
      mr->material = assetRefPath(out);
      (void)sc;
      ImGui::CloseCurrentPopup();
    } else toast("Could not make materials/" + name, 2);
  }
  ImGui::SameLine();
  if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
}

// one parameter's control; returns true when the edit ended (save it)
bool paramControl(u32 h, const matassets::Param& q, const json& cur, bool& live) {
  bool done = false;
  json v = cur;
  const char* n = q.name.c_str();
  auto edges = [&] {
    if (ImGui::IsItemActivated()) g_before = fileText(matassets::info(h)->abs);
    if (ImGui::IsItemDeactivatedAfterEdit()) done = true;
  };
  if (q.type == "float") {
    float f = v.is_number() ? v.get<float>() : 0;
    bool ch = q.hi > q.lo ? ImGui::SliderFloat(n, &f, q.lo, q.hi) : ImGui::DragFloat(n, &f, 0.01f);
    edges();
    if (ch) v = f, live = true;
  } else if (q.type == "int") {
    int i = v.is_number() ? v.get<int>() : 0;
    bool ch = q.hi > q.lo ? ImGui::SliderInt(n, &i, (int)q.lo, (int)q.hi) : ImGui::DragInt(n, &i);
    edges();
    if (ch) v = i, live = true;
  } else if (q.type == "bool") {
    bool b = v.is_boolean() ? v.get<bool>() : v.is_number() && v.get<double>() != 0;
    if (ImGui::Checkbox(n, &b)) {
      g_before.clear();
      v = b, live = done = true;
    }
  } else if (q.type == "sampler2D") {
    std::string s = v.is_string() ? v.get<std::string>() : "";
    if (assetPicker(n, s, "texture")) {
      g_before.clear();
      v = s, live = done = true;
    }
  } else {
    int k = q.type == "vec2" ? 2 : q.type == "vec3" ? 3 : 4;
    float a[4] = {0, 0, 0, 1};
    for (int i = 0; i < k; i++) a[i] = v.is_array() && (int)v.size() > i ? v[i].get<float>() : 0;
    bool ch = q.color && k == 3   ? ImGui::ColorEdit3(n, a, ImGuiColorEditFlags_Float)
              : q.color && k == 4 ? ImGui::ColorEdit4(n, a, ImGuiColorEditFlags_Float)
              : k == 2            ? ImGui::DragFloat2(n, a, 0.01f)
              : k == 3            ? ImGui::DragFloat3(n, a, 0.01f)
                                  : ImGui::DragFloat4(n, a, 0.01f);
    edges();
    if (ch) {
      v = json::array();
      for (int i = 0; i < k; i++) v.push_back(a[i]);
      live = true;
    }
  }
  if (!q.help.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", q.help.c_str());
  if (v != cur) matassets::setParam(h, q.name, v, false);
  return done;
}
}  // namespace

// the Inspector, under a MeshRenderer's fields (editor_panels.cpp)
void materialInspector(Scene& sc, Entity* e, MeshRenderer* mr) {
  ImGui::PushID("material");
  if (mr->material.empty()) {
    if (ImGui::SmallButton("New material...")) ImGui::OpenPopup("newmat");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("A material asset with its own surface shader (GLSL) and parameters, for this model and others");
    if (ImGui::BeginPopup("newmat")) {
      newMaterialPopup(sc, e, mr);
      ImGui::EndPopup();
    }
    ImGui::PopID();
    return;
  }
  u32 h = matassets::handle(mr->material);
  const matassets::Info* mi = matassets::info(h);
  if (!mi) {
    ImGui::PopID();
    return;
  }
  ImGui::SeparatorText("Material");
  if (!mi->error.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", mi->error.c_str());
  else if (mi->shader.empty()) ImGui::TextDisabled("no shader: the standard material");
  else ImGui::TextDisabled("%s  %s", mi->shader.c_str(), mi->compiled ? "(compiled)" : "(compiling)");
  if (!mi->shaderAbs.empty()) {
    if (ImGui::SmallButton("Edit shader")) openDoc(mi->shaderAbs);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open %s in the Code panel: saving recompiles it", mi->shader.c_str());
    ImGui::SameLine();
  }
  if (ImGui::SmallButton("Edit file")) openDoc(mi->abs);
  ImGui::SameLine();
  if (ImGui::SmallButton("New...")) ImGui::OpenPopup("newmat");
  if (ImGui::BeginPopup("newmat")) {
    newMaterialPopup(sc, e, mr);
    ImGui::EndPopup();
  }
  std::vector<matassets::Param> params = mi->params;   // (a copy: an edit may reload the material)
  for (auto& q : params) {
    ImGui::PushID(q.name.c_str());
    json cur = mi->values.contains(q.name) ? mi->values[q.name] : q.def;
    bool own = mi->values.contains(q.name) && mi->values[q.name] != q.def;
    bool live = false;
    if (paramControl(h, q, cur, live)) commit(h, q.name);
    if (own && resetButton("reset", ("Back to the shader's default: " + q.def.dump()).c_str())) {
      g_before.clear();
      matassets::setParam(h, q.name, q.def, false);
      commit(h, q.name);
    }
    ImGui::PopID();
    mi = matassets::info(h);
  }
  if (params.empty() && !mi->shader.empty() && mi->error.empty()) ImGui::TextDisabled("(its shader has no uniforms: no parameters)");
  ImGui::PopID();
}

void registerMaterialCommands() {
  auto pathArg = [](const std::string& s) -> std::string {   // a material path, or an entity with a MeshRenderer
    if (s.ends_with(".material.json")) return s;
    Scene& sc = engine().scene;
    Entity* e = !s.empty() && std::all_of(s.begin(), s.end(), ::isdigit) ? sc.get((u32)std::stoul(s)) : sc.find(s);
    MeshRenderer* mr = e ? e->get<MeshRenderer>() : nullptr;
    if (mr) return mr->material;
    std::string p = "materials/" + s + ".material.json";
    return fileExists(paths::projectFile(p)) ? assetRefPath(paths::projectFile(p)) : s;
  };
  auto infoJson = [](u32 h) {
    const matassets::Info* mi = matassets::info(h);
    if (!mi) return json{{"error", "no material"}};
    json ps = json::array();
    for (auto& q : mi->params)
      ps.push_back(json{{"name", q.name}, {"type", q.type}, {"default", q.def}, {"value", mi->values.contains(q.name) ? mi->values[q.name] : q.def},
                        {"range", json::array({q.lo, q.hi})}, {"colour", q.color}, {"help", q.help}});
    return json{{"path", mi->path}, {"file", mi->abs}, {"shader", mi->shader}, {"shaderFile", mi->shaderAbs}, {"compiled", mi->compiled},
                {"error", mi->error}, {"alphaClip", mi->alphaClip}, {"blend", mi->blend}, {"params", ps}};
  };
  registerCommand("material.templates", "material.templates: the surface shaders material.new can start from", [](auto&) {
    return json(matassets::templates());
  });
  registerCommand("material.new", "material.new <name> [template] [entity]: materials/<name>.material.json + its surface shader (GLSL) from a "
                                  "template (basic, dissolve, stripes); with an entity, its MeshRenderer uses it",
                  [infoJson](auto& a) {
    if (a.size() < 2) return json{{"error", "material.new <name> [template] [entity]"}};
    std::string out;
    if (!matassets::create(a[1], a.size() > 2 ? a[2] : "basic", out)) return json{{"error", "could not make materials/" + a[1]}};
    std::string ref = assetRefPath(out);
    if (a.size() > 3) {
      Scene& sc = engine().scene;
      Entity* e = std::all_of(a[3].begin(), a[3].end(), ::isdigit) ? sc.get((u32)std::stoul(a[3])) : sc.find(a[3]);
      MeshRenderer* mr = e ? e->get<MeshRenderer>() : nullptr;
      if (!mr) return json{{"error", "no MeshRenderer on " + a[3]}, {"path", ref}};
      editorPushUndo("set material");
      mr->material = ref;
    }
    u32 h = matassets::handle(ref);
    matassets::program(h);   // (compiled now: the reply says whether it works)
    json j = infoJson(h);
    j["_deferFrames"] = 3;
    return j;
  });
  registerCommand("material.info", "material.info <material path | entity | name>: its shader, compile state, parameters and values",
                  [pathArg, infoJson](auto& a) {
    if (a.size() < 2) return json{{"error", "material.info <path|entity>"}};
    std::string p = pathArg(a[1]);
    if (p.empty()) return json{{"error", "no material"}};
    u32 h = matassets::handle(p);
    matassets::program(h);   // (compile it now if nothing drew it yet)
    return infoJson(h);
  });
  registerCommand("material.set", "material.set <material|entity> <param> <value (JSON)>: a parameter's value, saved to the file (undoable)",
                  [pathArg, infoJson](auto& a) {
    if (a.size() < 4) return json{{"error", "material.set <material|entity> <param> <value>"}};
    std::string p = pathArg(a[1]);
    u32 h = matassets::handle(p);
    if (!h) return json{{"error", "no material"}};
    json v = json::parse(a[3], nullptr, false);
    if (v.is_discarded()) v = a[3];
    g_before.clear();
    matassets::setParam(h, a[2], v, false);
    commit(h, a[2]);
    return json{{"set", a[2]}, {"value", v}, {"_deferFrames", 2}};
  });
}

}  // namespace kosmos
