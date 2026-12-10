// editor_panels.cpp: Hierarchy (multi-select with Ctrl/Shift, inline rename, filter, drag to reparent), Inspector
// (one entity, or the fields several entities share: an edit applies to all of them, mixed values are marked; a
// filter box; reset to default; behaviour settings as widgets (editor_fields.cpp); the MeshRenderer's material
// overrides), Tools, Universe, Console, Stats, Render.
#include <SDL.h>
#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>

#include "editor_internal.h"
#include "prefabs.h"
#include "graphics.h"
#include "twod.h"

namespace kosmos {

static void mixedMark() {   // a small dot left of the last item: the selected entities disagree on this value
  ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(a.x - 5, (a.y + b.y) * 0.5f), 2.5f, IM_COL32(255, 170, 60, 255));
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("the selected entities have different values (an edit sets them all)");
}

// an edit on the active entity -> the same field on every other selected entity (vectors: only the parts that changed)
static void applyToOthers(const std::string& comp, const Field& f, const json& before, const json& after) {
  Scene& sc = engine().scene;
  for (u32 id : E.selection) {
    if (id == E.selected) continue;
    Entity* o = sc.get(id);
    Component* oc = o ? o->get(comp) : nullptr;
    if (!oc) continue;
    json v = after;
    if (before.is_array() && after.is_array() && before.size() == after.size()) {
      v = fieldGet(oc, f);
      for (size_t i = 0; i < after.size() && i < v.size(); i++)
        if (after[i] != before[i]) v[i] = after[i];
    }
    if (fieldSet(oc, f, v)) oc->onEdited(sc, f);
  }
}

// ---- Hierarchy ------------------------------------------------------------------------------------------------------
static std::vector<u32> g_order, g_orderPrev;   // visible rows this frame / last frame (Shift range selection)
static u32 g_anchor = 0;
static std::string g_hFilter;

void startRename(u32 id) {
  Entity* e = engine().scene.get(id);
  if (!e) return;
  E.renaming = id;
  E.renameBuf = e->name;
  E.renameFocus = true;
  E.showHierarchy = true;
}

static void clickSelect(u32 id) {
  ImGuiIO& io = ImGui::GetIO();
  if (io.KeyShift && g_anchor) {   // a range in the rows as they are shown
    auto a = std::find(g_orderPrev.begin(), g_orderPrev.end(), g_anchor), b = std::find(g_orderPrev.begin(), g_orderPrev.end(), id);
    if (a != g_orderPrev.end() && b != g_orderPrev.end()) {
      if (a > b) std::swap(a, b);
      std::vector<u32> ids = io.KeyCtrl ? E.selection : std::vector<u32>{};
      for (auto it = a; it <= b; ++it)
        if (std::find(ids.begin(), ids.end(), *it) == ids.end()) ids.push_back(*it);
      std::erase(ids, id);
      ids.push_back(id);
      selectSet(ids);
      return;
    }
  }
  if (io.KeyCtrl) selectToggle(id);
  else selectOnly(id);
  g_anchor = id;
}

static void entityContextMenu(Entity* e) {
  Scene& sc = engine().scene;
  u32 id = e->id;
  if (!isSelected(id)) selectOnly(id);
  ImGui::TextDisabled("%s", E.selection.size() > 1 ? strf("%d entities", (int)E.selection.size()).c_str() : e->name.c_str());
  if (ImGui::MenuItem("Frame (F)")) frameSelection();
  if (ImGui::MenuItem("Rename (F2)")) startRename(id);
  if (ImGui::MenuItem("New child entity")) {
    editorPushUndo("create");
    selectOnly(sc.create("Entity", id)->id);
  }
  if (ImGui::BeginMenu("Create child")) {
    createMenuItems(nullptr, 0, id);
    ImGui::EndMenu();
  }
  ImGui::Separator();
  if (ImGui::MenuItem("Copy", "Ctrl+C")) clipboardCopy(false);
  if (ImGui::MenuItem("Cut", "Ctrl+X")) clipboardCopy(true);
  if (ImGui::MenuItem("Paste", "Ctrl+V")) clipboardPaste("");
  if (ImGui::MenuItem("Duplicate", "Ctrl+D")) duplicateSelection();
  if (ImGui::MenuItem("Drop to surface", "End")) dropToSurface(selectionRoots());
  if (ImGui::MenuItem("Unparent")) {
    editorPushUndo("unparent");
    for (u32 r : selectionRoots()) sc.setParent(r, 0, true);
  }
  ImGui::Separator();
  if (ImGui::MenuItem("Save as prefab")) {
    if (savePrefab(id, e->name)) toast("Prefab saved: prefabs/" + e->name + ".prefab.json", 1);
  }
  if (ImGui::MenuItem("Delete", "Del")) deleteSelection();
}

