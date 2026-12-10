// kit_crafting.cpp: recipes and crafting (kits.h §3). Recipes come from data/recipes/*.json and the project's
// data/recipes/*.json (later ids replace earlier ones; hot-reloaded):
//   {"recipes": [{"id": "bandage", "name": "Bandage", "inputs": {"cloth": 2}, "outputs": {"bandage": 1},
//                 "station": "", "time": 1.5, "keep": ["#knife"]},
//                {"id": "pick", "pattern": ["MMM", " S ", " S "], "key": {"M": "#metal", "S": "stick"},
//                 "outputs": {"pickaxe": 1}, "station": "workbench"}]}
// inputs/outputs: {id: n} or [{"item": id|#tag, "n": n}]. A station recipe needs a CraftingStation of that kind within
// its range. Timed crafts queue on the crafter's Inventory (saved) and finish while the game runs. Shaped patterns
// also match crafting grids (matchGrid, after DokuQuest's matchGrid: trimmed to the used cells, mirrored too).
#include <algorithm>

#include "audio.h"
#include "kit_internal.h"

namespace kosmos {
using namespace kiti;

namespace {
std::vector<Recipe>& recipes() { static std::vector<Recipe> v; return v; }
i64 g_stamp = 0;

std::vector<Ingredient> parseList(const json& j) {
  std::vector<Ingredient> out;
  if (j.is_object())
    for (auto& [k, v] : j.items()) out.push_back({k, v.is_number() ? v.get<int>() : 1});
  else if (j.is_array())
    for (auto& x : j) {
      if (x.is_string()) out.push_back({x.get<std::string>(), 1});
      else if (x.is_object()) out.push_back({x.value("item", x.value("id", std::string())), x.value("n", 1)});
    }
  std::erase_if(out, [](auto& i) { return i.item.empty() || i.n <= 0; });
  return out;
}
}  // namespace

namespace kiti {
void loadRecipes() {
  auto files = dataFiles("recipes");
  g_stamp = filesStamp(files);
  recipes().clear();
  for (auto& f : files) {
    json j;
    if (!loadJson(f, j)) {
      KWARN("recipes: could not read %s", f.c_str());
      continue;
    }
    const json& list = j.is_object() && j.contains("recipes") ? j["recipes"] : j;
    auto put = [&](std::string id, const json& v) {
      if (!v.is_object()) return;
      Recipe r;
      r.file = f;
      r.inputs = parseList(v.contains("inputs") ? v["inputs"] : json());
      for (auto& o : parseList(v.contains("outputs") ? v["outputs"] : v.contains("output") ? v["output"] : json())) r.outputs.push_back(ItemStack(o.item, o.n));
      r.station = v.value("station", std::string());
      r.time = v.value("time", 0.0f);
      if (v.contains("keep") && v["keep"].is_array())
        for (auto& k : v["keep"])
          if (k.is_string()) r.keep.push_back(k.get<std::string>());
      if (v.contains("pattern") && v["pattern"].is_array()) {
        for (auto& p : v["pattern"])
          if (p.is_string()) r.pattern.push_back(p.get<std::string>());
        if (v.contains("key") && v["key"].is_object())
          for (auto& [k, x] : v["key"].items())
            if (!k.empty() && x.is_string()) r.key[k[0]] = x.get<std::string>();
        if (r.inputs.empty()) {   // a shaped recipe's inputs are its cells
          std::map<std::string, int> n;
          for (auto& row : r.pattern)
            for (char c : row)
              if (c != ' ' && r.key.count(c)) n[r.key[c]]++;
          for (auto& [k, c] : n) r.inputs.push_back({k, c});
        }
      }
      if (id.empty()) id = r.outputs.empty() ? std::string() : r.outputs[0].id;
      if (id.empty() || r.outputs.empty()) {
        KWARN("recipes: one in %s has no id or no outputs (skipped)", f.c_str());
        return;
      }
      r.id = id;
      r.name = v.value("name", items::name(r.outputs[0].id));
      auto it = std::find_if(recipes().begin(), recipes().end(), [&](auto& x) { return x.id == r.id; });
      if (it != recipes().end()) *it = std::move(r);
      else recipes().push_back(std::move(r));
    };
    if (list.is_array())
      for (auto& v : list) put(v.value("id", std::string()), v);
    else if (list.is_object())
      for (auto& [k, v] : list.items()) put(v.value("id", k), v);
  }
  KLOG("recipes: %d from %d file(s)", (int)recipes().size(), (int)files.size());
}
void recipesReloadIfChanged() {
  if (filesStamp(dataFiles("recipes")) != g_stamp) loadRecipes();
}
}  // namespace kiti

namespace crafting {
const Recipe* recipe(const std::string& id) {
  for (auto& r : recipes())
    if (r.id == id) return &r;
  return nullptr;
}
const std::vector<Recipe>& all() { return recipes(); }

bool stationNear(Scene& sc, u32 crafter, const std::string& station) {
  if (station.empty()) return true;
  Entity* c = sc.get(crafter);
  if (!c) return false;
  dvec3 at = kit::actorCenter(sc, *c);
  for (auto& [id, e] : sc.entities())
    if (CraftingStation* cs = e->get<CraftingStation>(); cs && e->enabled && cs->station == station)
      if (id == crafter || glm::distance(sc.world(e.get()).pos, at) <= cs->range + 1.0) return true;
  return false;
}

bool canCraft(Scene& sc, u32 crafter, const Recipe& r, std::map<std::string, int>* missing, int times) {
  Entity* e = sc.get(crafter);
  Inventory* inv = e ? e->get<Inventory>() : nullptr;
  bool ok = inv != nullptr;
  for (auto& in : r.inputs) {
    int have = inv ? items::count(*inv, in.item) : 0, need = in.n * std::max(1, times);
    if (have < need) {
      ok = false;
      if (missing) (*missing)[in.item] = need - have;
    }
  }
  for (auto& k : r.keep)
    if (!inv || items::count(*inv, k) < 1) {
      ok = false;
      if (missing) (*missing)[k] = 1;
    }
  if (!stationNear(sc, crafter, r.station)) {
    ok = false;
    if (missing) (*missing)["station:" + r.station] = 1;
  }
  return ok;
}

static void finish(Scene& sc, u32 crafter, const Recipe& r) {
  int made = 0;
  for (auto& o : r.outputs) made += items::give(sc, crafter, o.id, o.n, true);
  if (Entity* e = sc.get(crafter)) audio::playAt("synth:craft", kit::actorCenter(sc, *e), 0.8f);
  kit::send(sc, "crafted", crafter, 0, json{{"recipe", r.id}, {"n", made}});
}

bool craft(Scene& sc, u32 crafter, const std::string& id, int times, std::string* why) {
  auto no = [&](const std::string& w) {
    if (why) *why = w;
    return false;
  };
  const Recipe* r = recipe(id);
  if (!r) return no("no recipe '" + id + "'");
  times = std::clamp(times, 1, 999);
  if (!kiti::authority(sc, crafter)) {   // a network client: the server crafts (it owns the items); it says why if it can't
    std::map<std::string, int> miss;
    if (!canCraft(sc, crafter, *r, &miss, times)) return no("missing ingredients or station");
    return kiti::routeOp(sc, crafter, json{{"op", "craft"}, {"recipe", id}, {"times", times}});
  }
  std::map<std::string, int> miss;
  if (!canCraft(sc, crafter, *r, &miss, times)) {
    std::string m;
    for (auto& [k, n] : miss)
      m += (m.empty() ? "" : ", ") + (k.rfind("station:", 0) == 0 ? "a " + k.substr(8) + " nearby" : strf("%d %s", n, k[0] == '#' ? k.c_str() + 1 : items::name(k).c_str()));
    return no("missing " + m);
  }
  Inventory* inv = sc.get(crafter)->get<Inventory>();
  for (auto& in : r->inputs) items::remove(*inv, in.item, in.n * times);
  if (r->time <= 0) {
    for (int i = 0; i < times; i++) finish(sc, crafter, *r);
    return true;
  }
  inv->crafting.push_back(json{{"recipe", r->id}, {"left", r->time}, {"times", times}});
  inv->changed();
  return true;
}

const Recipe* matchGrid(const std::vector<ItemStack>& grid, int W, const std::string& station) {
  if (W <= 0 || grid.empty()) return nullptr;
  int H = ((int)grid.size() + W - 1) / W, x0 = W, y0 = H, x1 = -1, y1 = -1;
  for (int i = 0; i < (int)grid.size(); i++)
    if (!grid[i].empty()) x0 = std::min(x0, i % W), x1 = std::max(x1, i % W), y0 = std::min(y0, i / W), y1 = std::max(y1, i / W);
  if (x1 < 0) return nullptr;
  int gw = x1 - x0 + 1, gh = y1 - y0 + 1;
  auto cell = [&](int x, int y) -> const ItemStack& { return grid[(y0 + y) * W + x0 + x]; };
  for (auto& r : recipes()) {
    if (r.pattern.empty() || (!station.empty() && r.station != station && !r.station.empty())) continue;
    int pw = 0, ph = (int)r.pattern.size();
    for (auto& row : r.pattern) pw = std::max(pw, (int)row.size());
    if (pw != gw || ph != gh) continue;
    for (int mirror = 0; mirror < 2; mirror++) {
      bool ok = true;
      for (int y = 0; y < ph && ok; y++)
        for (int x = 0; x < pw && ok; x++) {
          int px = mirror ? pw - 1 - x : x;
          char c = px < (int)r.pattern[y].size() ? r.pattern[y][px] : ' ';
          const ItemStack& s = cell(x, y);
          if (c == ' ') ok = s.empty();
          else ok = !s.empty() && r.key.count(c) && items::matches(r.key.at(c), s.id);
        }
      if (ok) return &r;
    }
  }
  return nullptr;
}

void update(Scene& sc, double dt) {
  if (dt <= 0) return;
  std::vector<std::pair<u32, std::string>> done;
  for (auto& [id, e] : sc.entities()) {
    Inventory* inv = e->get<Inventory>();
    if (!inv || inv->crafting.empty() || !kiti::authority(sc, id)) continue;
    json& job = inv->crafting[0];
    float left = job.value("left", 0.0f) - (float)dt;
    if (left > 0) {
      job["left"] = left;
      continue;
    }
    std::string rid = job.value("recipe", std::string());
    int times = job.value("times", 1) - 1;
    const Recipe* r = recipe(rid);
    if (times > 0 && r) job["times"] = times, job["left"] = r->time;
    else inv->crafting.erase(inv->crafting.begin());
    inv->changed();
    if (r) done.push_back({id, rid});
  }
  for (auto& [id, rid] : done)
    if (const Recipe* r = recipe(rid)) finish(sc, id, *r);
}
}  // namespace crafting

namespace kiti {
json craftingJson(Scene& sc, u32 crafter, const std::string& station) {
  Entity* e = sc.get(crafter);
  Inventory* inv = e ? e->get<Inventory>() : nullptr;
  json list = json::array();
  for (auto& r : recipes()) {
    if (r.station != station && !r.station.empty()) continue;
    json ins = json::array(), outs = json::array();
    for (auto& in : r.inputs) {
      std::string nm = in.item[0] == '#' ? "any " + in.item.substr(1) : items::name(in.item);
      const ItemDef* d = items::def(in.item);
      ins.push_back(json{{"item", in.item}, {"name", nm}, {"n", in.n}, {"have", inv ? items::count(*inv, in.item) : 0}, {"color", d ? d->color : "#9aa7b4"}});
    }
    for (auto& o : r.outputs) {
      const ItemDef* d = items::def(o.id);
      outs.push_back(json{{"item", o.id}, {"name", items::name(o.id)}, {"n", o.n}, {"color", d ? d->color : "#9aa7b4"}});
    }
    list.push_back(json{{"id", r.id}, {"name", r.name}, {"time", r.time}, {"station", r.station}, {"can", crafting::canCraft(sc, crafter, r)}, {"inputs", ins}, {"outputs", outs}});
  }
  json q = json::array();
  if (inv)
    for (auto& j : inv->crafting) {
      const Recipe* r = crafting::recipe(j.value("recipe", std::string()));
      q.push_back(json{{"recipe", j.value("recipe", std::string())}, {"name", r ? r->name : ""}, {"left", j.value("left", 0.0f)}, {"times", j.value("times", 1)},
                       {"pct", r && r->time > 0 ? (int)std::lround(100 * (1 - j.value("left", 0.0f) / r->time)) : 0}});
    }
  return json{{"station", station}, {"title", station.empty() ? std::string("Crafting") : station}, {"recipes", list}, {"queue", q}};
}

void registerCrafting() {
  ComponentType t{"CraftingStation", "Gameplay", "A workbench, forge, lab...: recipes with this station need one in range. Interacting opens the crafting screen.", {}, [] { return std::make_unique<CraftingStation>(); }};
  t.fields = {KFIELD(CraftingStation, station, FieldType::String, 0, 0, "the kind recipes name"), KFIELD(CraftingStation, range, FieldType::Float, 0.5f, 50, "metres")};
  registerComponentType(t);
  loadRecipes();
  registerCommand("craft.list", "craft.list [station]: recipes (all, or those of a station; \"\" = by hand)", [](auto& a) {
    json r = json::array();
    for (auto& x : crafting::all()) {
      if (a.size() > 1 && x.station != a[1]) continue;
      json ins = json::object(), outs = json::object();
      for (auto& i : x.inputs) ins[i.item] = i.n;
      for (auto& o : x.outputs) outs[o.id] = o.n;
      r.push_back(json{{"id", x.id}, {"name", x.name}, {"inputs", ins}, {"outputs", outs}, {"station", x.station}, {"time", x.time}, {"keep", x.keep}});
    }
    return r;
  });
  registerCommand("craft", "craft <entity> <recipe> [times]: craft from the entity's Inventory", [](auto& a) {
    if (a.size() < 3) return fail("craft <entity> <recipe> [times]");
    Entity* e = kit::entityArg(a[1]);
    if (!e) return fail("no such entity");
    std::string why;
    bool ok = crafting::craft(engine().scene, e->id, a[2], a.size() > 3 ? (int)num(a[3], 1) : 1, &why);
    return ok ? json{{"ok", true}, {"queued", e->get<Inventory>()->crafting.size()}} : fail(why);
  });
  registerCommand("craft.can", "craft.can <entity> <recipe>: can it craft it now (and what is missing)", [](auto& a) {
    if (a.size() < 3) return fail("craft.can <entity> <recipe>");
    Entity* e = kit::entityArg(a[1]);
    const Recipe* r = crafting::recipe(a[2]);
    if (!e || !r) return fail("no such entity or recipe");
    std::map<std::string, int> miss;
    bool ok = crafting::canCraft(engine().scene, e->id, *r, &miss);
    return json{{"can", ok}, {"missing", miss}};
  });
  registerCommand("craft.open", "craft.open [player] [station entity]: show the crafting screen", [](auto& a) {
    int p = a.size() > 1 ? (int)num(a[1]) : 0;
    Entity* st = a.size() > 2 ? kit::entityArg(a[2]) : nullptr;
    items::openCrafting(p, st ? st->id : 0);
    return json{{"ok", true}};
  });
}
}  // namespace kiti

}  // namespace kosmos
