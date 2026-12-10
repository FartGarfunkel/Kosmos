// prefab_live.cpp: live prefabs (prefabs.h): instances that follow their prefab file, overrides, nesting, variants.
// The model is Unity's (instances are real entities + a list of property modifications) with Godot's recursive scene
// inheritance for nested prefabs and variants; the code is Kosmos's own (reflected JSON, diffed per path).
#include <imgui.h>

#include <algorithm>
#include <filesystem>
#include <set>

#include "editor_internal.h"
#include "prefabs.h"

namespace kosmos {
void editorUndoFile(const std::string& absPath, const std::string& before, const std::string& after);   // editor_undo.cpp
}

namespace kosmos::prefabs {

namespace {
using Deps = std::vector<std::pair<std::string, i64>>;
struct Cached {
  json doc;
  Deps deps;
};
std::unordered_map<std::string, Cached> g_cache;   // resolved prefab files by absolute path
int g_quiet = 0;                                    // syncing, applying, reverting: edits are not overrides
std::unordered_map<u64, std::string> g_synced;      // instance root guid -> the files' state it was last synced with

std::string absOf(const std::string& rel) {
  if (rel.empty() || isAbsPath(rel)) return rel;   // (C:/... on Windows too)
  std::string p = paths::projectFile(rel);
  if (fileExists(p)) return p;
  std::string r = paths::root() + "/" + rel;
  return fileExists(r) ? r : p;
}
std::string relOf(const std::string& abs) {
  const std::string& pr = paths::project();
  if (!pr.empty() && abs.rfind(pr + "/", 0) == 0) return abs.substr(pr.size() + 1);
  if (abs.rfind(paths::root() + "/", 0) == 0) return abs.substr(paths::root().size() + 1);
  return abs;
}
bool depsValid(const Deps& d) {
  for (auto& [f, m] : d)
    if (fileMTime(f) != m) return false;
  return true;
}
std::string stampOf(const Deps& d) {
  std::string s;
  for (auto& [f, m] : d) s += f + ":" + std::to_string(m) + ";";
  return s;
}
PrefabLink* linkOf(const Scene& sc, u32 id) {
  Entity* e = sc.get(id);
  PrefabLink* l = e ? e->get<PrefabLink>() : nullptr;
  return l && !l->path.empty() ? l : nullptr;
}
std::unordered_map<int, u32> inverse(const PrefabLink& l) {
  std::unordered_map<int, u32> inv;
  for (auto& [k, v] : l.parts.items())
    if (v.is_number()) inv[v.get<int>()] = (u32)std::strtoul(k.c_str(), nullptr, 10);
  return inv;
}
int pidOf(const PrefabLink& l, u32 id) {
  auto it = l.parts.find(std::to_string(id));
  return it != l.parts.end() && it->is_number() ? it->get<int>() : -1;
}
std::map<int, const json*> byPid(const json& doc) {
  std::map<int, const json*> m;   // (pointers into doc itself: never into a copy)
  if (auto it = doc.find("entities"); it != doc.end() && it->is_array())
    for (auto& e : *it) m[e.value("id", 0)] = &e;
  return m;
}
// the override paths of one prefab entity, from the root's list
std::set<std::string> ovFor(const PrefabLink& l, int pid) {
  std::set<std::string> s;
  std::string pre = std::to_string(pid) + "|";
  for (auto& o : l.overrides)
    if (o.is_string() && o.get<std::string>().rfind(pre, 0) == 0) s.insert(o.get<std::string>().substr(pre.size()));
  return s;
}
// roots of instances that no other instance holds (a nested one is updated through its outer prefab)
std::vector<u32> outermostRoots(const Scene& sc) {
  std::vector<u32> r;
  for (auto& [id, e] : sc.entities()) {
    if (!linkOf(sc, id)) continue;
    bool inner = false;
    for (const Entity* p = sc.get(e->parent); p && !inner; p = sc.get(p->parent)) inner = linkOf(sc, p->id) != nullptr;
    if (!inner) r.push_back(id);
  }
  std::sort(r.begin(), r.end());
  return r;
}
void relinkAll(Scene& sc) {
  for (auto& [id, e] : sc.entities()) e->children.clear();
  for (auto& [id, e] : sc.entities())
    if (Entity* p = sc.get(e->parent)) p->children.push_back(id);
    else e->parent = 0;
  for (auto& [id, e] : sc.entities()) std::sort(e->children.begin(), e->children.end());
  sc.revision++;
}
// a nested link's parts: prefab ids (keys) -> this instance's entity ids
json remapParts(const json& parts, const std::unordered_map<int, u32>& inv) {
  json out = json::object();
  for (auto& [k, v] : parts.items())
    if (auto it = inv.find(std::atoi(k.c_str())); it != inv.end()) out[std::to_string(it->second)] = v;
  return out;
}

const char* kEntityKeys[] = {"name", "enabled", "scale", "pos", "rot", "parent"};
bool placement(const char* k) { return !strcmp(k, "pos") || !strcmp(k, "rot") || !strcmp(k, "parent"); }

// what of an instance entity (cur) differs from its prefab entity (pj)
std::set<std::string> diffEntity(const json& cur, const json& pj, bool isRoot, const std::unordered_map<int, u32>& inv) {
  std::set<std::string> d;
  for (const char* k : kEntityKeys) {
    if (isRoot && placement(k)) continue;
    json want = pj.value(k, json());
    if (!strcmp(k, "parent")) {
      auto it = inv.find(pj.value("parent", 0));
      if (it == inv.end()) continue;
      want = it->second;
    }
    if (cur.value(k, json()) != want) d.insert(k);
  }
  json cc = cur.value("components", json::object()), pc = pj.value("components", json::object());
  for (auto& [t, v] : cc.items()) {
    if (isRoot && t == "PrefabLink") continue;   // (the instance's own link)
    if (!pc.contains(t)) {
      d.insert("+" + t);
      continue;
    }
    for (auto& [f, x] : v.items()) {
      if (t == "PrefabLink" && f == "parts") continue;
      if (pc[t].value(f, json()) != x) d.insert(t + "." + f);
    }
  }
  for (auto& [t, v] : pc.items())
    if (!(isRoot && t == "PrefabLink") && !cc.contains(t)) d.insert("-" + t);
  return d;
}

// the instance entity with the prefab's values where it did not override them
json mergeEntity(const json& cur, const json& pj, const std::set<std::string>& ov, bool isRoot, const std::unordered_map<int, u32>& inv) {
  json m = cur;
  for (const char* k : kEntityKeys) {
    if ((isRoot && placement(k)) || ov.count(k) || !pj.contains(k)) continue;
    if (!strcmp(k, "parent")) {
      if (auto it = inv.find(pj.value("parent", 0)); it != inv.end()) m["parent"] = it->second;
      continue;
    }
    m[k] = pj[k];
  }
  json& mc = m["components"];
  if (!mc.is_object()) mc = json::object();
  json pc = pj.value("components", json::object());
  for (auto& [t, v] : pc.items()) {
    if (isRoot && t == "PrefabLink") continue;
    if (ov.count("-" + t)) continue;   // removed on this instance
    if (!mc.contains(t)) mc[t] = v;
    else
      for (auto& [f, x] : v.items())
        if (!ov.count(t + "." + f)) mc[t][f] = x;
    if (t == "PrefabLink" && mc[t].contains("parts")) mc[t]["parts"] = remapParts(v.value("parts", json::object()), inv);
  }
  std::vector<std::string> drop;
  for (auto& [t, v] : mc.items())
    if (!(isRoot && t == "PrefabLink") && !pc.contains(t) && !ov.count("+" + t)) drop.push_back(t);
  for (auto& t : drop) mc.erase(t);
  return m;
}

json resolvedImpl(const std::string& path, Deps& deps, int depth, std::set<std::string>& visiting);
bool syncImpl(Scene& sc, u32 root, Deps& deps, int depth, std::set<std::string>& visiting);

// an older link (a path only) or a fresh one: match the instance to the prefab by structure (children by name, in order)
void adopt(Scene& sc, u32 root, PrefabLink& l, const json& P) {
  auto pe = byPid(P);
  std::map<int, std::vector<int>> kids;
  for (auto& [pid, j] : pe) kids[j->value("parent", 0)].push_back(pid);
  std::function<void(u32, int)> walk = [&](u32 iid, int pid) {
    l.parts[std::to_string(iid)] = pid;
    Entity* e = sc.get(iid);
    if (!e) return;
    std::vector<u32> free(e->children.begin(), e->children.end());
    for (int cp : kids[pid]) {
      std::string n = pe[cp]->value("name", std::string());
      for (size_t i = 0; i < free.size(); i++)
        if (Entity* c = sc.get(free[i]); c && c->name == n) {
          u32 cid = free[i];
          free.erase(free.begin() + i);
          walk(cid, cp);
          break;
        }
    }
  };
  walk(root, P.value("root", 0));
}

bool refreshImpl(Scene& sc, u32 root, const json& P) {
  PrefabLink* l = linkOf(sc, root);
  if (!l || P.is_null()) return false;
  auto pe = byPid(P);
  auto inv = inverse(*l);
  int proot = P.value("root", 0);
  std::vector<std::string> ov;
  for (auto& [pid, pj] : pe) {
    auto it = inv.find(pid);
    Entity* e = it == inv.end() ? nullptr : sc.get(it->second);
    if (!e) {
      if (it != inv.end()) ov.push_back(std::to_string(pid) + "|-entity");   // deleted from this instance
      continue;
    }
    for (auto& p : diffEntity(entityToJson(*e), *pj, pid == proot, inv)) ov.push_back(std::to_string(pid) + "|" + p);
  }
  std::sort(ov.begin(), ov.end());
  json nv = json::array();
  for (auto& s : ov) nv.push_back(s);
  if (nv == l->overrides) return false;
  l->overrides = nv;
  return true;
}

bool syncImpl(Scene& sc, u32 root, Deps& deps, int depth, std::set<std::string>& visiting) {
  PrefabLink* l = linkOf(sc, root);
  if (!l) return false;
  json P = resolvedImpl(l->path, deps, depth, visiting);
  if (P.is_null()) return false;
  if (l->parts.empty()) {   // an older or fresh link: what differs now is the instance's own (nothing is overwritten)
    adopt(sc, root, *l, P);
    refreshImpl(sc, root, P);
    return true;
  }
  auto pe = byPid(P);
  int proot = P.value("root", 0);
  bool changed = false;
  // entities the prefab no longer has
  std::vector<std::string> gone;
  for (auto& [k, v] : l->parts.items())
    if (!v.is_number() || !pe.count(v.get<int>())) gone.push_back(k);
  for (auto& k : gone) {
    u32 iid = (u32)std::strtoul(k.c_str(), nullptr, 10);
    if (iid != root && sc.get(iid)) sc.destroy(iid);
    l->parts.erase(k);
    changed = true;
  }
  auto inv = inverse(*l);
  // the ones both have: the prefab's values where the instance did not override them
  for (auto& [pid, pj] : pe) {
    auto it = inv.find(pid);
    Entity* e = it == inv.end() ? nullptr : sc.get(it->second);
    if (!e) continue;
    json cur = entityToJson(*e);
    json m = mergeEntity(cur, *pj, ovFor(*l, pid), pid == proot, inv);
    if (m != cur) {
      sc.loadEntity(m);
      changed = true;
    }
  }
  // new in the prefab (not deleted on purpose): made under their parent, a subtree at a time
  for (bool progress = true; progress;) {
    progress = false;
    for (auto& [pid, pj] : pe) {
      if (inv.count(pid) && sc.get(inv[pid])) continue;
      if (inv.count(pid) && ovFor(*l, pid).count("-entity")) continue;
      int ppid = pj->value("parent", 0);
      if (!inv.count(ppid) || !sc.get(inv[ppid])) continue;
      json ents = json::array();
      std::vector<int> stack{pid};
      while (!stack.empty()) {
        int q = stack.back();
        stack.pop_back();
        ents.push_back(*pe[q]);
        for (auto& [c, cj] : pe)
          if (cj->value("parent", 0) == q && !(inv.count(c) && sc.get(inv[c]))) stack.push_back(c);
      }
      std::unordered_map<u32, u32> remap;
      const json& pp = (*pj)["pos"];
      sc.instantiate(json{{"root", pid}, {"entities", ents}}, inv[ppid], dvec3(pp[0].get<double>(), pp[1].get<double>(), pp[2].get<double>()), &remap);
      for (auto& [o, n] : remap) {
        l->parts[std::to_string(n)] = (int)o;
        inv[(int)o] = n;
      }
      changed = progress = true;
      break;
    }
  }
  if (changed) relinkAll(sc);
  return changed;
}

json resolvedImpl(const std::string& path, Deps& deps, int depth, std::set<std::string>& visiting) {
  std::string abs = absOf(path);
  if (auto it = g_cache.find(abs); it != g_cache.end() && depsValid(it->second.deps)) {
    deps.insert(deps.end(), it->second.deps.begin(), it->second.deps.end());
    return it->second.doc;
  }
  json raw;
  if (abs.empty() || !fileExists(abs) || !loadJson(abs, raw) || !raw.is_object() || !raw.contains("entities")) return nullptr;
  Deps mine{{abs, fileMTime(abs)}};
  bool nested = false;
  for (auto& e : raw["entities"])
    if (e.contains("components") && e["components"].contains("PrefabLink") && !e["components"]["PrefabLink"].value("path", std::string()).empty()) nested = true;
  json out = raw;
  if (nested && depth < 8 && !visiting.count(abs)) {   // its own instances (nested prefabs, a variant's base) first
    visiting.insert(abs);
    Scene tmp;
    json d = raw;
    d["name"] = "prefab";
    tmp.load(d);
    for (u32 r : outermostRoots(tmp)) syncImpl(tmp, r, mine, depth + 1, visiting);
    out = tmp.saveSubtree(raw.value("root", 0u));
    tmp.clear();
    visiting.erase(abs);
  }
  g_cache[abs] = {out, mine};
  deps.insert(deps.end(), mine.begin(), mine.end());
  return out;
}

void forget(const std::string& abs) { g_cache.erase(abs); }

// one path's value from an instance entity's JSON into a prefab entity's JSON
void copyPath(json& to, const json& from, const std::string& p, bool isRoot) {
  if (p == "-entity" || p.empty()) return;
  if (p[0] == '+' || p[0] == '-') {
    std::string t = p.substr(1);
    if (isRoot && t == "PrefabLink") return;
    if (p[0] == '+' && from["components"].contains(t)) to["components"][t] = from["components"][t];
    if (p[0] == '-') to["components"].erase(t);
    return;
  }
  if (size_t d = p.find('.'); d != std::string::npos) {
    std::string t = p.substr(0, d), f = p.substr(d + 1);
    if (from["components"].contains(t) && to["components"].contains(t)) to["components"][t][f] = from["components"][t].value(f, json());
    return;
  }
  if (isRoot && placement(p.c_str())) return;
  if (p != "parent") to[p] = from.value(p, json());
}

std::string fileText(const std::string& abs) {
  std::string s;
  readFile(abs, s);
  return s;
}
}  // namespace

// ---- the API ----------------------------------------------------------------------------------------------------------
bool where(const Scene& sc, u32 entity, Where& w) {
  u32 top = 0;
  for (const Entity* e = sc.get(entity); e; e = sc.get(e->parent))
    if (linkOf(sc, e->id)) top = e->id;
  if (!top) return false;
  PrefabLink* l = linkOf(sc, top);
  w.root = top;
  w.pid = pidOf(*l, entity);
  w.path = l->path;
  return true;
}

json resolved(const std::string& path) {
  Deps d;
  std::set<std::string> v;
  return resolvedImpl(path, d, 0, v);
}

u32 instantiate(Scene& sc, const std::string& path, u32 parent, dvec3 local) {
  json P = resolved(path);
  if (P.is_null()) return 0;
  std::unordered_map<u32, u32> remap;
  u32 id = sc.instantiate(P, parent, local, &remap);
  Entity* e = sc.get(id);
  if (!e) return 0;
  PrefabLink* l = e->get<PrefabLink>();
  if (!l) l = static_cast<PrefabLink*>(sc.addComponent(e, "PrefabLink"));
  l->path = relOf(absOf(path));
  l->parts = json::object();
  l->overrides = json::array();
  for (auto& [o, n] : remap) l->parts[std::to_string(n)] = (int)o;
  return id;
}

bool sync(Scene& sc, u32 root) {
  Deps d;
  std::set<std::string> v;
  g_quiet++;
  bool ch = syncImpl(sc, root, d, 0, v);
  g_quiet--;
  if (Entity* e = sc.get(root)) g_synced[e->guid] = stampOf(d);
  return ch;
}

int syncAll(Scene& sc, const std::string& path) {
  int n = 0;
  for (u32 r : outermostRoots(sc))
    if (path.empty() || absOf(linkOf(sc, r)->path) == absOf(path)) n += sync(sc, r) ? 1 : 0;
  return n;
}

bool refreshOverrides(Scene& sc, u32 root) {
  PrefabLink* l = linkOf(sc, root);
  return l && refreshImpl(sc, root, resolved(l->path));
}

std::vector<u32> noteEdits(Scene& sc, const std::vector<u32>& changed, const std::unordered_map<u32, json>& before) {
  std::vector<u32> out;
  if (g_quiet) return out;
  std::set<u32> roots;
  for (u32 id : changed) {
    Where w;
    if (sc.get(id)) {
      if (where(sc, id, w)) roots.insert(w.root);
    } else if (auto b = before.find(id); b != before.end() && b->second.is_object()) {   // deleted: through its old parent
      if (where(sc, b->second.value("parent", 0u), w)) roots.insert(w.root);
    }
  }
  for (u32 r : roots)
    if (refreshOverrides(sc, r)) out.push_back(r);
  return out;
}

std::vector<std::string> overridesOf(const Scene& sc, u32 entity) {
  Where w;
  std::vector<std::string> r;
  if (!where(sc, entity, w) || w.pid < 0) return r;
  for (auto& s : ovFor(*linkOf(sc, w.root), w.pid)) r.push_back(s);
  return r;
}

bool isOverridden(const Scene& sc, u32 entity, const std::string& what) {
  Where w;
  if (!where(sc, entity, w) || w.pid < 0) return false;
  std::string key = std::to_string(w.pid) + "|" + what;
  for (auto& o : linkOf(sc, w.root)->overrides)
    if (o.is_string() && o.get<std::string>() == key) return true;
  return false;
}

bool revert(Scene& sc, u32 entity, const std::string& what) {
  Where w;
  if (!where(sc, entity, w)) return false;
  PrefabLink* l = linkOf(sc, w.root);
  editorBeginUndoGroup("revert to prefab");
  editorPushUndo("revert to prefab");
  if (w.pid < 0 && what.empty()) sc.destroy(entity);   // added to the instance: reverting removes it
  else {
    if (what == "*") {   // the whole instance: overrides and added entities go
      std::vector<u32> added;
      std::function<void(u32)> walk = [&](u32 id) {
        Entity* e = sc.get(id);
        if (!e) return;
        for (u32 k : e->children) {
          if (pidOf(*l, k) < 0) added.push_back(k);
          else walk(k);
        }
      };
      walk(w.root);
      for (u32 a : added) sc.destroy(a);
      l->overrides = json::array();
    } else {
      std::string pre = std::to_string(w.pid) + "|";
      json kept = json::array();
      for (auto& o : l->overrides) {
        std::string s = o.get<std::string>();
        bool hit = s.rfind(pre, 0) == 0 && (what.empty() || s.substr(pre.size()) == what);
        if (!hit) kept.push_back(o);
      }
      l->overrides = kept;
    }
    sync(sc, w.root);
    refreshOverrides(sc, w.root);
  }
  relinkAll(sc);
  editorEndUndoGroup();
  return true;
}

bool apply(Scene& sc, u32 entity, const std::string& what, bool inner) {
  Where w;
  if (!where(sc, entity, w)) return false;
  u32 linkRoot = w.root;
  if (inner)   // the nearest instance that holds this entity, inside the outermost one
    for (const Entity* e = sc.get(entity); e; e = sc.get(e->parent))
      if (PrefabLink* il = linkOf(sc, e->id); il && e->id != w.root && pidOf(*il, entity) >= 0) {
        linkRoot = e->id;
        break;
      }
  PrefabLink* l = linkOf(sc, linkRoot);
  std::string abs = absOf(l->path);
  json raw;
  if (!loadJson(abs, raw) || !raw.contains("entities")) return false;
  int pid = pidOf(*l, entity);
  int proot = raw.value("root", 0);
  editorBeginUndoGroup("apply to prefab");
  editorPushUndo("apply to prefab");
  std::string beforeText = fileText(abs);
  Scene tmp;
  json d = raw;
  d["name"] = "prefab";
  tmp.load(d);
  auto copyEntity = [&](u32 iid, int p, const std::vector<std::string>& paths) {
    Entity* ie = sc.get(iid);
    Entity* te = tmp.get((u32)p);
    if (!ie || !te) return;
    json ij = entityToJson(*ie), tj = entityToJson(*te);
    for (auto& path : paths) copyPath(tj, ij, path, p == proot);
    tmp.loadEntity(tj);
  };
  auto pathsOf = [&](u32 iid) {   // what differs from the file at this level
    std::vector<std::string> ps;
    Entity* ie = sc.get(iid);
    int p = pidOf(*l, iid);
    if (!ie || p < 0 || !tmp.get((u32)p)) return ps;
    for (auto& s : diffEntity(entityToJson(*ie), entityToJson(*tmp.get((u32)p)), p == proot, inverse(*l))) ps.push_back(s);
    return ps;
  };
  // entities added to the instance under one of its entities: into the file too
  auto addAdded = [&](u32 under) {
    Entity* ue = sc.get(under);
    if (!ue) return;
    for (u32 k : std::vector<u32>(ue->children)) {
      if (pidOf(*l, k) >= 0) continue;
      int pp = pidOf(*l, under);
      if (pp < 0) continue;
      json sub = sc.saveSubtree(k);
      std::unordered_map<u32, u32> remap;
      Entity* ke = sc.get(k);
      tmp.instantiate(sub, (u32)pp, ke->pos, &remap);
      for (auto& [o, n] : remap) l->parts[std::to_string(o)] = (int)n;
    }
  };
  if (what == "*") {
    std::vector<u32> all;
    for (auto& [k, v] : l->parts.items()) all.push_back((u32)std::strtoul(k.c_str(), nullptr, 10));
    for (u32 iid : all) addAdded(iid);
    for (u32 iid : all) copyEntity(iid, pidOf(*l, iid), pathsOf(iid));
    json partsNow = l->parts;
    for (auto& [k, v] : partsNow.items())   // deleted on the instance: deleted in the prefab
      if (!sc.get((u32)std::strtoul(k.c_str(), nullptr, 10)) && v.is_number() && v.get<int>() != proot) tmp.destroy((u32)v.get<int>());
  } else if (pid < 0) {   // an added entity: into the prefab under its parent
    if (Entity* e = sc.get(entity)) addAdded(e->parent);
  } else if (what.empty()) {
    addAdded(entity);
    copyEntity(entity, pid, pathsOf(entity));
  } else if (what == "-entity") {
    tmp.destroy((u32)pid);
  } else copyEntity(entity, pid, {what});
  relinkAll(tmp);
  g_quiet++;
  for (u32 r : outermostRoots(tmp)) refreshOverrides(tmp, r);   // nested instances / a variant's base: their overrides now
  g_quiet--;
  json out = tmp.saveSubtree((u32)proot);
  out["root"] = proot;
  tmp.clear();
  saveJson(abs, out);
  forget(abs);
  editorUndoFile(abs, beforeText, fileText(abs));
  syncAll(sc);   // every instance of it (and of prefabs holding it)
  for (u32 r : outermostRoots(sc)) refreshOverrides(sc, r);
  relinkAll(sc);
  editorEndUndoGroup();
  KLOG("prefab: applied %s to %s", what.empty() ? "the entity" : what == "*" ? "everything" : what.c_str(), relOf(abs).c_str());
  return true;
}

bool unpack(Scene& sc, u32 root) {
  Entity* e = sc.get(root);
  PrefabLink* l = e ? e->get<PrefabLink>() : nullptr;
  if (!l) return false;
  editorPushUndo("unpack prefab");
  sc.removeComponent(e, l);
  return true;
}

bool makeVariant(const std::string& basePath, const std::string& name, std::string& outPath) {
  Scene tmp;
  u32 id = instantiate(tmp, basePath, 0, dvec3(0));
  if (!id) return false;
  tmp.get(id)->name = name;
  outPath = paths::projectFile("prefabs/" + name + ".prefab.json");
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(outPath).parent_path(), ec);
  bool ok = saveJson(outPath, tmp.saveSubtree(id));
  tmp.clear();
  return ok;
}