static void hierarchyNode(u32 id) {
  Scene& sc = engine().scene;
  Entity* e = sc.get(id);
  if (!e) return;
  g_order.push_back(id);
  ImGuiTreeNodeFlags fl = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen |
                          ImGuiTreeNodeFlags_OpenOnDoubleClick;
  if (e->children.empty()) fl |= ImGuiTreeNodeFlags_Leaf;
  if (isSelected(id)) fl |= ImGuiTreeNodeFlags_Selected;
  bool open;
  if (E.renaming == id) {   // inline rename: Enter keeps it, Esc or clicking away drops it
    open = ImGui::TreeNodeEx((void*)(uintptr_t)id, fl | ImGuiTreeNodeFlags_AllowOverlap, "%s", entityIcon(*e));
    ImGui::SameLine();
    if (E.renameFocus) {
      ImGui::SetKeyboardFocusHere();
      E.renameFocus = false;
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputText("##rename", &E.renameBuf, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
      if (!E.renameBuf.empty() && E.renameBuf != e->name) {
        editorPushUndo("rename");
        e->name = E.renameBuf;
        sc.revision++;
      }
      E.renaming = 0;
    } else if (ImGui::IsItemDeactivated() || ImGui::IsKeyPressed(ImGuiKey_Escape)) E.renaming = 0;
  } else {
    open = ImGui::TreeNodeEx((void*)(uintptr_t)id, fl, "%s%s%s", entityIcon(*e), e->name.c_str(), e->enabled ? "" : "  (off)");
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) clickSelect(id);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) focusOn(id);
  }
  if (ImGui::BeginDragDropSource()) {   // drags the selection when the row is part of it
    if (!isSelected(id)) selectOnly(id);
    std::vector<u32> roots = selectionRoots();
    ImGui::SetDragDropPayload("ENTS", roots.data(), roots.size() * sizeof(u32));
    ImGui::Text("%s", roots.size() > 1 ? strf("%d entities", (int)roots.size()).c_str() : e->name.c_str());
    ImGui::EndDragDropSource();
  }
  if (ImGui::BeginDragDropTarget()) {
    if (auto* pl = ImGui::AcceptDragDropPayload("ENTS")) {
      editorPushUndo("reparent");
      for (size_t i = 0; i < pl->DataSize / sizeof(u32); i++) sc.setParent(((const u32*)pl->Data)[i], id, true);
    }
    ImGui::EndDragDropTarget();
  }
  if (ImGui::BeginPopupContextItem()) {
    entityContextMenu(e);
    ImGui::EndPopup();
  }
  if (open) {
    auto kids = e->children;
    for (u32 k : kids) hierarchyNode(k);
    ImGui::TreePop();
  }
}

void panelHierarchy() {
  if (!E.showHierarchy) return;
  if (ImGui::Begin("Hierarchy", &E.showHierarchy)) {
    Scene& sc = engine().scene;
    ImGui::TextDisabled("%s%s  (%d)%s", sc.name.c_str(), sceneDirty() ? " *" : "", (int)sc.entities().size(),
                        E.selection.size() > 1 ? strf("  %d selected", (int)E.selection.size()).c_str() : "");
    if (ImGui::Button("+ Entity")) {
      editorPushUndo("create");
      selectOnly(sc.create("Entity")->id);
      startRename(E.selected);
    }
    ImGui::SameLine();
    if (ImGui::Button("+ Create")) ImGui::OpenPopup("hcreate");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Add a ready-made object where the camera looks (also the Create menu, or right-click the view)");
    if (ImGui::BeginPopup("hcreate")) {
      createMenuItems(nullptr, 0, 0);
      ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##hfilter", "filter (fuzzy; #tag)", &g_hFilter);
    ImGui::Separator();
    g_orderPrev.swap(g_order);
    g_order.clear();
    ImGui::BeginChild("tree");
    if (!g_hFilter.empty()) {   // a flat list of matches, best first
      std::vector<std::pair<int, u32>> hits;
      for (auto& [id, e] : sc.entities())
        if (g_hFilter[0] == '#') {   // (parity1) "#enemy": entities tagged enemy (a tag starting with it)
          for (auto& t : e->tags)
            if (t.rfind(g_hFilter.substr(1), 0) == 0) {
              hits.push_back({0, id});
              break;
            }
        } else if (int s = fuzzyScore(g_hFilter, e->name); s >= 0) hits.push_back({-s, id});
      std::sort(hits.begin(), hits.end());
      for (auto& [s, id] : hits) {
        Entity* e = sc.get(id);
        g_order.push_back(id);
        if (ImGui::Selectable(strf("%s%s  #%u##%u", entityIcon(*e), e->name.c_str(), id, id).c_str(), isSelected(id))) clickSelect(id);
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) focusOn(id);
        if (ImGui::BeginPopupContextItem()) {
          entityContextMenu(e);
          ImGui::EndPopup();
        }
      }
    } else
      for (u32 r : sc.roots()) hierarchyNode(r);
    ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, std::max(40.0f, ImGui::GetContentRegionAvail().y)));
    if (ImGui::IsItemClicked() && !ImGui::GetIO().KeyCtrl) selectOnly(0);   // empty space: clear the selection
    if (ImGui::BeginPopupContextItem("hempty")) {   // right-click on empty space: add something
      createMenuItems(nullptr, 0, 0);
      ImGui::Separator();
      if (ImGui::MenuItem("Empty entity")) {
        editorPushUndo("create");
        selectOnly(sc.create("Entity")->id);
      }
      if (ImGui::MenuItem("Paste", "Ctrl+V")) clipboardPaste("");
      ImGui::EndPopup();
    }
    if (ImGui::BeginDragDropTarget()) {
      if (auto* pl = ImGui::AcceptDragDropPayload("ENTS")) {
        editorPushUndo("reparent");
        for (size_t i = 0; i < pl->DataSize / sizeof(u32); i++) sc.setParent(((const u32*)pl->Data)[i], 0, true);
      }
      ImGui::EndDragDropTarget();
    }
    ImGui::EndChild();
  }
  ImGui::End();
}

