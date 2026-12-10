// editor_undo.cpp: undo that is safe when a person and AI agents edit the same scene, plus the change feed.
// Ideas from Lumix world_editor.cpp (commands that merge, groups) and Esoterica's UndoStack (compound actions). Both
// are MIT. The code here is Kosmos's own: it diffs reflected JSON rather than keeping command objects.
//  - A step stores only what it touched. editorPushUndo(what) opens a step and notes every entity's JSON. The step
//    closes when the action is over:
//      * the mouse is up and no field is being dragged;
//      * the live API command has finished;
//      * the group ends;
//      * the next step opens.
//    Closing keeps the before/after JSON of the entities that changed, nothing else. What moves by itself every
//    frame is left out (a Body's spin, an orbit on rails, a DayCycle sun's position); the rest of their transform is
//    undoable like any other entity's.
//  - Each step has an author: 0 = the person at the editor, 1 = an AI agent (live API commands; live.cpp tags them).
//    A batch is one step. Quick repeats of the same edit on the same entities by the person merge into one step.
//  - Undo is selective. Ctrl+Z undoes the person's own last step, even with agent steps after it. An agent's `undo`
//    undoes the agent's own. Applying a step is a 3-way merge per field:
//      * a field goes back only if nobody changed it since;
//      * appended lists (terrain edit logs) keep the items added later;
//      * conflicts are skipped and reported.
//    So undoing one author's step never wipes another author's later edits.
//  - The History panel lists who did what. Any step can be undone or redone from there.
//  - Change feed: every closed step, undo, redo, selection change, scene switch and play/stop becomes an event. Agents
//    read them with `events` and GET /events?since=N&wait=S, so the person's edits reach them and theirs reach the
//    person.
#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>

#include <algorithm>
#include <deque>
#include <set>

#include "editor_internal.h"
#include "prefabs.h"