void linkAsInstance(Scene& sc, u32 root, const std::string& path) {
  Entity* e = sc.get(root);
  if (!e) return;
  PrefabLink* l = e->get<PrefabLink>();
  if (!l) l = static_cast<PrefabLink*>(sc.addComponent(e, "PrefabLink"));
  l->path = relOf(absOf(path));
  l->parts = json::object();
  l->overrides = json::array();
  std::function<void(u32)> walk = [&](u32 id) {   // the file keeps these ids
    l->parts[std::to_string(id)] = (int)id;
    if (Entity* x = sc.get(id))
      for (u32 k : x->children) walk(k);
  };
  walk(root);
  forget(absOf(path));
  g_synced[e->guid] = "";
}

// ---- editor: the inspector's bar and value menus ------------------------------------------------------------------------
void inspectorBar(Scene& sc, u32 entity) {
  Where w;
  if (!where(sc, entity, w)) return;
  PrefabLink* l = linkOf(sc, w.root);
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.12f, 0.2f, 0.32f, 1));
  ImGui::BeginChild("prefabbar", ImVec2(-1, ImGui::GetFrameHeightWithSpacing() * 2 + 6), ImGuiChildFlags_None);
  int n = (int)l->overrides.size();
  ImGui::TextColored(ImVec4(0.55f, 0.82f, 1, 1), "Prefab %s", l->path.c_str());
  ImGui::SameLine();
  if (w.pid < 0) ImGui::TextDisabled("(added to this instance)");
  else ImGui::TextDisabled(n ? "%d override%s" : "no overrides", n, n == 1 ? "" : "s");
  if (ImGui::SmallButton("Select root")) selectOnly(w.root);
  ImGui::SameLine();
  if (ImGui::SmallButton("Apply all")) apply(sc, w.root, "*");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Write every override and added entity of this instance into %s (every other instance follows)", l->path.c_str());
  ImGui::SameLine();
  if (ImGui::SmallButton("Revert all")) revert(sc, w.root, "*");
  ImGui::SameLine();
  if (ImGui::SmallButton("Unpack")) unpack(sc, w.root);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Plain entities again: no link to the prefab");
  for (auto& o : overridesOf(sc, entity))   // removed components / entities show here (they have no row of their own)
    if (o[0] == '-') {
      ImGui::SameLine();
      if (ImGui::SmallButton(("restore " + o.substr(1)).c_str())) revert(sc, entity, o);
    }
  ImGui::EndChild();
  ImGui::PopStyleColor();
}