// ---- Inspector ------------------------------------------------------------------------------------------------------
static void transformSection(Entity* e, bool multi) {
  Scene& sc = engine().scene;
  dvec3 pos = e->pos;
  vec3 eul = glm::degrees(glm::eulerAngles(quat(e->rot)));
  vec3 eul0 = eul, scl0 = e->scale;
  bool mixP = false, mixR = false, mixS = false;
  if (multi)
    for (u32 id : E.selection)
      if (Entity* o = sc.get(id); o && o != e) {
        mixP |= o->pos != e->pos;
        mixR |= o->rot != e->rot;
        mixS |= o->scale != e->scale;
      }
  auto ovBegin = [&](const char* what) {   // a value this prefab instance overrides: blue, with a bar
    bool ov = !multi && prefabs::isOverridden(sc, e->id, what);
    if (ov) {
      ImVec2 p = ImGui::GetCursorScreenPos();
      ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x - 6, p.y), ImVec2(p.x - 3, p.y + ImGui::GetFrameHeight()), IM_COL32(90, 170, 255, 255));
      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.82f, 1, 1));
    }
    return ov;
  };
  auto ovEnd = [&](bool ov, const char* what) {
    if (ov) ImGui::PopStyleColor();
    if (!multi) prefabs::fieldMenu(sc, e->id, what);
  };
  bool ovP = ovBegin("pos");
  if (ImGui::DragScalarN("Position", ImGuiDataType_Double, &e->pos.x, 3, 0.05f, nullptr, nullptr, "%.3f") && multi)
    for (u32 id : E.selection)
      if (Entity* o = sc.get(id); o && o != e)
        for (int i = 0; i < 3; i++)
          if (e->pos[i] != pos[i]) o->pos[i] = e->pos[i];
  if (ImGui::IsItemActivated()) editorPushUndo("move");
  ovEnd(ovP, "pos");
  if (mixP) mixedMark();
  bool ovR = ovBegin("rot");
  if (ImGui::DragFloat3("Rotation", &eul.x, 0.5f)) {
    e->rot = dquat(glm::radians(eul));
    if (multi)
      for (u32 id : E.selection)
        if (Entity* o = sc.get(id); o && o != e) {
          vec3 oe = glm::degrees(glm::eulerAngles(quat(o->rot)));
          for (int i = 0; i < 3; i++)
            if (eul[i] != eul0[i]) oe[i] = eul[i];
          o->rot = dquat(glm::radians(oe));
        }
  }
  if (ImGui::IsItemActivated()) editorPushUndo("rotate");
  ovEnd(ovR, "rot");
  if (mixR) mixedMark();
  bool ovS = ovBegin("scale");
  if (ImGui::DragFloat3("Scale", &e->scale.x, 0.01f) && multi)
    for (u32 id : E.selection)
      if (Entity* o = sc.get(id); o && o != e)
        for (int i = 0; i < 3; i++)
          if (e->scale[i] != scl0[i]) o->scale[i] = e->scale[i];
  if (ImGui::IsItemActivated()) editorPushUndo("scale");
  ovEnd(ovS, "scale");
  if (mixS) mixedMark();
  WorldXf w = sc.world(e);
  ImGui::TextDisabled("world %.1f %.1f %.1f  |  parent #%u", w.pos.x, w.pos.y, w.pos.z, e->parent);
}