namespace kosmos {

namespace {
struct Open {
  bool on = false;
  UndoStep step;
  std::unordered_map<u32, json> before;
  json head;
  int tabUid = -1;
  double openedAt = 0;
};
Open g_open;
int g_groupDepth = 0;
std::string g_groupName;
int g_author = 0;
std::string g_who;
std::deque<json> g_events;
u64 g_eventSeq = 0;

json head(const Scene& sc) { return json{{"name", sc.name}, {"starId", std::to_string(sc.starId)}, {"activeFrame", sc.activeFrame}}; }
int tabUid() { return E.tabs.empty() || E.activeTab >= (int)E.tabs.size() ? -1 : E.tabs[E.activeTab].uid; }

// an entity's JSON without what moves by itself, and only that: a Body's rotation (its Spin turns it every frame), its
// position when it orbits a parent body on rails, a DayCycle sun's position. What the person set stays undoable: moving
// a star or an off-rails planet, turning a day-cycle sun, and every orbit/spin/day-cycle field (they are components).
json entityState(const Entity& e) {
  SaveScope mem(SaveFor::Memory);   // undo stays in this process: big immutable data (baked terrain) is kept by reference
  json j = entityToJson(e);
  if (const Body* b = e.get<Body>()) {
    j.erase("rot");
    const Entity* par = engine().scene.get(e.parent);
    if (b->onRails && par && par->get<Body>()) j.erase("pos");
  }
  if (e.get<DayCycle>()) j.erase("pos");
  return j;
}
std::unordered_map<u32, json> snapshot() {
  std::unordered_map<u32, json> m;
  for (auto& [id, e] : engine().scene.entities()) m[id] = entityState(*e);
  return m;
}

// the fields that differ between two entity states ("name", "pos", "RigidBody.size", "+Light", "-Script")
std::vector<std::string> changedPaths(const json& a, const json& b) {
  std::vector<std::string> r;
  if (a.is_null() || b.is_null()) return r;
  for (auto& k : {"name", "parent", "pos", "rot", "scale", "enabled", "tags"})   // (parity1: tags)
    if (a.value(k, json()) != b.value(k, json())) r.push_back(k);
  json ca = a.value("components", json::object()), cb = b.value("components", json::object());
  for (auto& [t, v] : ca.items()) {
    if (!cb.contains(t)) {
      r.push_back("-" + t);
      continue;
    }
    for (auto& [f, x] : v.items())
      if (cb[t].value(f, json()) != x) r.push_back(t + "." + f);
  }
  for (auto& [t, v] : cb.items())
    if (!ca.contains(t)) r.push_back("+" + t);
  return r;
}

void event(json ev) {
  ev["id"] = ++g_eventSeq;
  ev["time"] = engine().time;
  g_events.push_back(std::move(ev));
  while (g_events.size() > 2000) g_events.pop_front();
}
const char* authorName(int a) { return a == 1 ? "agent" : "human"; }

void stepEvents(const UndoStep& st, const char* kind) {   // kind: "edit", "undo", "redo"
  json ents = json::array();
  for (auto& ue : st.ents) {
    bool undo = strcmp(kind, "undo") == 0;
    const json& from = undo ? ue.after : ue.before;
    const json& to = undo ? ue.before : ue.after;
    std::string k = from.is_null() ? "created" : to.is_null() ? "deleted" : "changed";
    const json& any = to.is_null() ? from : to;
    json e{{"kind", k}, {"entity", ue.id}, {"name", any.value("name", std::string())}, {"author", authorName(st.author)}, {"step", st.seq},
           {"what", st.what}, {"via", kind}};
    if (k == "changed") e["fields"] = changedPaths(from, to);
    if (ents.size() < 50) event(e);
    ents.push_back(ue.id);
  }
  event(json{{"kind", strcmp(kind, "edit") == 0 ? "step" : kind}, {"step", st.seq}, {"what", st.what}, {"author", authorName(st.author)}, {"who", st.who},
             {"entities", ents}});
}

// ---- applying a step: a 3-way merge per field ------------------------------------------------------------------------
struct Merge {
  int conflicts = 0;
  std::vector<std::string> notes;
};
bool isPrefix(const json& a, const json& b) {   // a's items start b
  if (!a.is_array() || !b.is_array() || a.size() > b.size()) return false;
  for (size_t i = 0; i < a.size(); i++)
    if (a[i] != b[i]) return false;
  return true;
}
// one value: cur moves from `from` to `to` if nobody changed it since; appended lists keep items added since
void merge1(json& res, const std::string& key, const json& from, const json& to, const json& cur, bool curHas, const std::string& label, Merge& m) {
  if (from == to) return;
  if (!curHas && from.is_null()) {   // it did not exist then and does not now
    if (!to.is_null()) res[key] = to;
    return;
  }
  if (curHas && cur == from) {
    if (to.is_null()) res.erase(key);
    else res[key] = to;
    return;
  }
  if (curHas && from.is_array() && to.is_array() && cur.is_array()) {
    if (isPrefix(to, from) && isPrefix(from, cur)) {   // undo an append that others appended after
      json r = to;
      for (size_t i = from.size(); i < cur.size(); i++) r.push_back(cur[i]);
      res[key] = r;
      return;
    }
    if (isPrefix(from, to) && isPrefix(from, cur)) {   // redo an append on top of others' appends
      json r = cur;
      for (size_t i = from.size(); i < to.size(); i++) r.push_back(to[i]);
      res[key] = r;
      return;
    }
  }
  m.conflicts++;
  if (m.notes.size() < 6) m.notes.push_back(label);
}
json mergeEntity(const json& cur, const json& from, const json& to, Merge& m) {
  json res = cur;
  std::string nm = cur.value("name", std::string("?"));
  for (auto& k : {"name", "parent", "pos", "rot", "scale", "enabled", "tags"})   // (parity1: tags)
    merge1(res, k, from.value(k, json()), to.value(k, json()), cur.value(k, json()), cur.contains(k), nm + "." + k, m);
  json fc = from.value("components", json::object()), tc = to.value("components", json::object());
  json& rc = res["components"];
  if (!rc.is_object()) rc = json::object();
  std::set<std::string> types;
  for (auto& [t, v] : fc.items()) types.insert(t);
  for (auto& [t, v] : tc.items()) types.insert(t);
  for (auto& t : types) {
    bool inF = fc.contains(t), inT = tc.contains(t), inC = cur.contains("components") && cur["components"].contains(t);
    if (inF != inT) {   // the component itself was added or removed by the step
      if (!inT) {
        if (inC && cur["components"][t] == fc[t]) rc.erase(t);
        else if (inC) {
          m.conflicts++;
          if (m.notes.size() < 6) m.notes.push_back(nm + " " + t + " (changed since)");
          rc.erase(t);   // (removing what the step added: still done, the step's own component)
        }
      } else if (!inC) rc[t] = tc[t];
      continue;
    }
    if (!inC) {   // someone removed it since: leave it removed
      m.conflicts++;
      if (m.notes.size() < 6) m.notes.push_back(nm + " " + t + " (removed since)");
      continue;
    }
    json& r = rc[t];
    const json& cc = cur["components"][t];
    std::set<std::string> keys;
    for (auto& [k, v] : fc[t].items()) keys.insert(k);
    for (auto& [k, v] : tc[t].items()) keys.insert(k);
    for (auto& k : keys) merge1(r, k, fc[t].value(k, json()), tc[t].value(k, json()), cc.value(k, json()), cc.contains(k), nm + " " + t + "." + k, m);
  }
  return res;
}
void relink(Scene& sc) {
  u32 maxId = 0;
  for (auto& [id, e] : sc.entities()) e->children.clear(), maxId = std::max(maxId, id);
  for (auto& [id, e] : sc.entities())
    if (Entity* p = sc.get(e->parent)) p->children.push_back(id);
    else e->parent = 0;
  for (auto& [id, e] : sc.entities()) std::sort(e->children.begin(), e->children.end());
  sc.nextId = std::max(sc.nextId, maxId + 1);
  sc.revision++;
}
Merge applyStep(const UndoStep& st, bool undo) {
  Scene& sc = engine().scene;
  Merge m;
  std::vector<u32> destroy;
  for (auto& ue : st.ents) {
    const json& from = undo ? ue.after : ue.before;
    const json& to = undo ? ue.before : ue.after;
    Entity* e = sc.get(ue.id);
    if (to.is_null()) {   // it goes (made by the step being undone)
      if (e) {
        if (!from.is_null() && entityState(*e) != from) {
          m.conflicts++;
          if (m.notes.size() < 6) m.notes.push_back(e->name + " (changed since; removed anyway)");
        }
        destroy.push_back(ue.id);
      }
      continue;
    }
    if (!e) {   // it comes back
      sc.loadEntity(to);
      continue;
    }
    if (from.is_null()) {   // it should not exist yet, but does (someone made it again): merge onto what is there
      json res = mergeEntity(entityState(*e), json::object(), to, m);
      sc.loadEntity(res);
      continue;
    }
    sc.loadEntity(mergeEntity(entityState(*e), from, to, m));
  }
  for (u32 id : destroy) sc.destroy(id);
  json h = head(sc), hf = undo ? st.headAfter : st.headBefore, ht = undo ? st.headBefore : st.headAfter;
  if (ht.is_object() && hf.is_object() && h == hf) {
    sc.name = ht.value("name", sc.name);
    sc.starId = std::stoull(ht.value("starId", std::string("0")));
    sc.activeFrame = ht.value("activeFrame", 0u);
  }
  relink(sc);
  for (auto& f : st.files)   // files the step wrote (a prefab apply) as they were / will be
    if (f.is_object()) writeFile(f.value("path", std::string()), f.value(undo ? "before" : "after", std::string()));
  return m;
}

void reportMerge(const Merge& m, const char* verb, const UndoStep& st) {
  if (!m.conflicts) return;
  std::string s;
  for (auto& n : m.notes) s += (s.empty() ? "" : ", ") + n;
  toast(strf("%s \"%s\": kept %d later change%s by someone else (%s)", verb, st.what.c_str(), m.conflicts, m.conflicts > 1 ? "s" : "", s.c_str()), 2);
}

// ---- open and close ------------------------------------------------------------------------------------------------
void openStep(const std::string& what) {
  g_open = Open{};
  g_open.on = true;
  g_open.step.what = what;
  g_open.step.author = g_author;
  g_open.step.who = g_who;
  g_open.step.selection = E.selection;
  g_open.step.versionBefore = E.version;
  g_open.before = snapshot();
  g_open.head = head(engine().scene);
  g_open.tabUid = tabUid();
  g_open.openedAt = engine().time;
  markChanged();
  g_open.step.versionAfter = E.version;
}
bool sameEnts(const UndoStep& a, const UndoStep& b) {
  if (a.ents.size() != b.ents.size()) return false;
  for (size_t i = 0; i < a.ents.size(); i++)
    if (a.ents[i].id != b.ents[i].id || a.ents[i].before.is_null() != b.ents[i].before.is_null() || a.ents[i].after.is_null() != b.ents[i].after.is_null())
      return false;
  return true;
}
}  // namespace

void undoFinalize() {
  if (!g_open.on) return;
  g_open.on = false;
  Open o = std::move(g_open);
  g_open = Open{};
  Engine& en = engine();
  if (en.playing() || o.tabUid != tabUid()) {   // play started or another scene is showing: not an edit of this one
    E.version = o.step.versionBefore;
    return;
  }
  auto after = snapshot();
  {   // live prefabs: an edit inside an instance changes that instance's overrides (its root, in this same step)
    std::vector<u32> changed;
    for (auto& [id, j] : o.before)
      if (auto a = after.find(id); a == after.end() || a->second != j) changed.push_back(id);
    for (auto& [id, j] : after)
      if (!o.before.count(id)) changed.push_back(id);
    if (!changed.empty())
      for (u32 r : prefabs::noteEdits(en.scene, changed, o.before))
        if (Entity* re = en.scene.get(r)) after[r] = entityState(*re);
  }
  UndoStep& st = o.step;
  std::vector<u32> ids;
  for (auto& [id, j] : o.before) ids.push_back(id);
  for (auto& [id, j] : after)
    if (!o.before.count(id)) ids.push_back(id);
  std::sort(ids.begin(), ids.end());
  for (u32 id : ids) {
    auto b = o.before.find(id);
    auto a = after.find(id);
    json bj = b == o.before.end() ? json() : std::move(b->second), aj = a == after.end() ? json() : std::move(a->second);
    if (bj != aj) st.ents.push_back({id, std::move(bj), std::move(aj)});
  }
  json h = head(en.scene);
  if (h != o.head) {
    st.headBefore = o.head;
    st.headAfter = h;
  }
  if (st.ents.empty() && st.headBefore.is_null() && st.files.empty()) {   // nothing changed after all: no step, not unsaved
    if (E.version == st.versionAfter) E.version = st.versionBefore;
    return;
  }
  st.time = en.time;
  // the person repeating the same edit on the same entities within a second: one step
  if (st.author == 0 && !E.undo.empty()) {
    UndoStep& prev = E.undo.back();
    if (prev.author == 0 && prev.what == st.what && sameEnts(prev, st) && st.time - prev.time < 1.0 && prev.headBefore.is_null() &&
        st.headBefore.is_null() && prev.seq == E.undoSeq && st.files.empty() && prev.files.empty()) {
      for (size_t i = 0; i < st.ents.size(); i++) prev.ents[i].after = std::move(st.ents[i].after);
      prev.time = st.time;
      prev.versionAfter = st.versionAfter;
      stepEvents(prev, "edit");
      return;
    }
  }
  st.seq = ++E.undoSeq;
  std::erase_if(E.redo, [&](const UndoStep& r) { return r.author == st.author; });   // a new edit drops the author's redo
  stepEvents(st, "edit");
  E.undo.push_back(std::move(st));
  if (E.undo.size() > 100) E.undo.erase(E.undo.begin());
}

void undoFrameEnd() {   // the person's step closes when nothing is being held or dragged any more
  if (!g_open.on || g_groupDepth > 0 || g_open.step.author != 0) return;
  bool busy = ImGui::IsAnyItemActive() || ImGui::IsMouseDown(0) || ImGui::IsMouseDown(1) || ImGuizmo::IsUsing() || E.stroking;
  if (!busy) undoFinalize();
}

// ---- the public API (app.h) -------------------------------------------------------------------------------------------
void markChanged() { E.version = E.nextVersion++; }
void editorPushUndo(const char* what) {
  if (engine().playing()) return;   // play mode has its own restore
  if (g_groupDepth > 0) {           // a group: one step from its first change to its end
    if (!g_open.on) openStep(g_groupName);
    return;
  }
  undoFinalize();
  openStep(what);
}
void editorBeginUndoGroup(const std::string& what) {
  if (g_groupDepth++ == 0) {
    undoFinalize();
    g_groupName = what;
  }
}
void editorEndUndoGroup() {
  if (g_groupDepth <= 0) return;
  if (--g_groupDepth == 0) undoFinalize();
}
// a file the open step writes (prefab_live.cpp's apply): undo puts the old text back
void editorUndoFile(const std::string& absPath, const std::string& before, const std::string& after) {
  if (!g_open.on || before == after) return;
  g_open.step.files.push_back(json{{"path", absPath}, {"before", before}, {"after", after}});
}
void editorSetAuthor(int author, const std::string& who) {
  if (author != g_author) undoFinalize();   // (a person's half-done step stays theirs)
  g_author = author;
  g_who = who;
}
int editorAuthor() { return g_author; }

static bool undoAt(size_t i) {
  if (i >= E.undo.size() || engine().playing()) return false;
  UndoStep st = std::move(E.undo[i]);
  bool top = i + 1 == E.undo.size();
  E.undo.erase(E.undo.begin() + i);
  Merge m = applyStep(st, true);
  if (top) E.version = st.versionBefore;
  else markChanged();
  selectSet(st.selection);
  KLOG("undo: %s%s", st.author ? "(AI) " : "", st.what.c_str());
  reportMerge(m, "Undo", st);
  stepEvents(st, "undo");
  E.redo.push_back(std::move(st));
  return true;
}
static bool redoAt(size_t i) {
  if (i >= E.redo.size() || engine().playing()) return false;
  UndoStep st = std::move(E.redo[i]);
  E.redo.erase(E.redo.begin() + i);
  Merge m = applyStep(st, false);
  if (E.version == st.versionBefore) E.version = st.versionAfter;
  else markChanged();
  std::vector<u32> sel;
  for (auto& ue : st.ents)
    if (!ue.after.is_null() && sel.size() < 64) sel.push_back(ue.id);
  if (!sel.empty() && sel.size() < 8) selectSet(sel);
  KLOG("redo: %s%s", st.author ? "(AI) " : "", st.what.c_str());
  reportMerge(m, "Redo", st);
  stepEvents(st, "redo");
  E.undo.push_back(std::move(st));
  return true;
}
// author: -1 anyone's last, else that author's last (the person's Ctrl+Z skips the agents' later steps)
bool editorUndoBy(int author) {
  undoFinalize();
  for (size_t i = E.undo.size(); i-- > 0;)
    if (author < 0 || E.undo[i].author == author) return undoAt(i);
  return false;
}
bool editorRedoBy(int author) {
  undoFinalize();
  for (size_t i = E.redo.size(); i-- > 0;)
    if (author < 0 || E.redo[i].author == author) return redoAt(i);
  return false;
}
static int defaultAuthor() { return g_author == 0 && !settings().value("undoOwnOnly", true) ? -1 : g_author; }
bool editorUndo() { return editorUndoBy(defaultAuthor()); }
bool editorRedo() { return editorRedoBy(defaultAuthor()); }
bool canUndo() {
  int a = defaultAuthor();
  for (auto& s : E.undo)
    if (a < 0 || s.author == a) return true;
  return g_open.on;
}
bool canRedo() {
  int a = defaultAuthor();
  for (auto& s : E.redo)
    if (a < 0 || s.author == a) return true;
  return false;
}
std::string undoLabel(bool redo) {   // "Undo: move Box" for the Edit menu
  int a = defaultAuthor();
  auto& v = redo ? E.redo : E.undo;
  for (size_t i = v.size(); i-- > 0;)
    if (a < 0 || v[i].author == a) return (v[i].author ? "AI: " : "") + v[i].what;
  return "";
}

// ---- events ---------------------------------------------------------------------------------------------------------
void editorEvent(const json& ev) { event(ev); }
json eventsSince(u64 since, size_t max) {
  json r = json::array();
  for (auto& e : g_events)
    if (e.value("id", (u64)0) > since && r.size() < max) r.push_back(e);
  return r;
}
u64 eventsLast() { return g_eventSeq; }

void undoWatchFrame() {   // selection, scene and play changes -> events
  Engine& en = engine();
  static std::vector<u32> sel;
  static std::string scene;
  static bool playing = false;
  if (E.selection != sel) {
    sel = E.selection;
    json names = json::array();
    for (u32 id : sel)
      if (Entity* e = en.scene.get(id)) names.push_back(e->name);
    event(json{{"kind", "selection"}, {"ids", sel}, {"names", names}, {"author", en.agentTime == en.time ? "agent" : "human"}});
  }
  std::string sk = strf("%d|", tabUid()) + en.scene.path + "|" + en.scene.name;
  if (sk != scene) {
    bool first = scene.empty();
    scene = sk;
    if (!first) event(json{{"kind", "scene"}, {"name", en.scene.name}, {"path", en.scene.path}, {"tab", E.activeTab}});
  }
  if (en.playing() != playing) {
    playing = en.playing();
    event(json{{"kind", playing ? "play" : "stop"}});
  }
}

// ---- the History panel ----------------------------------------------------------------------------------------------
static std::string agoText(double t) {
  double a = engine().time - t;
  return a < 60 ? strf("%.0f s ago", a) : a < 3600 ? strf("%.0f min ago", a / 60) : strf("%.1f h ago", a / 3600);
}
static std::string entNames(const UndoStep& st) {
  std::string s;
  for (size_t i = 0; i < st.ents.size() && i < 3; i++) {
    const json& j = st.ents[i].after.is_null() ? st.ents[i].before : st.ents[i].after;
    s += (s.empty() ? "" : ", ") + j.value("name", std::string("?"));
  }
  if (st.ents.size() > 3) s += strf(" +%d", (int)st.ents.size() - 3);
  return s;
}

void panelHistory() {
  if (!E.showHistory) return;
  dockFirstTime("History", "Stats");
  if (ImGui::Begin("History", &E.showHistory)) {
    bool own = settings().value("undoOwnOnly", true);
    if (ImGui::Checkbox("Ctrl+Z undoes only my own steps", &own)) settings()["undoOwnOnly"] = own;
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("On: your Ctrl+Z skips an AI agent's later steps and never wipes them.\nOff: Ctrl+Z undoes the latest step, whoever made it.");
    static bool mineOnly = false;
    ImGui::SameLine();
    ImGui::Checkbox("show only mine", &mineOnly);
    ImGui::TextDisabled("%d steps, %d undone. Click a row to select its entities.", (int)E.undo.size(), (int)E.redo.size());
    ImGui::Separator();
    struct Row {
      const UndoStep* st;
      bool undone;
      size_t index;
    };
    std::vector<Row> rows;
    for (size_t i = 0; i < E.undo.size(); i++) rows.push_back({&E.undo[i], false, i});
    for (size_t i = 0; i < E.redo.size(); i++) rows.push_back({&E.redo[i], true, i});
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.st->seq > b.st->seq; });
    int doUndo = -1, doRedo = -1;
    if (ImGui::BeginTable("hist", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("who", ImGuiTableColumnFlags_WidthFixed, 34);
      ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthStretch, 3);
      ImGui::TableSetupColumn("when", ImGuiTableColumnFlags_WidthFixed, 74);
      ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 46);
      if (g_open.on) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextColored(g_open.step.author ? ImVec4(0.45f, 0.95f, 0.85f, 1) : ImVec4(0.6f, 0.8f, 1, 1), g_open.step.author ? "AI" : "You");
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s (in progress)", g_open.step.what.c_str());
      }
      for (auto& r : rows) {
        const UndoStep& st = *r.st;
        if (mineOnly && st.author != 0) continue;
        ImGui::PushID((int)st.seq);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImVec4 who = st.author ? ImVec4(0.45f, 0.95f, 0.85f, r.undone ? 0.45f : 1) : ImVec4(0.6f, 0.8f, 1, r.undone ? 0.45f : 1);
        ImGui::TextColored(who, st.author ? "AI" : "You");
        ImGui::TableNextColumn();
        if (r.undone) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
        std::string label = st.what + (st.ents.empty() ? "" : "  -  " + entNames(st)) + (r.undone ? "  (undone)" : "");
        if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap)) {
          std::vector<u32> ids;
          for (auto& ue : st.ents)
            if (engine().scene.get(ue.id)) ids.push_back(ue.id);
          selectSet(ids);
        }
        if (r.undone) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
          std::string tip = (st.author ? "By an AI agent" + (st.who.empty() ? std::string() : " (" + st.who + ")") : std::string("By you")) + "\n";
          for (size_t i = 0; i < st.ents.size() && i < 12; i++) {
            auto& ue = st.ents[i];
            const json& any = ue.after.is_null() ? ue.before : ue.after;
            tip += "\n" + any.value("name", std::string("?")) + strf(" #%u: ", ue.id);
            if (ue.before.is_null()) tip += "created";
            else if (ue.after.is_null()) tip += "deleted";
            else {
              auto f = changedPaths(ue.before, ue.after);
              for (size_t k = 0; k < f.size() && k < 6; k++) tip += (k ? ", " : "") + f[k];
            }
          }
          ImGui::SetTooltip("%s", tip.c_str());
        }
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", agoText(st.time).c_str());
        ImGui::TableNextColumn();
        if (!r.undone && ImGui::SmallButton("Undo")) doUndo = (int)r.index;
        if (r.undone && ImGui::SmallButton("Redo")) doRedo = (int)r.index;
        ImGui::PopID();
      }
      ImGui::EndTable();
    }
    if (doUndo >= 0) undoAt((size_t)doUndo);
    if (doRedo >= 0) redoAt((size_t)doRedo);
  }
  ImGui::End();
}