void fieldMenu(Scene& sc, u32 entity, const std::string& what) {
  if (!ImGui::BeginPopupContextItem(("pf_" + what).c_str())) return;
  Where w;
  bool in = where(sc, entity, w);
  bool ov = in && isOverridden(sc, entity, what);
  ImGui::TextDisabled("%s", what.c_str());
  if (ImGui::MenuItem("Revert to prefab", nullptr, false, ov)) revert(sc, entity, what);
  if (ImGui::MenuItem(("Apply to " + (in ? w.path : std::string("prefab"))).c_str(), nullptr, false, ov)) apply(sc, entity, what);
  bool nested = false;
  for (const Entity* e = sc.get(entity); e && in; e = sc.get(e->parent))
    if (e->id != w.root && linkOf(sc, e->id) && pidOf(*linkOf(sc, e->id), entity) >= 0) nested = true;
  if (nested && ImGui::MenuItem("Apply to the inner prefab", nullptr, false, ov)) apply(sc, entity, what, true);
  ImGui::EndPopup();
}

// ---- commands and the file watcher ---------------------------------------------------------------------------------------
void registerPrefabs() {
  auto ent = [](const std::string& s) -> Entity* {
    Scene& sc = engine().scene;
    if (!s.empty() && std::all_of(s.begin(), s.end(), ::isdigit)) return sc.get((u32)std::stoul(s));
    return sc.find(s);
  };
  registerCommand("prefab.info", "prefab.info <entity>: its prefab instance (file, root, its prefab id, overrides)", [ent](auto& a) {
    Entity* e = a.size() > 1 ? ent(a[1]) : engine().scene.get(editorSelection());
    Where w;
    if (!e || !where(engine().scene, e->id, w)) return json{{"error", "not part of a prefab instance"}};
    PrefabLink* l = linkOf(engine().scene, w.root);
    return json{{"path", w.path}, {"root", w.root}, {"pid", w.pid}, {"overrides", overridesOf(engine().scene, e->id)}, {"allOverrides", l->overrides},
                {"parts", l->parts.size()}};
  });
  registerCommand("prefab.apply", "prefab.apply <entity> [what|all] [inner]: write an override (Type.field, pos, +Type...), the entity's, or "
                                  "everything of the instance (all) into the prefab file",
                  [ent](auto& a) {
    Entity* e = a.size() > 1 ? ent(a[1]) : nullptr;
    if (!e) return json{{"error", "prefab.apply <entity> [what|all] [inner]"}};
    std::string what = a.size() > 2 ? (a[2] == "all" ? "*" : a[2]) : "";
    bool ok = apply(engine().scene, e->id, what, a.size() > 3 && a[3] == "inner");
    return json{{"applied", ok}, {"_deferFrames", 2}};
  });
  registerCommand("prefab.revert", "prefab.revert <entity> [what|all]: back to the prefab's value (one override, the entity, or all)", [ent](auto& a) {
    Entity* e = a.size() > 1 ? ent(a[1]) : nullptr;
    if (!e) return json{{"error", "prefab.revert <entity> [what|all]"}};
    std::string what = a.size() > 2 ? (a[2] == "all" ? "*" : a[2]) : "";
    return json{{"reverted", revert(engine().scene, e->id, what)}};
  });
  registerCommand("prefab.variant", "prefab.variant <base prefab> <name>: a new prefab based on another (prefabs/<name>.prefab.json)", [](auto& a) {
    if (a.size() < 3) return json{{"error", "prefab.variant <base> <name>"}};
    std::string base = a[1];
    if (!fileExists(absOf(base))) base = "prefabs/" + a[1] + ".prefab.json";
    std::string out;
    if (!makeVariant(base, a[2], out)) return json{{"error", "no such prefab " + a[1]}};
    return json{{"variant", relOf(out)}, {"base", base}};
  });
  registerCommand("prefab.sync", "prefab.sync [path]: bring prefab instances in the scene up to date now (also automatic)", [](auto& a) {
    editorPushUndo("prefab update");
    int n = syncAll(engine().scene, a.size() > 1 ? a[1] : "");
    return json{{"changed", n}};
  });
  registerCommand("prefab.unpack", "prefab.unpack <entity>: the instance becomes plain entities (no link)", [ent](auto& a) {
    Entity* e = a.size() > 1 ? ent(a[1]) : nullptr;
    Where w;
    if (!e || !where(engine().scene, e->id, w)) return json{{"error", "not part of a prefab instance"}};
    return json{{"unpacked", unpack(engine().scene, w.root)}};
  });
  // the editor: instances follow their files (saved by another tab, an agent, a text editor, an apply) about twice a second
  engine().addUpdateHook([](double) {
    static double next = 0;
    Engine& en = engine();
    if (en.mode != Mode::Editor || en.playing() || en.time < next) return;
    next = en.time + 0.5;
    Scene& sc = en.scene;
    for (u32 r : outermostRoots(sc)) {
      Entity* e = sc.get(r);
      Deps d;
      std::set<std::string> v;
      if (resolvedImpl(linkOf(sc, r)->path, d, 0, v).is_null()) continue;
      std::string st = stampOf(d);
      auto it = g_synced.find(e->guid);
      if (it != g_synced.end() && it->second == st && !linkOf(sc, r)->parts.empty()) continue;   // (no parts: an older link, adopt it)
      if (it != g_synced.end() && it->second.empty()) {   // just linked: it is the file
        g_synced[e->guid] = st;
        continue;
      }
      editorPushUndo("prefab update");   // (no change: no undo step)
      if (sync(sc, r)) KLOG("prefab: %s updated from %s", e->name.c_str(), linkOf(sc, r)->path.c_str());
    }
  });
}

}  // namespace kosmos::prefabs
