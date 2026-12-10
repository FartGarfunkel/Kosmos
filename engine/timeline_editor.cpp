// timeline_editor.cpp: the Timeline panel (timeline.h). It edits the timeline of the Director that is selected (or was
// last): tracks on the left, a ruler to scrub (a preview: everything goes back when it ends) and play, keys as
// diamonds (click selects, drag moves in 1/30 s steps, Delete removes, double-click on a lane adds one with the field's
// value now, right-click: interpolation, value, delete), Record (a field of the selected entity changed in the
// inspector becomes a key at the playhead; a track is made for it), and a curve editor for the selected property track
// (keys and tangent handles drag; values on the left).
#include <imgui.h>

#include <algorithm>
#include <cstring>

#include "timeline.h"

namespace kosmos {

namespace {

struct PanelState {
  u32 director = 0;
  int track = -1, key = -1;           // selection
  bool record = false;
  float zoom = 1;                     // 1 = the whole length fits
  double playhead = 0;
  json snap;                          // record: the selected entity's fields last frame
  u32 snapEntity = 0;
  bool dirty = false;
  bool draggingKey = false, draggingHead = false;
  int dragHandle = 0;                 // curve editor: 1 in-handle, 2 out-handle, 3 key
  int newType = 0;
  char newSlot[64] = "", newField[96] = "Transform.pos", valueEdit[256] = "";
  std::string status;
};
PanelState P;

const u32 kColors[] = {IM_COL32(230, 90, 80, 255), IM_COL32(110, 200, 90, 255), IM_COL32(90, 140, 240, 255), IM_COL32(230, 200, 80, 255)};

Director* currentDirector() {
  Scene& sc = engine().scene;
  if (Entity* e = sc.get(editorSelection()); e && e->get<Director>()) P.director = e->id;
  Entity* e = sc.get(P.director);
  return e ? e->get<Director>() : nullptr;
}
TimelineRef currentTimeline(Director* d) { return d && !d->timeline.empty() ? timelineAsset(d->timeline) : nullptr; }

// the slot that names this entity for the director (an existing binding, its name, or a new #guid binding)
std::string slotFor(Director& d, Entity& e) {
  Scene& sc = engine().scene;
  if (d.entity == &e) return "self";
  size_t a = 0;
  while (a <= d.bindings.size()) {   // already bound?
    size_t b = d.bindings.find_first_of(";,", a);
    if (b == std::string::npos) b = d.bindings.size();
    std::string part = d.bindings.substr(a, b - a);
    size_t eq = part.find('=');
    if (eq != std::string::npos) {
      std::string s = part.substr(0, eq);
      while (!s.empty() && s.back() == ' ') s.pop_back();
      while (!s.empty() && s.front() == ' ') s.erase(s.begin());
      if (timelineSlotEntity(sc, d, s) == e.id) return s;
    }
    a = b + 1;
  }
  std::string slot = e.name;
  for (auto& c : slot)
    if (c == ';' || c == '=' || c == ' ') c = '_';
  if (sc.find(e.name) != &e || slot != e.name) {   // its name doesn't find it: bind it by guid
    d.bindings += (d.bindings.empty() ? "" : ", ") + slot + "=#" + std::to_string(e.guid);
  }
  return slot;
}

TlTrack& trackFor(TimelineDef& T, TlTrackType type, const std::string& slot, const std::string& comp, const std::string& field) {
  for (auto& t : T.tracks)
    if (t.type == type && t.target == slot && t.component == comp && t.field == field) return t;
  T.tracks.push_back(TlTrack{type, slot, comp, field});
  return T.tracks.back();
}
void setKey(TlTrack& tr, double t, const json& v) {
  for (auto& k : tr.keys)
    if (std::abs(k.t - t) < 1e-3) {
      k.v = v;
      return;
    }
  TlKey k;
  k.t = t, k.v = v;
  tr.keys.push_back(k);
  tr.sort();
}

json entityFields(Entity& e) {   // everything a property track could key on this entity
  json j = json::object();
  for (const char* f : {"pos", "rot", "scale"}) {
    json v;
    if (tlGetField(e, "Transform", f, v)) j[std::string("Transform.") + f] = v;
  }
  for (auto& c : e.comps)
    if (const ComponentType* t = componentType(c->typeName()))
      for (auto& f : t->fields) {
        if (f.type == FieldType::String && f.tip.find("read-only") != std::string::npos) continue;
        j[t->name + "." + f.name] = fieldGet(c.get(), f);
      }
  return j;
}

// record: a field of the selected entity that changed since last frame (not by the timeline) becomes a key
void recordChanges(Director& d, TimelineDef& T) {
  Scene& sc = engine().scene;
  Entity* e = sc.get(editorSelection());
  if (!e || e->get<Director>() == &d) {
    P.snap = json(), P.snapEntity = 0;
    return;
  }
  json now = entityFields(*e);
  if (P.snapEntity == e->id && P.snap.is_object())
    for (auto& [k, v] : now.items()) {
      auto it = P.snap.find(k);
      if (it == P.snap.end() || *it == v) continue;
      if (!(v.is_number() || v.is_boolean() || (v.is_array() && !v.empty() && v[0].is_number()))) continue;
      size_t dot = k.find('.');
      std::string slot = slotFor(d, *e);
      TlTrack& tr = trackFor(T, TlTrackType::Property, slot, k.substr(0, dot), k.substr(dot + 1));
      setKey(tr, P.playhead, v);
      if (tr.keys.size() == 1 && P.playhead > 0) setKey(tr, 0, *it);   // the first key: also where it was at the start
      T.length = std::max(T.length, P.playhead);
      timelineEdited(T);
      P.dirty = true;
      P.status = "recorded " + slot + " " + k + " at " + strf("%.2f s", P.playhead);
    }
  P.snap = now, P.snapEntity = e->id;
}

void seek(Director& d, double t, TimelineDef& T) {
  P.playhead = std::clamp(t, 0.0, T.length);
  if (!engine().playing()) timelinePreviewBegin(d.entity->id);
  timelineSeek(d.entity->id, P.playhead);
  P.snap = json();   // (what the seek moved is not a change to record)
}

void curveEditor(TimelineDef& T, TlTrack& tr, float height) {
  ImVec2 p0 = ImGui::GetCursorScreenPos(), sz(ImGui::GetContentRegionAvail().x, height);
  ImGui::InvisibleButton("##curve", sz);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), IM_COL32(25, 27, 32, 255));
  if (tr.keys.empty() || !(tr.keys[0].v.is_number() || tr.keys[0].v.is_array())) {
    dl->AddText(ImVec2(p0.x + 8, p0.y + 8), IM_COL32(160, 160, 160, 255), "curves: a property track with number keys");
    return;
  }
  float left = 52;
  double vis = T.length / P.zoom;
  // value range
  double lo = 1e30, hi = -1e30;
  std::vector<double> v;
  for (int i = 0; i <= 200; i++) {
    tlEvalNumbers(tr, T.length * i / 200.0, v);
    for (double x : v) lo = std::min(lo, x), hi = std::max(hi, x);
  }
  if (hi - lo < 1e-6) lo -= 1, hi += 1;
  double pad = (hi - lo) * 0.12;
  lo -= pad, hi += pad;
  auto X = [&](double t) { return p0.x + left + (float)(t / vis) * (sz.x - left); };
  auto Y = [&](double val) { return p0.y + sz.y - (float)((val - lo) / (hi - lo)) * sz.y; };
  auto Tof = [&](float x) { return (double)(x - p0.x - left) / (sz.x - left) * vis; };
  auto Vof = [&](float y) { return lo + (double)(p0.y + sz.y - y) / sz.y * (hi - lo); };
  for (int i = 0; i <= 4; i++) {
    double val = lo + (hi - lo) * i / 4;
    dl->AddLine(ImVec2(p0.x + left, Y(val)), ImVec2(p0.x + sz.x, Y(val)), IM_COL32(50, 52, 60, 255));
    dl->AddText(ImVec2(p0.x + 2, Y(val) - 7), IM_COL32(150, 150, 150, 255), strf("%.2f", val).c_str());
  }
  size_t comps = tr.keys[0].v.is_array() ? tr.keys[0].v.size() : 1;
  for (size_t c = 0; c < comps; c++) {
    ImVec2 prev;
    for (int i = 0; i <= 300; i++) {
      double t = vis * i / 300.0;
      tlEvalNumbers(tr, t, v);
      ImVec2 q(X(t), Y(c < v.size() ? v[c] : 0));
      if (i) dl->AddLine(prev, q, kColors[c % 4], 1.6f);
      prev = q;
    }
  }
  dl->AddLine(ImVec2(X(P.playhead), p0.y), ImVec2(X(P.playhead), p0.y + sz.y), IM_COL32(255, 220, 80, 200));
  // keys and the selected key's tangent handles (per component; the handles reach a third of the way to the neighbours)
  ImVec2 m = ImGui::GetIO().MousePos;
  bool hovered = ImGui::IsItemHovered();
  for (size_t k = 0; k < tr.keys.size(); k++) {
    std::vector<double> kv;
    tlEvalNumbers(tr, tr.keys[k].t, kv);
    std::vector<double> in, out;
    tlAutoSlopes(tr, k, in, out);
    for (size_t c = 0; c < comps && c < kv.size(); c++) {
      ImVec2 q(X(tr.keys[k].t), Y(kv[c]));
      bool sel = P.key == (int)k;
      dl->AddCircleFilled(q, sel ? 5.0f : 4.0f, sel ? IM_COL32(255, 255, 255, 255) : kColors[c % 4]);
      if (hovered && ImGui::IsMouseClicked(0) && std::abs(m.x - q.x) < 6 && std::abs(m.y - q.y) < 6) P.key = (int)k, P.dragHandle = 3 + (int)c * 4;
      if (!sel || tr.keys[k].interp != TlInterp::Bezier) continue;
      double dtL = k > 0 ? (tr.keys[k].t - tr.keys[k - 1].t) / 3 : 0.3, dtR = k + 1 < tr.keys.size() ? (tr.keys[k + 1].t - tr.keys[k].t) / 3 : 0.3;
      ImVec2 hi_(X(tr.keys[k].t - dtL), Y(kv[c] - in[c] * dtL)), ho(X(tr.keys[k].t + dtR), Y(kv[c] + out[c] * dtR));
      dl->AddLine(hi_, q, IM_COL32(200, 200, 200, 160)), dl->AddLine(q, ho, IM_COL32(200, 200, 200, 160));
      dl->AddRectFilled(ImVec2(hi_.x - 3, hi_.y - 3), ImVec2(hi_.x + 3, hi_.y + 3), IM_COL32(220, 220, 220, 255));
      dl->AddRectFilled(ImVec2(ho.x - 3, ho.y - 3), ImVec2(ho.x + 3, ho.y + 3), IM_COL32(220, 220, 220, 255));
      if (hovered && ImGui::IsMouseClicked(0)) {
        if (std::abs(m.x - hi_.x) < 6 && std::abs(m.y - hi_.y) < 6) P.dragHandle = 1 + (int)c * 4;
        if (std::abs(m.x - ho.x) < 6 && std::abs(m.y - ho.y) < 6) P.dragHandle = 2 + (int)c * 4;
      }
    }
  }
  if (P.dragHandle && ImGui::IsMouseDown(0) && P.key >= 0 && P.key < (int)tr.keys.size()) {
    TlKey& K = tr.keys[P.key];
    int kind = P.dragHandle % 4, c = P.dragHandle / 4;
    std::vector<double> in, out;
    tlAutoSlopes(tr, P.key, in, out);
    if (kind == 3) {   // the key itself: time and value
      K.t = std::clamp(std::round(Tof(m.x) * 30) / 30, 0.0, T.length);
      if (K.v.is_array() && c < (int)K.v.size()) K.v[c] = Vof(m.y);
      else if (K.v.is_number()) K.v = Vof(m.y);
    } else if (c < (int)in.size()) {   // a handle: the slope through it (in and out stay one line unless Alt is held)
      double dt = Tof(m.x) - K.t;
      std::vector<double> kv;
      tlEvalNumbers(tr, K.t, kv);
      if (std::abs(dt) > 1e-4) {
        double s = (Vof(m.y) - kv[c]) / dt;
        K.in = in, K.out = out;
        if (kind == 1 || !ImGui::GetIO().KeyAlt) K.in[c] = s;
        if (kind == 2 || !ImGui::GetIO().KeyAlt) K.out[c] = s;
      }
    }
    timelineEdited(T);
    P.dirty = true;
  } else if (!ImGui::IsMouseDown(0) && P.dragHandle) {
    tr.sort();
    P.dragHandle = 0;
  }
}