static void materialReadout(MeshRenderer* mr) {   // what the model's materials are, under the overrides
  if (!mr->ref || !mr->ref->ready()) {
    ImGui::TextDisabled(mr->model.empty() ? "(no model)" : "(model loading...)");
    return;
  }
  const Model& m = *mr->ref;
  if (!ImGui::TreeNode("mats", "Model materials (%d)", (int)m.materials.size())) return;
  for (auto& mt : m.materials) {
    ImGui::ColorButton(("##c" + mt.name).c_str(), ImVec4(mt.baseColor.r, mt.baseColor.g, mt.baseColor.b, 1), ImGuiColorEditFlags_NoTooltip, ImVec2(14, 14));
    ImGui::SameLine();
    ImGui::Text("%s", mt.name.empty() ? "(unnamed)" : mt.name.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("metal %.2f rough %.2f%s%s", mt.metallic, mt.roughness, glm::length2(mt.emissive) > 0 ? " emissive" : "",
                        mt.alpha == AlphaMode::Blend ? " blend" : mt.alpha == AlphaMode::Mask ? " mask" : "");
  }
  ImGui::TreePop();
}

static std::string g_iFilter;   // the Inspector's search box
static bool fieldMatches(const ComponentType* t, const Field& f) {
  if (g_iFilter.empty()) return true;
  return fuzzyScore(g_iFilter, f.name) >= 0 || fuzzyScore(g_iFilter, t->name) >= 0 || (!f.tip.empty() && fuzzyScore(g_iFilter, f.tip) >= 0) ||
         (!f.group.empty() && fuzzyScore(g_iFilter, f.group) >= 0);
}

static void componentSection(Entity* e, Component* c, bool multi, Component*& removeMe) {
  Scene& sc = engine().scene;
  const ComponentType* t = componentType(c->typeName());
  if (t && !g_iFilter.empty() && fuzzyScore(g_iFilter, t->name) < 0 && !dynamic_cast<Script*>(c) &&
      std::none_of(t->fields.begin(), t->fields.end(), [&](const Field& f) { return fieldMatches(t, f); }))
    return;   // nothing here matches the filter
  ImGui::PushID(c);
  if (!g_iFilter.empty()) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
  bool added = !multi && prefabs::isOverridden(sc, e->id, std::string("+") + c->typeName());   // (added on this prefab instance)
  if (added) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.82f, 1, 1));
  bool open = ImGui::CollapsingHeader(added ? (std::string(c->typeName()) + "  (added to this instance)###" + c->typeName()).c_str() : c->typeName(),
                                      ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
  if (added) ImGui::PopStyleColor();
  if (!multi) prefabs::fieldMenu(sc, e->id, std::string("+") + c->typeName());
  if (t && !t->help.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s (%s)\n%s", t->name.c_str(), t->category.c_str(), t->help.c_str());
  ImGui::SameLine(ImGui::GetContentRegionAvail().x - 34);
  if (ImGui::SmallButton("?")) helpOpen(std::string("ref:") + c->typeName());
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Help: every setting of %s", c->typeName());
  ImGui::SameLine(ImGui::GetContentRegionAvail().x - 10);
  if (ImGui::SmallButton("x")) removeMe = c;
  if (ImGui::IsItemHovered()) ImGui::SetTooltip(multi ? "remove from every selected entity" : "remove");
  if (open && t) {
    if (!t->help.empty() && g_iFilter.empty()) ImGui::TextDisabled("%s", t->help.c_str());
    const json& defs = fieldDefaults(t->name);
    std::string group;
    bool groupOpen = true;
    for (auto& f : t->fields) {
      if (dynamic_cast<Script*>(c) && f.name == "behaviour") continue;   // (the Script section's own picker)
      if (!fieldMatches(t, f)) continue;
      if (f.group != group) {
        if (!group.empty() && groupOpen) ImGui::TreePop();
        group = f.group;
        if (!g_iFilter.empty() && !group.empty()) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
        groupOpen = group.empty() || ImGui::TreeNodeEx(group.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
      }
      if (!groupOpen) continue;
      json before = fieldGet(c, f);
      bool mixed = false;
      if (multi)
        for (u32 id : E.selection)
          if (Entity* o = sc.get(id); o && o != e)
            if (Component* oc = o->get(c->typeName()); oc && fieldGet(oc, f) != before) mixed = true;
      ImGui::PushID(f.name.c_str());
      std::string ovPath = std::string(c->typeName()) + "." + f.name;
      bool ov = !multi && prefabs::isOverridden(sc, e->id, ovPath);   // a prefab instance's own value: blue, with a bar
      if (ov) {
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x - 6, p.y), ImVec2(p.x - 3, p.y + ImGui::GetFrameHeight()), IM_COL32(90, 170, 255, 255));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.82f, 1, 1));
      }
      if (editField(c, f)) {
        c->onEdited(sc, f);
        if (multi) applyToOthers(c->typeName(), f, before, fieldGet(c, f));
      }
      if (ov) ImGui::PopStyleColor();
      if (!multi) prefabs::fieldMenu(sc, e->id, ovPath);
      if (mixed) mixedMark();
      if (auto d = defs.find(f.name); d != defs.end() && !d->is_null() && fieldGet(c, f) != *d &&
          resetButton("reset", ("Back to the default: " + (d->is_number_float() ? strf("%.4g", d->get<double>()) : d->dump())).c_str())) {
        editorPushUndo(("reset " + f.name).c_str());
        json old = fieldGet(c, f);
        if (fieldSet(c, f, *d)) {
          c->onEdited(sc, f);
          if (multi) applyToOthers(c->typeName(), f, old, *d);
        }
      }
      ImGui::PopID();
    }
    if (!group.empty() && groupOpen) ImGui::TreePop();
    // live readouts
    if (MeshRenderer* mr = dynamic_cast<MeshRenderer*>(c); mr && !multi) materialInspector(sc, e, mr);   // its material asset
    if (Body* b = dynamic_cast<Body*>(c)) {
      Entity* par = sc.get(e->parent);
      Body* pb = par ? par->get<Body>() : nullptr;
      ImGui::TextDisabled("surface gravity %.2f m/s2", b->surfaceGravity());
      if (pb) ImGui::TextDisabled("orbit period %.1f min | SOI %s", b->orbit.period(pb->mu) / 60, fmtDistance(sphereOfInfluence(b->orbit.a, b->mu, pb->mu)).c_str());
    }
    if (Terrain* tr = dynamic_cast<Terrain*>(c)) {
      auto& s = tr->rt->stats();
      ImGui::TextDisabled("chunks %d drawn %d queued %d | %.1fM tris | %s | gen %.1f ms", s.chunks, s.drawn, s.queued, s.triangles / 1e6,
                          fmtBytes((double)s.gpuBytes).c_str(), s.lastGenMs);
      ImGui::TextDisabled("edits %d | colliders %d", s.edits, s.colliders);
      if (ImGui::Button("Regenerate")) tr->rt->setParams(tr->p);
      ImGui::SameLine();
      if (ImGui::Button("Undo last edit")) tr->rt->undoEdit();
      ImGui::SameLine();
      if (ImGui::Button("Clear edits")) { editorPushUndo("clear edits"); tr->rt->clearEdits(); }
    }
    if (Grid* g = dynamic_cast<Grid*>(c)) {
      ImGui::TextDisabled("%d voxels", g->grid.count());
      if (ImGui::Button("Clear")) { editorPushUndo("clear grid"); g->grid = VoxelGrid(); g->grid.voxel = g->voxelSize; }
      ImGui::SameLine();
      if (ImGui::Button("Test cube 8^3")) { editorPushUndo("cube"); g->grid.fillBox({0, 0, 0}, {7, 7, 7}, (u8)std::max(1, materials().find("concrete"))); }
    }
    if (Script* s = dynamic_cast<Script*>(c)) scriptSection(e, s, multi, g_iFilter);
    if (MeshRenderer* mr = dynamic_cast<MeshRenderer*>(c)) materialReadout(mr);
  }
  ImGui::PopID();
}