// ---- commands -------------------------------------------------------------------------------------------------------
static json stepJson(const UndoStep& st, bool undone) {
  json e = json::array();
  for (auto& ue : st.ents) {
    const json& any = ue.after.is_null() ? ue.before : ue.after;
    json x{{"id", ue.id}, {"name", any.value("name", std::string())}};
    x["change"] = ue.before.is_null() ? "created" : ue.after.is_null() ? "deleted" : "changed";
    if (!ue.before.is_null() && !ue.after.is_null()) x["fields"] = changedPaths(ue.before, ue.after);
    e.push_back(x);
  }
  return json{{"step", st.seq}, {"what", st.what}, {"author", authorName(st.author)}, {"who", st.who}, {"undone", undone}, {"ago", engine().time - st.time}, {"entities", e}};
}

void registerUndoCommands() {
  auto parse = [](const std::vector<std::string>& a, bool redo) -> json {
    std::string w = a.size() > 1 ? a[1] : "";
    bool ok;
    if (w == "any" || w == "last") ok = redo ? editorRedoBy(-1) : editorUndoBy(-1);
    else if (w == "human" || w == "person") ok = redo ? editorRedoBy(0) : editorUndoBy(0);
    else if (w == "agent" || w == "ai") ok = redo ? editorRedoBy(1) : editorUndoBy(1);
    else if (!w.empty() && std::all_of(w.begin(), w.end(), ::isdigit)) {   // a step by its number (history)
      u64 seq = std::stoull(w);
      ok = false;
      auto& v = redo ? E.redo : E.undo;
      for (size_t i = 0; i < v.size(); i++)
        if (v[i].seq == seq) {
          ok = redo ? redoAt(i) : undoAt(i);
          break;
        }
    } else ok = redo ? editorRedo() : editorUndo();
    return json{{redo ? "redone" : "undone", ok}, {"undo", undoLabel(false)}, {"redo", undoLabel(true)}};
  };
  registerCommand("undo", "undo [mine|any|human|agent|<step>]: undo a step. Default: the caller's own last one (an agent's undo never takes back the "
                          "person's work, and the other way round); a step number from `history` undoes that one",
                  [parse](auto& a) { return parse(a, false); });
  registerCommand("redo", "redo [mine|any|human|agent|<step>]: redo an undone step (default: the caller's own last one)", [parse](auto& a) { return parse(a, true); });
  registerCommand("history", "history [n]: the undo history, newest first: step number, what, author (human|agent), entities and fields", [](auto& a) {
    size_t n = a.size() > 1 ? std::stoul(a[1]) : 20;
    std::vector<std::pair<u64, json>> all;
    for (auto& s : E.undo) all.push_back({s.seq, stepJson(s, false)});
    for (auto& s : E.redo) all.push_back({s.seq, stepJson(s, true)});
    std::sort(all.begin(), all.end(), [](auto& x, auto& y) { return x.first > y.first; });
    json r = json::array();
    for (size_t i = 0; i < all.size() && i < n; i++) r.push_back(all[i].second);
    return r;
  });
  registerCommand("events", "events [since] [wait seconds]: the change feed: entities created/changed/deleted (with author and fields), "
                            "selection, scene, undo/redo, play/stop. Also GET /events?since=N&wait=S",
                  [](auto& a) {
    u64 since = a.size() > 1 ? std::stoull(a[1]) : (eventsLast() > 50 ? eventsLast() - 50 : 0);
    double wait = a.size() > 2 ? std::stod(a[2]) : 0;
    json ev = eventsSince(since, 500);
    json r{{"last", eventsLast()}, {"events", ev}};
    if (ev.empty() && wait > 0) {   // the live API asks again every frame until something happens or the time is up
      static std::unordered_map<std::string, double> until;
      std::string key = commandLine();
      double now = nowSeconds();
      auto it = until.find(key);
      if (it == until.end()) it = until.emplace(key, now + std::min(wait, 60.0)).first;
      if (now < it->second) r["_poll"] = key;
      else until.erase(it);
    }
    return r;
  });
}

}  // namespace kosmos