void panel() {
  Scene& sc = engine().scene;
  Director* d = currentDirector();
  if (!d) {
    ImGui::TextWrapped("Select an entity with a Director (Animation > Director), or make one:");
    if (Entity* e = sc.get(editorSelection()); e && ImGui::Button("Add a Director to the selected entity")) {
      editorPushUndo("add Director");
      sc.add<Director>(e);
    }
    return;
  }
  ImGui::Text("%s", d->entity->name.c_str());
  ImGui::SameLine();
  static char pathBuf[256];
  if (ImGui::IsWindowAppearing() || std::string(pathBuf) != d->timeline) snprintf(pathBuf, sizeof pathBuf, "%s", d->timeline.c_str());
  ImGui::SetNextItemWidth(320);
  if (ImGui::InputText("##tlpath", pathBuf, sizeof pathBuf, ImGuiInputTextFlags_EnterReturnsTrue)) d->timeline = pathBuf;
  TimelineRef T = currentTimeline(d);
  if (!T) {
    ImGui::SameLine();
    if (ImGui::Button("New")) {
      std::string p = d->timeline.empty() ? "timelines/" + d->entity->name + ".timeline.json" : d->timeline;
      runCommand("timeline.new " + p + " 10");
      d->timeline = p;
    }
    ImGui::TextDisabled("no timeline file yet");
    return;
  }
  u32 id = d->entity->id;
  bool playing = timelinePlaying(id);
  if (playing) P.playhead = timelineTime(id);
  ImGui::SameLine();
  if (ImGui::Button(playing ? "Pause" : "Play")) {
    if (playing) timelinePause(id, true);
    else {
      if (!engine().playing()) timelinePreviewBegin(id);
      if (timelineTime(id) > 0 && timelineTime(id) < T->length && !playing && timelinePreviewing(id)) timelinePause(id, false), timelinePlay(id, P.playhead);
      else timelinePlay(id, P.playhead >= T->length ? 0 : P.playhead);
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("Stop")) {
    timelineStop(id);
    timelinePreviewEnd(id);
    P.playhead = 0;
  }
  ImGui::SameLine();
  ImGui::PushStyleColor(ImGuiCol_Button, P.record ? IM_COL32(170, 40, 40, 255) : ImGui::GetColorU32(ImGuiCol_Button));
  if (ImGui::Button(P.record ? "Recording" : "Record")) P.record = !P.record, P.snap = json();
  ImGui::PopStyleColor();
  ImGui::SameLine();
  if (ImGui::Button(P.dirty ? "Save*" : "Save")) {
    if (timelineSave(*T)) P.dirty = false, P.status = "saved " + T->path;
  }
  ImGui::SameLine();
  float len = (float)T->length;
  ImGui::SetNextItemWidth(70);
  if (ImGui::DragFloat("length", &len, 0.1f, 0.1f, 3600, "%.1f s")) T->length = len, timelineEdited(*T), P.dirty = true;
  ImGui::SameLine();
  ImGui::SetNextItemWidth(90);
  ImGui::SliderFloat("zoom", &P.zoom, 1, 20, "%.1fx");
  ImGui::SameLine();
  ImGui::Text("%.2f s", P.playhead);
  if (!P.status.empty()) ImGui::TextDisabled("%s", P.status.c_str());
  if (P.record) recordChanges(*d, *T);

  // add a track
  static const char* types[] = {"property", "anim", "audio", "event", "camera", "active"};
  ImGui::SetNextItemWidth(90);
  ImGui::Combo("##ttype", &P.newType, types, 6);
  ImGui::SameLine();
  if (Entity* e = sc.get(editorSelection()); e && !P.newSlot[0]) snprintf(P.newSlot, sizeof P.newSlot, "%s", slotFor(*d, *e).c_str());
  ImGui::SetNextItemWidth(120);
  ImGui::InputTextWithHint("##tslot", "slot", P.newSlot, sizeof P.newSlot);
  if (P.newType == 0) {
    ImGui::SameLine();
    ImGui::SetNextItemWidth(170);
    ImGui::InputTextWithHint("##tfield", "Component.field", P.newField, sizeof P.newField);
    ImGui::SameLine();
    if (ImGui::BeginCombo("##pick", "fields", ImGuiComboFlags_NoPreview)) {
      json fields = json::object();
      if (Entity* e = sc.get(timelineSlotEntity(sc, *d, P.newSlot))) fields = entityFields(*e);
      for (auto& [k, v] : fields.items())
          if (ImGui::Selectable(k.c_str())) snprintf(P.newField, sizeof P.newField, "%s", k.c_str());
      ImGui::EndCombo();
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("+ Track")) {
    TlTrack tr;
    tr.type = (TlTrackType)P.newType;
    tr.target = P.newSlot;
    if (tr.type == TlTrackType::Property) {
      std::string f = P.newField;
      size_t dot = f.find('.');
      if (dot != std::string::npos) tr.component = f.substr(0, dot), tr.field = f.substr(dot + 1);
    }
    T->tracks.push_back(tr);
    P.track = (int)T->tracks.size() - 1;
    timelineEdited(*T);
    P.dirty = true;
  }
  if (Entity* e = sc.get(editorSelection()); e && e->get<Director>() != d) {
    ImGui::SameLine();
    if (ImGui::Button("Bind selected")) snprintf(P.newSlot, sizeof P.newSlot, "%s", slotFor(*d, *e).c_str());
  }

  // the tracks and their keys
  float labelW = 230, rowH = 22;
  ImVec2 avail = ImGui::GetContentRegionAvail();
  bool curves = P.track >= 0 && P.track < (int)T->tracks.size() && T->tracks[P.track].type == TlTrackType::Property;
  float lanesH = curves ? std::max(100.0f, avail.y * 0.55f) : std::max(80.0f, avail.y - 4.0f);
  ImGui::BeginChild("##lanes", ImVec2(0, lanesH), true);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 o = ImGui::GetCursorScreenPos();
  float W = ImGui::GetContentRegionAvail().x - labelW;
  double vis = T->length / P.zoom;
  auto X = [&](double t) { return o.x + labelW + (float)(t / vis) * W; };
  auto Tof = [&](float x) { return std::clamp((double)(x - o.x - labelW) / W * vis, 0.0, T->length); };
  // ruler
  ImGui::SetCursorScreenPos(ImVec2(o.x + labelW, o.y));
  ImGui::InvisibleButton("##ruler", ImVec2(W, rowH));
  if (ImGui::IsItemActive()) seek(*d, Tof(ImGui::GetIO().MousePos.x), *T);
  dl->AddRectFilled(ImVec2(o.x + labelW, o.y), ImVec2(o.x + labelW + W, o.y + rowH), IM_COL32(40, 42, 50, 255));
  double step = vis > 60 ? 10 : vis > 20 ? 5 : vis > 6 ? 1 : 0.5;
  for (double t = 0; t <= vis + 1e-6; t += step) {
    dl->AddLine(ImVec2(X(t), o.y + rowH * 0.5f), ImVec2(X(t), o.y + rowH), IM_COL32(150, 150, 150, 255));
    dl->AddText(ImVec2(X(t) + 2, o.y), IM_COL32(170, 170, 170, 255), strf("%g", t).c_str());
  }
  for (auto& mk : T->markers) {
    dl->AddTriangleFilled(ImVec2(X(mk.t) - 5, o.y), ImVec2(X(mk.t) + 5, o.y), ImVec2(X(mk.t), o.y + 8), IM_COL32(120, 220, 255, 255));
    if (ImGui::IsMouseHoveringRect(ImVec2(X(mk.t) - 5, o.y), ImVec2(X(mk.t) + 5, o.y + 10))) ImGui::SetTooltip("%s", mk.name.c_str());
  }
  int removeTrack = -1;
  ImVec2 m = ImGui::GetIO().MousePos;
  for (size_t i = 0; i < T->tracks.size(); i++) {
    TlTrack& tr = T->tracks[i];
    float y = o.y + rowH * (float)(i + 1);
    ImGui::SetCursorScreenPos(ImVec2(o.x, y));
    ImGui::PushID((int)i);
    bool sel = P.track == (int)i;
    u32 bound = timelineSlotEntity(sc, *d, tr.target);
    std::string lbl = tr.label() + (bound || tr.target.empty() ? "" : "  (unbound)");
    if (ImGui::SmallButton("x")) removeTrack = (int)i;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("delete the track");
    ImGui::SameLine();
    ImGui::Checkbox("##mute", &tr.muted);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("muted");
    ImGui::SameLine();
    if (ImGui::Selectable(lbl.c_str(), sel, 0, ImVec2(labelW - ImGui::GetCursorScreenPos().x + o.x - 4, rowH - 2))) P.track = (int)i, P.key = -1;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", lbl.c_str());
    // the lane
    ImVec2 a(o.x + labelW, y), b(o.x + labelW + W, y + rowH - 2);
    dl->AddRectFilled(a, b, sel ? IM_COL32(48, 52, 64, 255) : IM_COL32(34, 36, 42, 255));
    ImGui::SetCursorScreenPos(a);
    ImGui::InvisibleButton("##lane", ImVec2(W, rowH - 2));
    bool laneHover = ImGui::IsItemHovered();
    for (size_t k = 0; k < tr.keys.size(); k++) {
      float kx = X(tr.keys[k].t), ky = y + rowH * 0.5f - 1;
      bool ks = sel && P.key == (int)k;
      u32 col = tr.type == TlTrackType::Property ? (tr.keys[k].interp == TlInterp::Constant ? IM_COL32(200, 120, 60, 255) : IM_COL32(220, 220, 220, 255))
                                                 : IM_COL32(120, 200, 255, 255);
      dl->AddQuadFilled(ImVec2(kx, ky - 6), ImVec2(kx + 6, ky), ImVec2(kx, ky + 6), ImVec2(kx - 6, ky), ks ? IM_COL32(255, 220, 80, 255) : col);
      if (tr.type != TlTrackType::Property && tr.keys[k].v.is_string())
        dl->AddText(ImVec2(kx + 7, ky - 7), IM_COL32(190, 190, 190, 255), tr.keys[k].v.get<std::string>().c_str());
      bool over = laneHover && std::abs(m.x - kx) < 7;
      if (over && ImGui::IsMouseClicked(0)) P.track = (int)i, P.key = (int)k, P.draggingKey = true;
      if (over && ImGui::IsMouseClicked(1)) {
        P.track = (int)i, P.key = (int)k;
        snprintf(P.valueEdit, sizeof P.valueEdit, "%s", tr.keys[k].v.dump().c_str());
        ImGui::OpenPopup("##keymenu");
      }
    }
    if (laneHover && ImGui::IsMouseDoubleClicked(0)) {   // a key here: the field's value now, else a value to type
      double t = std::round(Tof(m.x) * 30) / 30;
      json v = tr.type == TlTrackType::Active ? json(true) : tr.type == TlTrackType::Camera ? json(tr.target) : json("");
      if (tr.type == TlTrackType::Property)
        if (Entity* e = sc.get(bound)) tlGetField(*e, tr.component, tr.field, v);
      setKey(tr, t, v);
      timelineEdited(*T);
      P.dirty = true;
      P.track = (int)i;
    }
    if (ImGui::BeginPopup("##keymenu")) {
      if (P.key >= 0 && P.key < (int)tr.keys.size()) {
        TlKey& K = tr.keys[P.key];
        ImGui::Text("key at %.2f s", K.t);
        if (tr.type == TlTrackType::Property)
          for (TlInterp in : {TlInterp::Constant, TlInterp::Linear, TlInterp::Bezier})
            if (ImGui::MenuItem(tlInterpName(in), nullptr, K.interp == in)) K.interp = in, timelineEdited(*T), P.dirty = true;
        if (tr.type == TlTrackType::Property && ImGui::MenuItem("auto tangents")) K.in.clear(), K.out.clear(), timelineEdited(*T), P.dirty = true;
        ImGui::SetNextItemWidth(220);
        if (ImGui::InputText("value (json)", P.valueEdit, sizeof P.valueEdit, ImGuiInputTextFlags_EnterReturnsTrue)) {
          json v = json::parse(P.valueEdit, nullptr, false);
          K.v = v.is_discarded() ? json(std::string(P.valueEdit)) : v;
          timelineEdited(*T), P.dirty = true;
        }
        static char dataBuf[256];
        if (ImGui::IsWindowAppearing()) snprintf(dataBuf, sizeof dataBuf, "%s", K.data.dump().c_str());
        ImGui::SetNextItemWidth(220);
        if (ImGui::InputText("data (json)", dataBuf, sizeof dataBuf, ImGuiInputTextFlags_EnterReturnsTrue)) {
          json v = json::parse(dataBuf, nullptr, false);
          if (v.is_object()) K.data = v, timelineEdited(*T), P.dirty = true;
        }
        if (ImGui::MenuItem("delete")) tr.keys.erase(tr.keys.begin() + P.key), P.key = -1, timelineEdited(*T), P.dirty = true;
      }
      ImGui::EndPopup();
    }
    ImGui::PopID();
  }
  // dragging a key along its lane; Delete removes the selected one
  if (P.draggingKey) {
    if (ImGui::IsMouseDown(0) && P.track >= 0 && P.track < (int)T->tracks.size() && P.key >= 0 && P.key < (int)T->tracks[P.track].keys.size()) {
      TlKey& K = T->tracks[P.track].keys[P.key];
      double nt = std::round(Tof(m.x) * 30) / 30;
      if (std::abs(nt - K.t) > 1e-6 && ImGui::GetIO().MouseDragMaxDistanceSqr[0] > 9) K.t = nt, timelineEdited(*T), P.dirty = true;
    } else {
      P.draggingKey = false;
      if (P.track >= 0 && P.track < (int)T->tracks.size()) {
        double t = P.key >= 0 && P.key < (int)T->tracks[P.track].keys.size() ? T->tracks[P.track].keys[P.key].t : -1;
        T->tracks[P.track].sort();
        for (size_t k = 0; k < T->tracks[P.track].keys.size(); k++)
          if (T->tracks[P.track].keys[k].t == t) P.key = (int)k;
      }
    }
  }
  if (ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Delete) && P.track >= 0 && P.track < (int)T->tracks.size() && P.key >= 0 &&
      P.key < (int)T->tracks[P.track].keys.size()) {
    T->tracks[P.track].keys.erase(T->tracks[P.track].keys.begin() + P.key);
    P.key = -1, timelineEdited(*T), P.dirty = true;
  }
  // the playhead
  float hx = X(P.playhead);
  dl->AddLine(ImVec2(hx, o.y), ImVec2(hx, o.y + rowH * (float)(T->tracks.size() + 1)), IM_COL32(255, 220, 80, 255), 2);
  ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + rowH * (float)(T->tracks.size() + 1) + 4));
  ImGui::Dummy(ImVec2(1, 1));
  ImGui::EndChild();
  if (removeTrack >= 0) {
    T->tracks.erase(T->tracks.begin() + removeTrack);
    P.track = -1, P.key = -1, timelineEdited(*T), P.dirty = true;
  }
  if (curves && P.track < (int)T->tracks.size()) {
    ImGui::Text("Curves: %s  (drag keys and the white tangent handles; Alt splits a handle pair; right-click a key above for its interpolation)",
                T->tracks[P.track].label().c_str());
    curveEditor(*T, T->tracks[P.track], std::max(80.0f, ImGui::GetContentRegionAvail().y - 4));
  }
}

}  // namespace