void panelInspector() {
  if (!E.showInspector) return;
  if (ImGui::Begin("Inspector", &E.showInspector)) {
    Scene& sc = engine().scene;
    Entity* e = sc.get(E.selected);
    if (!e) {
      ImGui::TextDisabled("Nothing selected. Click something in the viewport or the hierarchy.");
      ImGui::TextDisabled("Shift/Ctrl+click adds, drag in the viewport selects a box.");
      ImGui::End();
      return;
    }
    bool multi = E.selection.size() > 1;
    ImGui::PushID((int)e->id);
    if (multi) {
      ImGui::TextColored(ImVec4(1, 0.75f, 0.35f, 1), "%d entities selected", (int)E.selection.size());
      ImGui::TextDisabled("showing %s #%u; edits apply to all (shared components only)", e->name.c_str(), e->id);
      bool en = e->enabled;
      if (ImGui::Checkbox("Enabled", &en)) {
        editorPushUndo("enable");
        for (u32 id : E.selection)
          if (Entity* o = sc.get(id)) o->enabled = en;
      }
    } else {
      if (ImGui::Checkbox("##en", &e->enabled)) markChanged();
      ImGui::SameLine();
      ImGui::SetNextItemWidth(-60);
      if (ImGui::InputText("##name", &e->name)) sc.revision++;
      if (ImGui::IsItemActivated()) editorPushUndo("rename");
      ImGui::SameLine();
      ImGui::TextDisabled("#%u", e->id);
      // (parity1) tags: comma separated; Enter or leaving the box applies them (one undo step)
      static std::string tagBuf;
      static u32 tagFor = 0;
      static bool tagEditing = false;
      if (!tagEditing || tagFor != e->id) {
        tagBuf.clear();
        for (auto& t : e->tags) tagBuf += (tagBuf.empty() ? "" : ", ") + t;
        tagFor = e->id;
      }
      ImGui::SetNextItemWidth(-1);
      ImGui::InputTextWithHint("##tags", "tags: enemy, door (comma separated)", &tagBuf);
      tagEditing = ImGui::IsItemActive();
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Tags group entities: scene.findTagged(\"enemy\"), Luau scene.tagged(\"enemy\"), Hierarchy filter #enemy");
      if (ImGui::IsItemActivated()) editorPushUndo("tags");
      if (ImGui::IsItemDeactivatedAfterEdit()) {
        e->tags.clear();
        size_t a = 0;
        while (a <= tagBuf.size()) {
          size_t b = tagBuf.find_first_of(",;", a);
          if (b == std::string::npos) b = tagBuf.size();
          std::string t = tagBuf.substr(a, b - a);
          t.erase(0, t.find_first_not_of(" \t"));
          t.erase(t.find_last_not_of(" \t") + 1);
          e->addTag(t);
          a = b + 1;
        }
        markChanged();
        sc.revision++;
      }
    }
    if (!multi) prefabs::inspectorBar(sc, e->id);   // a prefab instance: its file, overrides, apply / revert
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##ifilter", "search settings (name, component, description)", &g_iFilter);
    if (g_iFilter.empty() || fuzzyScore(g_iFilter, "transform position rotation scale") >= 0)
      if (ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen)) transformSection(e, multi);
    Component* removeMe = nullptr;
    for (auto& c : e->comps) {
      if (multi) {   // only what every selected entity has
        bool all = true;
        for (u32 id : E.selection)
          if (Entity* o = sc.get(id); o && !o->get(c->typeName())) all = false;
        if (!all) continue;
      }
      componentSection(e, c.get(), multi, removeMe);
    }
    if (removeMe) {
      editorPushUndo("remove component");
      std::string type = removeMe->typeName();
      if (multi)
        for (u32 id : E.selection)
          if (Entity* o = sc.get(id); o && o != e)
            if (Component* oc = o->get(type)) sc.removeComponent(o, oc);
      sc.removeComponent(e, removeMe);
    }
    ImGui::Separator();
    if (ImGui::BeginCombo("##add", multi ? "Add component to all..." : "Add component...")) {
      for (auto& t : componentTypes())
        if (t.addable && (multi || !e->get(t.name)) && ImGui::Selectable((t.name + "   (" + t.category + ")").c_str())) {
          editorPushUndo("add component");
          for (u32 id : E.selection)
            if (Entity* o = sc.get(id)) sc.addComponent(o, t.name);
        }
      ImGui::EndCombo();
    }
    ImGui::PopID();
  }
  ImGui::End();
}

// ---- Tools ----------------------------------------------------------------------------------------------------------
void panelTools() {
  if (!E.showTools) return;
  if (ImGui::Begin("Tools", &E.showTools)) {
    for (int i = 0; i < kToolCount; i++) {
      if (i) ImGui::SameLine();
      bool on = (int)E.tool == i;
      if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyle().Colors[ImGuiCol_ButtonActive]);
      if (ImGui::Button(kToolNames[i])) E.tool = (Tool)i;
      if (on) ImGui::PopStyleColor();
    }
    ImGui::TextDisabled("Q W E R T B tools, F frame, F2 rename, Del delete, End drop to ground, Ctrl+C/V/D copy/paste/duplicate,\n"
                        "Ctrl+Z/Y undo/redo, G snapping, Shift+G grid, X global/local, P pivot, Ctrl+1..9 store / 1..9 recall camera,\n"
                        "Ctrl+P command palette, RMB+WASD fly");
    ImGui::Separator();
    if (E.tool == Tool::Terrain) {
      terrainBrushPanel();
    } else if (E.tool == Tool::Build) {
      ImGui::Combo("Voxel size", &E.gridVoxelIdx, kGridNames, 6);
      const char* styles[] = {"Cubes", "Smooth"};
      ImGui::Combo("New grid style", &E.gridStyle, styles, 2);
      int cur = E.buildMaterial ? E.buildMaterial : materials().find("concrete");
      if (ImGui::BeginCombo("Material", materials()[cur].name.c_str())) {
        for (int i = 1; i < materials().count(); i++)
          if (ImGui::Selectable(materials()[i].name.c_str(), cur == i)) E.buildMaterial = i;
        ImGui::EndCombo();
      }
      ImGui::TextWrapped("Click terrain: start a new grid there. Click a grid: add a voxel. Shift+click: remove. Grids can be Static or Dynamic (falls, tumbles) in Play.");
    } else {
      ImGui::Checkbox("Local axes (X)", &E.gizmoLocal);
      ImGui::SameLine();
      ImGui::Checkbox("Pivot: each entity (P)", &E.pivotIndividual);
      ImGui::Checkbox("Snap (G)", &E.snap);
      ImGui::SameLine();
      ImGui::Checkbox("Grid (Shift+G)", &E.showGrid);
      ImGui::SetNextItemWidth(90);
      ImGui::DragFloat("move m", &E.snapMove, 0.01f, 0.01f, 100.0f, "%.2f");
      ImGui::SameLine();
      ImGui::SetNextItemWidth(70);
      ImGui::DragFloat("rotate deg", &E.snapRotate, 0.5f, 1.0f, 90.0f, "%.0f");
      ImGui::SameLine();
      ImGui::SetNextItemWidth(70);
      ImGui::DragFloat("scale", &E.snapScale, 0.01f, 0.01f, 10.0f, "%.2f");
      ImGui::Checkbox("Surface snap (drag onto terrain and meshes)", &E.surfaceSnap);
      ImGui::SameLine();
      ImGui::Checkbox("align to normal", &E.alignToNormal);
      ImGui::TextWrapped("Click to select (Shift/Ctrl add), drag a box to select many. Move/Rotate/Scale show a gizmo on the selection; "
                         "hold Ctrl while dragging to flip snapping. Bodies on orbital rails are moved by their orbit.");
    }
  }
  ImGui::End();
}