void registerTimelineEditor() {
  editorAddPanel("Timeline", panel, "Content");
  registerCommand("timeline.panel", "timeline.panel [director] [track] [key]: show the Timeline panel on a Director (select a track and key)", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = a.size() > 1 ? (std::all_of(a[1].begin(), a[1].end(), ::isdigit) ? sc.get((u32)std::stoul(a[1])) : sc.find(a[1])) : nullptr;
    if (e && e->get<Director>()) P.director = e->id, editorSelect({e->id});
    if (a.size() > 2) P.track = std::stoi(a[2]);
    if (a.size() > 3) P.key = std::stoi(a[3]);
    runCommand("editor.panel Timeline on");
    return json{{"director", P.director}, {"track", P.track}, {"key", P.key}};
  });
  registerCommand("timeline.record", "timeline.record [on|off]: the Timeline panel's record mode (inspector changes become keys)", [](auto& a) {
    if (a.size() > 1) P.record = a[1] == "on", P.snap = json();
    return json{{"record", P.record}, {"playhead", P.playhead}};
  });
  registerCommand("timeline.playhead", "timeline.playhead <s>: move the Timeline panel's playhead (a preview in the editor)", [](auto& a) {
    Director* d = currentDirector();
    TimelineRef T = currentTimeline(d);
    if (!d || !T || a.size() < 2) return json{{"error", "select a Director with a timeline; timeline.playhead <s>"}};
    seek(*d, std::stod(a[1]), *T);
    return json{{"playhead", P.playhead}};
  });
}

}  // namespace kosmos