// ---- Universe -------------------------------------------------------------------------------------------------------
void panelUniverse() {
  if (!E.showUniverse) return;
  if (ImGui::Begin("Universe", &E.showUniverse)) {
    Engine& en = engine();
    Scene& sc = en.scene;
    StarInfo cur;
    bool have = en.galaxy.star(sc.starId, cur);
    if (have) {
      ImGui::Text("%s", cur.name.c_str());
      ImGui::TextDisabled("%s star, %.0f K, %.2f Msun, %.3f Lsun", starClassName(cur.cls), cur.temperature, cur.mass, cur.luminosity);
      ImGui::TextDisabled("galactic %.0f, %.0f, %.0f ly", cur.posLy.x, cur.posLy.y, cur.posLy.z);
    }
    ImGui::Separator();
    double t = sc.time;
    ImGui::Text("Time %.0f s  (day %.2f)", t, t / 3600.0);
    float ts = (float)sc.timeScale;
    if (ImGui::SliderFloat("Time scale", &ts, 0.0f, 10000.0f, "%.1fx", ImGuiSliderFlags_Logarithmic)) sc.timeScale = ts;
    if (ImGui::Button("Pause time")) sc.timeScale = 0;
    ImGui::SameLine();
    if (ImGui::Button("1x")) sc.timeScale = 1;
    ImGui::SameLine();
    if (ImGui::Button("100x")) sc.timeScale = 100;
    ImGui::SameLine();
    if (ImGui::Button("10000x")) sc.timeScale = 10000;
    ImGui::Checkbox("Show orbits", &E.showOrbits);
    ImGui::Separator();
    if (ImGui::BeginTable("bodies", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
      for (auto& [id, e] : sc.entities()) {
        Body* b = e->get<Body>();
        if (!b) continue;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (ImGui::Selectable((e->name + "##" + std::to_string(id)).c_str(), isSelected(id), ImGuiSelectableFlags_SpanAllColumns)) selectOnly(id);
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) focusOn(id);
        ImGui::TableNextColumn();
        static const char* kinds[] = {"star", "planet", "moon", "gas giant", "asteroid"};
        ImGui::TextDisabled("%s", kinds[(int)b->kind]);
        ImGui::TableNextColumn();
        ImGui::TextDisabled("r %s", fmtDistance(b->radius).c_str());
      }
      ImGui::EndTable();
    }
    ImGui::Separator();
    ImGui::Text("Galaxy");
    ImGui::SliderFloat("Radius (ly)", &E.galaxyRadius, 5, 80);
    u64 key = sc.starId ^ (u64)(E.galaxyRadius * 10);
    if (key != E.nearFor) {
      E.nearStars = en.galaxy.starsNear(have ? cur.posLy : en.galaxy.homeStar().posLy, E.galaxyRadius, 60);
      E.nearFor = key;
    }
    if (ImGui::Button("Random star system")) runCommand("scene.system random");
    ImGui::SameLine();
    if (ImGui::Button("Home system")) runCommand("scene.system home");
    ImGui::BeginChild("stars", ImVec2(0, 0), ImGuiChildFlags_Borders);
    for (auto& s : E.nearStars) {
      ImGui::PushID((int)(s.id & 0x7fffffff));
      vec3 col = s.color;
      ImGui::TextColored(ImVec4(col.x, col.y, col.z, 1), "*");
      ImGui::SameLine();
      bool here = s.id == sc.starId;
      if (ImGui::Selectable(strf("%-14s %-11s %5.1f ly%s", s.name.c_str(), starClassName(s.cls), have ? glm::distance(s.posLy, cur.posLy) : 0.0, here ? "  (here)" : "").c_str(), here,
                            ImGuiSelectableFlags_AllowDoubleClick) &&
          ImGui::IsMouseDoubleClicked(0) && !here) {
        en.newSystem(s);
        E.nearFor = ~0ULL;
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Double-click: go there (generates the system)");
      ImGui::PopID();
    }
    ImGui::EndChild();
  }
  ImGui::End();
}

// ---- Console --------------------------------------------------------------------------------------------------------
void panelConsole() {
  if (!E.showConsole) return;
  for (auto& l : logSince(E.lastLogId, 4000)) {
    if (l.level == LogLevel::Agent) E.consoleLines.push_back({strf("[%7.2f] AI > %s", l.time, l.text.c_str()), 4});
    else E.consoleLines.push_back({strf("[%7.2f] %s", l.time, l.text.c_str()), (int)l.level});
    E.lastLogId = l.id;
  }
  if (E.consoleLines.size() > 3000) E.consoleLines.erase(E.consoleLines.begin(), E.consoleLines.begin() + 500);
  if (ImGui::Begin("Console", &E.showConsole)) {
    ImGui::SetNextItemWidth(160);
    ImGui::InputTextWithHint("##filter", "filter", E.filter, sizeof E.filter);
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear")) E.consoleLines.clear();
    ImGui::SameLine();
    ImGui::Checkbox("Auto-scroll", &E.autoScroll);
    float inputH = ImGui::GetFrameHeightWithSpacing();
    ImGui::BeginChild("log", ImVec2(0, -inputH), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::PushFont(engine().monoFont);
    for (auto& [t, lvl] : E.consoleLines) {
      if (E.filter[0] && t.find(E.filter) == std::string::npos) continue;
      ImVec4 c = lvl == 3 ? ImVec4(1, 0.45f, 0.4f, 1) : lvl == 2 ? ImVec4(1, 0.8f, 0.35f, 1) : lvl == 4 ? ImVec4(0.45f, 0.95f, 0.85f, 1)
               : lvl == 5 ? ImVec4(0.6f, 0.85f, 1, 1) : ImVec4(0.82f, 0.85f, 0.9f, 1);
      ImGui::TextColored(c, "%s", t.c_str());
    }
    if (E.autoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 20) ImGui::SetScrollHereY(1.0f);
    ImGui::PopFont();
    ImGui::EndChild();
    ImGui::SetNextItemWidth(-1);
    bool enter = ImGui::InputTextWithHint("##cmd", "command (help lists them; Ctrl+P searches)", &E.consoleInput,
                                          ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory,
                                          [](ImGuiInputTextCallbackData* d) {
                                            if (E.history.empty()) return 0;
                                            if (d->EventKey == ImGuiKey_UpArrow) E.histPos = E.histPos < 0 ? (int)E.history.size() - 1 : std::max(0, E.histPos - 1);
                                            else if (d->EventKey == ImGuiKey_DownArrow) E.histPos = E.histPos < 0 ? -1 : std::min((int)E.history.size() - 1, E.histPos + 1);
                                            if (E.histPos >= 0) {
                                              d->DeleteChars(0, d->BufTextLen);
                                              d->InsertChars(0, E.history[E.histPos].c_str());
                                            }
                                            return 0;
                                          });
    if (enter && !E.consoleInput.empty()) {
      E.consoleLines.push_back({"> " + E.consoleInput, 5});
      json r = runCommand(E.consoleInput);
      std::string s = r.is_string() ? r.get<std::string>() : r.dump(2);
      E.consoleLines.push_back({s, r.contains("error") ? 3 : 1});
      E.history.push_back(E.consoleInput);
      E.histPos = -1;
      E.consoleInput.clear();
      ImGui::SetKeyboardFocusHere(-1);
    }
  }
  ImGui::End();
}

// ---- Stats ----------------------------------------------------------------------------------------------------------
void panelStats() {
  if (!E.showStats) return;
  if (ImGui::Begin("Stats", &E.showStats)) {
    Engine& en = engine();
    auto& rs = renderer().stats;
    ImGui::Text("%.0f fps  %.2f ms  |  GPU %.2f ms", en.fps, en.frameMs, rs.gpuMs);
    ImGui::SameLine();
    if (ImGui::SmallButton("Profiler")) {
      E.showProfiler = true;
      ImGui::SetWindowFocus("Profiler");
    }
    ImGui::Text("draws %d  |  %.2fM tris  |  chunks %d (culled %d)", rs.drawCalls, rs.triangles / 1e6, rs.chunksDrawn, rs.chunksCulled);
    ImGui::Text("GPU meshes %s  |  jobs queued %d", fmtBytes((double)renderer().meshBytes()).c_str(), jobs().queued());
    ImGui::Text("physics bodies %d (active %d)", physics().bodyCount(), physics().activeCount());
    if (editor2DMode()) {   // 2D: no ground below the camera; where the view is and how much of the world it shows
      const Camera& c = en.editorCam;
      ImGui::Text("2D view at (%.2f, %.2f)  |  %s high", c.pos.x, c.pos.y, fmtDistance(c.orthoHeight).c_str());
    } else if (double alt = altitudeOf(en.editorCam.pos); alt < 1e200) {
      ImGui::Text("camera altitude %s  |  speed x%.2f", fmtDistance(alt).c_str(), E.camSpeedMul);
    } else {   // no planet or flat land in the scene: nothing to measure from
      ImGui::Text("camera at (%.1f, %.1f, %.1f)  |  speed x%.2f", en.editorCam.pos.x, en.editorCam.pos.y, en.editorCam.pos.z, E.camSpeedMul);
    }
    ImGui::Separator();
    ImGui::Text("Game module: %s", en.gameModuleStatus.c_str());
    if (ImGui::Button("Reload game module")) en.reloadGameModule();
    ImGui::SameLine();
    ImGui::TextDisabled("(auto when rebuilt)");
    if (ImGui::Checkbox("Restart into this session when the engine is rebuilt", &en.autoRestart)) settings()["autoRestart"] = en.autoRestart;
    ImGui::Text("Live API: http://127.0.0.1:%d   (tools/kctl)", livePort());
    if (en.time - en.agentTime < 30) ImGui::TextColored(ImVec4(0.45f, 0.95f, 0.85f, 1), "AI agent: %s (%.0f s ago)", en.agentLast.c_str(), en.time - en.agentTime);
  }
  ImGui::End();
}

// ---- Render ---------------------------------------------------------------------------------------------------------
void panelRender() {
  if (!E.showRender) return;
  if (ImGui::Begin("Render", &E.showRender)) {
    RenderSettings& rs = engine().rs;
    const char* views[] = {"Lit", "Normals", "LOD levels", "Ambient occlusion", "Materials", "Faces (green front, red back, blue skirt)"};
    ImGui::Combo("View", &rs.debugView, views, 6);
    ImGui::Checkbox("Wireframe", &rs.wireframe);
    ImGui::SameLine();
    ImGui::Checkbox("LOD skirts", &rs.skirts);
    ImGui::Checkbox("Atmosphere", &rs.atmosphere);
    ImGui::SameLine();
    ImGui::Checkbox("Stars", &rs.stars);
    ImGui::SameLine();
    ImGui::Checkbox("Chunk bounds", &rs.showChunkBounds);
    ImGui::SliderFloat("Exposure", &rs.exposure, 0.1f, 5.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
    ImGui::SliderFloat("Ambient", &rs.ambient, 0.0f, 0.5f);
    float fov = glm::degrees(engine().editorCam.fovY);
    if (ImGui::SliderFloat("Editor FOV", &fov, 30, 110)) engine().editorCam.fovY = glm::radians(fov);
    if (ImGui::Button("Reload shaders")) renderer().reloadShaders();
    ImGui::SameLine();
    if (ImGui::Button("Reload materials")) materials().load();
    ImGui::SameLine();
    if (ImGui::Button("Save as project defaults")) runCommand("project.settings render save");
    if (!renderer().shaderLog().empty()) {
      ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "Shader errors:");
      ImGui::PushFont(engine().monoFont);
      ImGui::TextWrapped("%s", renderer().shaderLog().c_str());
      ImGui::PopFont();
    }
  }
  ImGui::End();
}

}  // namespace kosmos
