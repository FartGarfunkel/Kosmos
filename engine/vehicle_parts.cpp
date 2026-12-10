// vehicle_parts.cpp: VehiclePart (vehicle_damage.h): slots and the parts in them (The Long Drive / Drive Beyond
// Horizons style). Sections: part specs and items (data/items/vehicle_parts.json), slot layouts per vehicle kind, damage
// routed from impacts, the running vehicle (fuel, coolant and engine temperature, oil, battery, tyre wear, stalling and
// starting) and what it does to the Jolt vehicle (VehicleTuning), loose parts (detach: a pickup with its own body and
// mesh; install), repair and swapping through the kits' Interactable on every slot, the driver's HUD and commands.
#include "vehicle_internal.h"

#include <imgui.h>

#include <algorithm>

#include "environment.h"
#include "graphics.h"
#include "net.h"
#include "vehicles.h"
#include "vfx.h"

namespace kosmos {

// ---- specs ------------------------------------------------------------------------------------------------------------------
PartSpec partSpec(PartKind k) {
  PartSpec s;
  switch (k) {
    case PartKind::Body: s.toughness = 1e9f, s.mass = 0, s.color = vec3(0.6f); break;
    case PartKind::Engine: s.toughness = 60000, s.mass = 140, s.color = vec3(0.38f, 0.4f, 0.43f); break;
    case PartKind::Gearbox: s.toughness = 70000, s.mass = 45, s.color = vec3(0.45f, 0.45f, 0.42f); break;
    case PartKind::Radiator: s.toughness = 22000, s.mass = 9, s.color = vec3(0.55f, 0.56f, 0.6f); break;
    case PartKind::Battery: s.toughness = 30000, s.mass = 16, s.color = vec3(0.1f, 0.1f, 0.12f); break;
    case PartKind::FuelTank: s.toughness = 40000, s.mass = 12, s.color = vec3(0.25f, 0.27f, 0.25f); break;
    case PartKind::Wheel: s.toughness = 30000, s.mass = 18, s.color = vec3(0.06f); break;
    case PartKind::Suspension: s.toughness = 35000, s.mass = 14, s.color = vec3(0.3f, 0.3f, 0.32f); break;
    case PartKind::Door: s.toughness = 28000, s.breakImpulse = 26000, s.mass = 22; break;
    case PartKind::Hood: s.toughness = 30000, s.breakImpulse = 30000, s.mass = 14; break;
    case PartKind::Trunk: s.toughness = 30000, s.breakImpulse = 28000, s.mass = 12; break;
    case PartKind::Bumper: s.toughness = 25000, s.breakImpulse = 22000, s.mass = 8, s.color = vec3(0.06f); break;
    case PartKind::Light: s.toughness = 5000, s.mass = 1.5f, s.color = vec3(0.9f); break;
    case PartKind::Window: s.toughness = 12000, s.mass = 6, s.color = vec3(0.1f, 0.12f, 0.14f); break;
    case PartKind::Seat: s.toughness = 80000, s.mass = 15, s.color = vec3(0.15f, 0.13f, 0.12f); break;
    default: break;
  }
  return s;
}
json partStats(const std::string& item) {
  const ItemDef* d = items::def(item);
  return d && d->data.contains("part") && d->data["part"].is_object() ? d->data["part"] : json::object();
}
static float stat(const std::string& item, const char* key, float def) {
  json p = partStats(item);
  return p.contains(key) && p[key].is_number() ? p[key].get<float>() : def;
}
static std::string partName(const VehiclePart& p) {
  if (p.kind == PartKind::Body) return "body";
  if (!p.item.empty()) return items::name(p.item);
  return p.slot;
}
static const char* toolFor(PartKind k) {
  return k == PartKind::Light || k == PartKind::Window || k == PartKind::Seat ? "#screwdriver" : "#wrench";
}
static int bolts(PartKind k) {
  switch (k) {
    case PartKind::Engine: return 8;
    case PartKind::Gearbox: return 6;
    case PartKind::Wheel: return 5;
    case PartKind::Suspension: return 4;
    case PartKind::Door: case PartKind::Hood: case PartKind::Trunk: return 4;
    case PartKind::Light: case PartKind::Window: return 2;
    default: return 3;
  }
}
static const char* fluidOf(PartKind k) {
  switch (k) {
    case PartKind::FuelTank: return "fuel";
    case PartKind::Radiator: return "coolant";
    case PartKind::Engine: return "oil";
    case PartKind::Battery: return "charge";
    default: return "";
  }
}

bool isPanelKind(PartKind k) {
  return k == PartKind::Door || k == PartKind::Hood || k == PartKind::Trunk || k == PartKind::Bumper || k == PartKind::Light || k == PartKind::Window;
}
static float coin(u32 x) { return (float)(hash64(x) & 0xffff) / 32767.5f - 1.0f; }   // a stable -1..1 per number
std::unordered_map<u32, vec3>& looseKicks() {   // velocities for loose parts whose bodies are not made yet
  static std::unordered_map<u32, vec3> m;
  return m;
}

// ---- slot layouts -----------------------------------------------------------------------------------------------------------
namespace {
struct SlotDef {
  std::string slot, item;
  PartKind kind = PartKind::Other;
  vec3 pos{0}, size{0.2f};
  quat rot{1, 0, 0, 0};
  int wheel = -1;
};
}  // namespace
static std::vector<SlotDef> layoutFor(const Vehicle& v, const std::string& kindIn) {
  const VehicleDesc& d = v.d;
  vec3 hs = d.halfSize;
  std::vector<SlotDef> L;
  auto add = [&](std::string slot, PartKind k, std::string item, vec3 pos, vec3 size, int wheel = -1, quat rot = quat(1, 0, 0, 0)) {
    SlotDef s;
    s.slot = std::move(slot), s.kind = k, s.item = std::move(item), s.pos = pos, s.size = size, s.wheel = wheel, s.rot = rot;
    L.push_back(s);
  };
  std::string kind = kindIn;
  if (kind.empty()) kind = d.type == VehicleType::Motorcycle ? "bike" : d.type == VehicleType::Tracked ? "tank" : v.trailer ? "trailer" : "car";
  add("body", PartKind::Body, "", vec3(0), hs);
  float rest = glm::mix(std::min(d.suspMin, d.suspMax), std::max(d.suspMin, d.suspMax), 0.6f);
  if (kind != "trailer") {
    add("engine", PartKind::Engine, kind == "truck" ? "engine_diesel" : kind == "bike" ? "engine_bike" : kind == "tank" ? "engine_diesel" : "engine_i4",
        kind == "bike" ? vec3(0, -0.05f, 0.05f) : vec3(0, 0, -hs.z * 0.62f), kind == "bike" ? vec3(0.14f, 0.14f, 0.16f) : vec3(hs.x * 0.38f, hs.y * 0.7f, hs.z * 0.16f));
    add("fuel_tank", PartKind::FuelTank, kind == "truck" || kind == "tank" ? "fuel_tank_big" : kind == "bike" ? "fuel_tank_bike" : "fuel_tank",
        kind == "bike" ? vec3(0, hs.y * 0.7f, -0.12f) : vec3(0, -hs.y * 0.45f, hs.z * 0.62f), kind == "bike" ? vec3(0.12f, 0.08f, 0.16f) : vec3(hs.x * 0.45f, 0.12f, 0.3f));
    add("battery", PartKind::Battery, "battery", kind == "bike" ? vec3(0, 0.05f, 0.2f) : vec3(hs.x * 0.55f, hs.y * 0.3f, -hs.z * 0.74f), vec3(0.12f, 0.1f, 0.14f));
  }
  if (kind == "car" || kind == "truck") {
    add("gearbox", PartKind::Gearbox, "gearbox_5", vec3(0, -hs.y * 0.3f, -hs.z * 0.3f), vec3(0.18f, 0.15f, 0.25f));
    add("radiator", PartKind::Radiator, "radiator", vec3(0, 0, -hs.z * 0.91f), vec3(hs.x * 0.45f, hs.y * 0.55f, 0.04f));
  }
  if (kind == "tank") add("gearbox", PartKind::Gearbox, "gearbox_5", vec3(0, -hs.y * 0.3f, hs.z * 0.6f), vec3(0.3f, 0.2f, 0.3f));
  // wheels and suspension (Jolt's wheel order: axle by axle, left then right)
  if (d.type == VehicleType::Wheeled) {
    int axles = std::clamp(d.axles, 1, 8);
    for (int a = 0; a < axles; a++) {
      float z = axles == 1 ? 0.0f : glm::mix(-d.frontAxle, d.rearAxle, a / float(axles - 1));
      std::string ax = axles == 2 ? (a == 0 ? "f" : "r") : axles == 1 ? "" : std::to_string(a + 1);
      for (int side = 0; side < 2; side++) {
        std::string nm = "wheel_" + ax + (side == 0 ? "l" : "r");
        add(nm, PartKind::Wheel, kind == "truck" ? "tyre_offroad" : "tyre_road", vec3(side == 0 ? -d.trackWidth : d.trackWidth, d.wheelY - rest, z),
            vec3(d.wheelRadius, d.wheelRadius, d.wheelWidth * 0.5f), 2 * a + side);
      }
      add("susp_" + (ax.empty() ? std::string("1") : ax), PartKind::Suspension, "suspension", vec3(0, d.wheelY, z), vec3(d.trackWidth, 0.08f, 0.12f), a);
    }
  } else if (d.type == VehicleType::Motorcycle) {
    add("wheel_f", PartKind::Wheel, "tyre_road", vec3(0, d.wheelY - rest, -d.frontAxle), vec3(d.wheelRadius, d.wheelRadius, d.wheelWidth * 0.5f), 0);
    add("wheel_r", PartKind::Wheel, "tyre_road", vec3(0, d.wheelY - rest, d.rearAxle), vec3(d.wheelRadius, d.wheelRadius, d.wheelWidth * 0.5f), 1);
    add("susp_f", PartKind::Suspension, "suspension", vec3(0, d.wheelY, -d.frontAxle), vec3(0.05f, 0.15f, 0.05f), 0);
    add("susp_r", PartKind::Suspension, "suspension", vec3(0, d.wheelY, d.rearAxle), vec3(0.05f, 0.15f, 0.05f), 1);
    add("light_f", PartKind::Light, "headlight", vec3(0, hs.y * 0.6f, -hs.z - 0.01f), vec3(0.07f, 0.06f, 0.01f));
    add("light_r", PartKind::Light, "taillight", vec3(0, hs.y * 0.5f, hs.z + 0.01f), vec3(0.06f, 0.03f, 0.01f));
    add("seat", PartKind::Seat, "seat", vec3(0, hs.y + 0.05f, 0.15f), vec3(0.12f, 0.05f, 0.22f));
  }
  if (kind == "car" || kind == "truck") {
    float t = 0.012f;
    add("hood", PartKind::Hood, "hood", vec3(0, hs.y + t, -hs.z * 0.7f), vec3(hs.x * 0.94f, t, hs.z * 0.29f));
    add("trunk", PartKind::Trunk, "trunk", vec3(0, hs.y + t, hs.z * 0.8f), vec3(hs.x * 0.94f, t, hs.z * 0.18f));
    add("door_l", PartKind::Door, "door", vec3(-hs.x - t, hs.y * 0.05f, hs.z * 0.08f), vec3(t, hs.y * 0.82f, hs.z * 0.38f));
    add("door_r", PartKind::Door, "door", vec3(hs.x + t, hs.y * 0.05f, hs.z * 0.08f), vec3(t, hs.y * 0.82f, hs.z * 0.38f));
    add("bumper_f", PartKind::Bumper, "bumper", vec3(0, -hs.y * 0.55f, -hs.z - 0.05f), vec3(hs.x, hs.y * 0.3f, 0.06f));
    add("bumper_r", PartKind::Bumper, "bumper", vec3(0, -hs.y * 0.55f, hs.z + 0.05f), vec3(hs.x, hs.y * 0.3f, 0.06f));
    for (int s = 0; s < 2; s++) {
      float x = (s == 0 ? -1 : 1) * hs.x * 0.68f;
      add(std::string("light_f") + (s == 0 ? "l" : "r"), PartKind::Light, "headlight", vec3(x, hs.y * 0.35f, -hs.z - 0.008f), vec3(hs.x * 0.16f, hs.y * 0.14f, 0.008f));
      add(std::string("light_r") + (s == 0 ? "l" : "r"), PartKind::Light, "taillight", vec3(x, hs.y * 0.4f, hs.z + 0.008f), vec3(hs.x * 0.14f, hs.y * 0.1f, 0.008f));
    }
    // windows on the cabin's faces (see cabinShape)
    CabinShape c = cabinShape(v);
    if (c.on) {
      vec3 k[8] = {vec3(-c.xb, c.y0, c.zb.x), vec3(c.xb, c.y0, c.zb.x), vec3(-c.xb, c.y0, c.zb.y), vec3(c.xb, c.y0, c.zb.y),
                   vec3(-c.xt, c.y1, c.zt.x), vec3(c.xt, c.y1, c.zt.x), vec3(-c.xt, c.y1, c.zt.y), vec3(c.xt, c.y1, c.zt.y)};
      vec3 mid = vec3(0, (c.y0 + c.y1) * 0.5f, (c.zb.x + c.zb.y) * 0.25f + (c.zt.x + c.zt.y) * 0.25f);
      auto win = [&](const char* nm, const char* item, int b0, int b1, int t0, int t1) {
        vec3 bm = (k[b0] + k[b1]) * 0.5f, tm = (k[t0] + k[t1]) * 0.5f, ctr = (bm + tm) * 0.5f;
        vec3 x = glm::normalize(k[b1] - k[b0]), y = tm - bm;
        y = glm::normalize(y - x * glm::dot(y, x));
        vec3 z = glm::cross(x, y);
        if (glm::dot(z, ctr - mid) < 0) x = -x, z = glm::cross(x, y);
        quat q = glm::quat_cast(mat3(x, y, z));
        float w = (glm::distance(k[b0], k[b1]) + glm::distance(k[t0], k[t1])) * 0.25f * 0.88f, h = glm::distance(bm, tm) * 0.5f * 0.82f;
        add(nm, PartKind::Window, item, ctr + z * 0.006f, vec3(w, h, 0.004f), -1, q);
      };
      win("window_front", "windscreen", 0, 1, 4, 5);
      win("window_rear", "window", 2, 3, 6, 7);
      win("window_left", "window", 0, 2, 4, 6);
      win("window_right", "window", 1, 3, 5, 7);
      add("seat_d", PartKind::Seat, "seat", vec3(-hs.x * 0.4f, hs.y * 1.3f, hs.z * 0.12f), vec3(0.22f, 0.25f, 0.22f));
      add("seat_p", PartKind::Seat, "seat", vec3(hs.x * 0.4f, hs.y * 1.3f, hs.z * 0.12f), vec3(0.22f, 0.25f, 0.22f));
    }
  }
  if (kind == "trailer") {
    add("bumper_r", PartKind::Bumper, "bumper", vec3(0, -hs.y * 0.5f, hs.z + 0.05f), vec3(hs.x, hs.y * 0.3f, 0.06f));
    for (int s = 0; s < 2; s++)
      add(std::string("light_r") + (s == 0 ? "l" : "r"), PartKind::Light, "taillight", vec3((s == 0 ? -1 : 1) * hs.x * 0.7f, 0, hs.z + 0.008f), vec3(0.1f, 0.05f, 0.008f));
  }
  return L;
}

static void fillFromItem(VehiclePart& p, const json& tag) {
  if (p.item.empty()) return;
  float cap = stat(p.item, "capacity", p.kind == PartKind::FuelTank ? 50.0f : p.kind == PartKind::Radiator ? 6.0f : p.kind == PartKind::Engine ? 4.5f
                                                                     : p.kind == PartKind::Battery ? 60.0f : 0.0f);
  p.capacity = cap;
  p.level = tag.is_object() && tag.contains("level") ? tag["level"].get<float>() : cap * (p.kind == PartKind::FuelTank ? 0.8f : 1.0f);
  p.condition = tag.is_object() ? tag.value("condition", 100.0f) : 100.0f;
  p.bend = tag.is_object() ? tag.value("bend", 0.0f) : 0.0f;
  p.temperature = 20;
  p.running = false;
}

void vehicleSetupParts(Scene& sc, Entity& e, const std::string& kind) {
  Vehicle* v = vehicleOf(e);
  if (!v) return;
  for (const SlotDef& s : layoutFor(*v, kind)) {
    if (vehicleSlot(e, s.slot)) continue;
    Entity* c = sc.create(s.slot, e.id);
    c->pos = dvec3(s.pos);
    c->rot = dquat(s.rot);
    VehiclePart* p = sc.add<VehiclePart>(c);
    p->slot = s.slot, p->kind = s.kind, p->item = s.item, p->size = s.size, p->wheel = s.wheel;
    fillFromItem(*p, json());
    Interactable* it = sc.add<Interactable>(c);
    it->prompt = s.slot;
    it->range = 2.2f;
    it->hold = 1;
    it->cooldown = 0.5f;
    NetObject* no = sc.add<NetObject>(c);   // (the part's state replicates; it moves with the vehicle)
    no->transform = false;
  }
}

// ---- impacts -> parts ---------------------------------------------------------------------------------------------------------
static float boxDistance(const VehiclePart& p, vec3 x) {   // from a point (vehicle space) to the part's box
  if (!p.entity) return 1e9f;
  vec3 l = glm::inverse(quat(p.entity->rot)) * (x - vec3(p.entity->pos));
  vec3 q = glm::max(glm::abs(l) - p.size, vec3(0));
  return glm::length(q);
}
static void shatter(Scene& sc, Entity& vehicle, VehiclePart& p);

void partsImpact(Scene& sc, Entity& e, VehicleDamage& d, vec3 point, vec3 dir, float J, float speed, const std::vector<int>& crushed, json& report) {
  json parts = json::array();
  std::vector<std::pair<std::string, vec3>> off;   // panels torn off, with their kick
  VehicleDamageRt* r = d.rt.get();
  // where the body was crushed (a sample of it): parts near any of it are hit
  std::vector<vec3> pts;
  std::vector<float> depthAt;   // how far the body was pushed in there (a shallow floor scrape is not a crash)
  if (r)
    for (size_t i = 0; i < crushed.size(); i += std::max<size_t>(1, crushed.size() / 400))
      pts.push_back(r->rest[crushed[i]] + r->off[crushed[i]]), depthAt.push_back(glm::length(r->off[crushed[i]]));
  if (pts.empty()) pts.push_back(point), depthAt.push_back(0.02f);
  for (VehiclePart* p : vehicleParts(e)) {
    if (p->item.empty() || !p->attached || p->kind == PartKind::Body) continue;
    float dist = 1e9f, local = 0;
    for (size_t k = 0; k < pts.size(); k++) {
      float dd = boxDistance(*p, pts[k]);
      dist = std::min(dist, dd);
      if (dd < 0.6f) local = std::max(local, depthAt[k]);
    }
    float prox = std::exp(-dist / 0.7f);
    // the part's share: near the crush and as deep as it went there (30 cm of crush in front of it: all of it)
    float Jl = J * prox * std::clamp(local / 0.3f, 0.1f, 1.0f);
    if (Jl < 1500) continue;
    PartSpec sp = partSpec(p->kind);
    float tough = stat(p->item, "toughness", sp.toughness);
    float before = p->condition;
    float dmg = 100.0f * Jl / std::max(1.0f, tough);
    p->condition = std::max(0.0f, p->condition - dmg);
    if (p->kind == PartKind::Wheel && Jl > 9000 && coin(e.id + p->wheel * 31u + (u32)d.impacts) > 0) p->condition = std::min(p->condition, 5.0f);   // punctured
    if (p->kind == PartKind::Wheel || p->kind == PartKind::Suspension) p->bend += (point.x > 0 ? -1.0f : 1.0f) * dmg * (p->kind == PartKind::Suspension ? 0.0012f : 0.0006f);
    json pj = {{"slot", p->slot}, {"damage", std::round(dmg * 10) / 10}, {"condition", std::round(p->condition * 10) / 10}};
    kit::send(sc, "vehiclePartDamaged", e.id, 0, json{{"slot", p->slot}, {"condition", p->condition}});
    if (before > 0 && p->condition <= 0) {
      pj["broken"] = true;
      kit::send(sc, "vehiclePartBroken", e.id, 0, json{{"slot", p->slot}, {"kind", partKindName(p->kind)}});
      if (p->kind == PartKind::Window) shatter(sc, e, *p);
    }
    float brk = stat(p->item, "breakImpulse", sp.breakImpulse);
    if (brk > 0 && (Jl > brk || (p->condition <= 0 && Jl > brk * 0.5f))) {
      pj["detached"] = true;
      vec3 kick = -dir * (speed * 0.45f) + vec3(0, 2.5f + speed * 0.08f, 0);
      off.push_back({p->slot, kick});
    }
    parts.push_back(pj);
  }
  report["parts"] = parts;
  for (auto& [slot, kick] : off) vehicleDetach(sc, e, slot, true, kick);
}

// ---- loose parts ------------------------------------------------------------------------------------------------------------
static std::shared_ptr<DynMesh> partMesh(Entity& vehicle, const VehiclePart& p) {
  auto m = std::make_shared<DynMesh>();
  VehicleDamage* d = damageOf(vehicle);
  PartSpec sp = partSpec(p.kind);
  // a panel of the procedural body: its own (dented) triangles, in the slot's space
  if (d && d->rt && !d->rt->gltf && p.entity) {
    VehicleDamageRt& r = *d->rt;
    int tag = slotIndex(r, p.slot);
    if (tag >= 0) {
      std::unordered_map<u32, u32> remap;
      quat iq = glm::inverse(quat(p.entity->rot));
      vec3 c = vec3(p.entity->pos);
      for (auto& pr : r.dyn.prims) {
        if (pr.tag != tag) continue;
        DynMesh::Prim np;
        np.first = (u32)m->idx.size(), np.material = (int)m->mats.size();
        m->mats.push_back(r.dyn.mats[std::clamp(pr.material, 0, (int)r.dyn.mats.size() - 1)]);
        for (u32 k = 0; k < pr.count; k++) {
          u32 vi = r.dyn.idx[pr.first + k];
          auto it = remap.find(vi);
          if (it == remap.end()) {
            ModelVertex mv = r.verts[vi];
            mv.pos = iq * (r.rest[vi] + r.off[vi] - c);
            mv.normal = packSnorm10(iq * unpackSnorm10(mv.normal));
            it = remap.emplace(vi, (u32)m->verts.size()).first;
            m->verts.push_back(mv);
          }
          m->idx.push_back(it->second);
        }
        np.count = (u32)m->idx.size() - np.first;
        m->prims.push_back(np);
      }
      if (!m->idx.empty()) {
        m->create();
        return m;
      }
    }
  }
  // anything else: a box in its colour (a wheel: an octagonal tyre)
  vec3 h = p.size;
  std::vector<vec3> pos;
  auto quad = [&](vec3 a, vec3 b, vec3 c, vec3 dd) {
    u32 base = (u32)m->verts.size();
    vec3 n = glm::normalize(glm::cross(b - a, dd - a));
    for (vec3 x : {a, b, c, dd}) {
      ModelVertex mv{};
      mv.pos = x, mv.normal = packSnorm10(n), mv.tangent = packSnorm10(glm::normalize(b - a), 1);
      m->verts.push_back(mv);
    }
    m->idx.insert(m->idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
  };
  auto tri = [&](vec3 a, vec3 b, vec3 c) {
    u32 base = (u32)m->verts.size();
    vec3 n = glm::cross(b - a, c - a);
    n = glm::length(n) > 1e-9f ? glm::normalize(n) : vec3(1, 0, 0);
    for (vec3 x : {a, b, c}) {
      ModelVertex mv{};
      mv.pos = x, mv.normal = packSnorm10(n), mv.tangent = packSnorm10(vec3(0, 1, 0), 1);
      m->verts.push_back(mv);
    }
    m->idx.insert(m->idx.end(), {base, base + 1, base + 2});
  };
  if (p.kind == PartKind::Wheel) {   // a tyre: axle along x, radius in y/z
    float rr = h.x, w = h.z;
    const int N = 12;
    for (int i = 0; i < N; i++) {
      float a0 = (float)TAU * i / N, a1 = (float)TAU * (i + 1) / N;
      vec3 p0(0, std::cos(a0) * rr, std::sin(a0) * rr), p1(0, std::cos(a1) * rr, std::sin(a1) * rr);
      quad(p0 + vec3(-w, 0, 0), p1 + vec3(-w, 0, 0), p1 + vec3(w, 0, 0), p0 + vec3(w, 0, 0));
      tri(vec3(w, 0, 0), p0 + vec3(w, 0, 0), p1 + vec3(w, 0, 0));
      tri(vec3(-w, 0, 0), p1 + vec3(-w, 0, 0), p0 + vec3(-w, 0, 0));
    }
  } else {
    vec3 c[8];
    for (int i = 0; i < 8; i++) c[i] = vec3((i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z);
    quad(c[0], c[4], c[6], c[2]), quad(c[1], c[3], c[7], c[5]);   // -x, +x
    quad(c[0], c[1], c[5], c[4]), quad(c[2], c[6], c[7], c[3]);   // -y, +y
    quad(c[0], c[2], c[3], c[1]), quad(c[4], c[5], c[7], c[6]);   // -z, +z
  }
  m->mats.push_back(makeMaterial(sp.color, p.kind == PartKind::Engine || p.kind == PartKind::Gearbox ? 0.7f : 0.1f, 0.5f));
  DynMesh::Prim pr;
  pr.count = (u32)m->idx.size();
  m->prims.push_back(pr);
  m->create();
  return m;
}

// the part's state as an item stack's tag (it keeps condition, fluids and its dents)
static json partTag(const VehiclePart& p) {
  json t = {{"condition", p.condition}, {"kind", partKindName(p.kind)}};
  if (p.capacity > 0) t["level"] = p.level;
  if (p.bend != 0) t["bend"] = p.bend;
  return t;
}

u32 vehicleDetach(Scene& sc, Entity& e, const std::string& slot, bool fly, vec3 kick) {
  // (polishD: a network client never takes a part off its copy of a networked vehicle: the server does it, and the
  // loose part comes as a spawn. Asked through the "vehicle.detach" RPC below / the part's interaction.)
  if (!authority() && e.get<NetObject>()) return 0;
  VehiclePart* p = vehicleSlot(e, slot);
  if (!p || p->item.empty() || p->kind == PartKind::Body || !p->entity) return 0;
  WorldXf vx = sc.world(&e), sx = sc.world(p->entity);
  ItemStack st(p->item, 1);
  st.tag = partTag(*p);
  // taken off by hand: set down on the ground outside the body, on the slot's side (never inside the car: a part
  // spawned in the chassis would throw it); torn off: from where it was
  dvec3 at = sx.pos;
  if (!fly) {
    Vehicle* vv = vehicleOf(e);
    vec3 hs = vv ? vv->d.halfSize : vec3(1);
    vec3 l = vec3(p->entity->pos);
    vec3 d(l.x, 0, l.z);
    if (glm::length(d) < 0.05f) d = vec3(-1, 0, 0);   // (the middle: the driver's side)
    d = glm::normalize(d);
    float t = std::min(std::abs(d.x) > 1e-4f ? hs.x / std::abs(d.x) : 1e9f, std::abs(d.z) > 1e-4f ? hs.z / std::abs(d.z) : 1e9f);
    vec3 drop = d * (t + glm::length(p->size) + 0.45f);
    drop.y = std::max(l.y, 0.0f) + 0.3f;
    at = vx.toWorld(dvec3(drop));
  }
  vec3 vel = fly ? vec3(vx.rot * dvec3(kick)) : vec3(0);
  Vehicle* v = vehicleOf(e);
  if (fly && v && v->alive()) vel += vec3(frameXfOf(sc).rot * dvec3(physics().velocity(v->body)));
  std::shared_ptr<DynMesh> mesh = partMesh(e, *p);
  // what it was, before the slot empties
  PartKind kind = p->kind;
  vec3 size = p->size;
  std::string item = p->item;
  float cond = p->condition, level = p->level, cap = p->capacity, bend = p->bend;
  p->item.clear();
  p->level = 0, p->running = false;
  if (VehicleDamage* d = damageOf(e); d && d->rt) {   // its dents leave with it
    int tag = slotIndex(*d->rt, slot);
    if (tag >= 0) {
      for (size_t i = 0; i < d->rt->off.size(); i++)
        if (d->rt->tag[i] == tag) d->rt->off[i] = vec3(0);
      bodyApplyOffsets(*d->rt);
      dentsChanged(e, *d);
    }
  }
  u32 id = items::spawnPickup(sc, st, at, vec3(0));
  if (Entity* pe = sc.get(id)) {
    if (RigidBody* rb = pe->get<RigidBody>()) sc.removeComponent(pe, rb);   // (the part has its own body and look)
    pe->rot = glm::normalize(glm::inverse(frameXfOf(sc).rot) * sx.rot);
    pe->name = items::name(item);
    VehiclePart* lp = sc.add<VehiclePart>(pe);
    lp->slot = slot, lp->kind = kind, lp->item = item, lp->size = size, lp->condition = cond, lp->level = level, lp->capacity = cap, lp->bend = bend;
    lp->attached = false;
    lp->mesh = mesh;
    if (Interactable* it = pe->get<Interactable>()) it->range = 2.6f, it->needLook = true;
    looseKicks()[id] = vel;   // (given when its body is made)
  }
  kit::send(sc, "vehiclePartDetached", e.id, id, json{{"slot", slot}, {"item", item}, {"loose", id}, {"flew", fly}});
  KLOG("vehicle %s: %s came off (%s)", e.name.c_str(), slot.c_str(), fly ? "flying" : "removed");
  return id;
}
bool vehicleInstall(Scene& sc, Entity& e, const std::string& slot, const std::string& item, const json& tag) {
  VehiclePart* p = vehicleSlot(e, slot);
  if (!p || !p->item.empty()) return false;
  const ItemDef* def = items::def(item);
  json ps = partStats(item);
  if (!def || partKindFrom(ps.value("kind", std::string())) != p->kind) return false;
  p->item = item;
  fillFromItem(*p, tag);
  p->attached = true;
  kit::send(sc, "vehiclePartInstalled", e.id, 0, json{{"slot", slot}, {"item", item}});
  KLOG("vehicle %s: %s fitted in %s", e.name.c_str(), item.c_str(), slot.c_str());
  return true;
}

void VehiclePart::onRemove(Scene&) {
  if (body != NO_BODY && gen == physics().generation()) physics().remove(body);
  body = NO_BODY;
  fx = 0;   // (the effect is a child of the slot: it goes with it)
  mesh.reset();
}

static void shatter(Scene& sc, Entity& vehicle, VehiclePart& p) {
  if (!p.entity) return;
  WorldXf w = sc.world(p.entity);
  u32 fx = vfxSpawn("sparks", w.pos);
  if (Entity* fe = sc.get(fx)) {   // glass, not sparks: small pale bits that fall and bounce
    std::vector<Entity*> es = {fe};
    for (u32 c : fe->children)
      if (Entity* ce = sc.get(c)) es.push_back(ce);
    for (Entity* x : es)
      if (auto* pe = x->get<ParticleEmitter>()) {
        pe->colorA = vec3(0.75f, 0.85f, 0.9f), pe->colorB = vec3(0.5f, 0.65f, 0.75f);
        pe->intensity = 1.2f, pe->blend = ParticleBlend::Alpha, pe->lit = true;
        pe->burstCount = 160, pe->sizeMin = 0.012f, pe->sizeMax = 0.03f, pe->gravityScale = 1, pe->speedMin = 1, pe->speedMax = 3.5f;
        pe->restart();
      }
  }
  kit::send(sc, "vehicleWindowShattered", vehicle.id, 0, json{{"slot", p.slot}, {"pos", {w.pos.x, w.pos.y, w.pos.z}}});
}

// ---- interaction: what holding "interact" on a slot does for this user ----------------------------------------------------------
namespace {
enum class Act { None, Remove, Install, Repair, Hammer, Refill };
struct Plan {
  Act act = Act::None;
  std::string needs, prompt, item;
  float hold = 1;
  u32 lying = 0;   // Install: a part lying on the ground beside the slot (dragged there: an engine is no backpack item)
};
// a part item lying within reach of the slot (world pickups), of a kind the slot takes
u32 lyingNear(Scene& sc, Entity& slot, const std::string& tag) {
  WorldXf sx = sc.world(&slot);
  u32 best = 0;
  double bd = 2.5;
  for (auto& [id, e] : sc.entities()) {
    ItemPickup* ip = e->get<ItemPickup>();
    const ItemDef* d = ip ? items::def(ip->item) : nullptr;
    if (!d || !d->hasTag(tag)) continue;
    double dd = glm::distance(sc.world(e.get()).pos, sx.pos);
    if (dd < bd) bd = dd, best = id;
  }
  return best;
}
const ItemStack* carried(Scene& sc, u32 user, const std::function<bool(const ItemStack&)>& want) {
  Entity* u = sc.get(user);
  Inventory* inv = u ? u->get<Inventory>() : nullptr;
  if (!inv) return nullptr;
  for (auto& s : inv->slots)
    if (!s.empty() && want(s)) return &s;
  return nullptr;
}
// what the user holds (kits Equipment "mainhand"): it picks the job (a fuel can refuels, a repair kit mends, a hammer
// beats out dents); with nothing held the inventory decides, and a bolted part comes off with the tool it needs
const ItemStack* held(Scene& sc, u32 user) {
  Entity* u = sc.get(user);
  Equipment* eq = u ? u->get<Equipment>() : nullptr;
  if (!eq) return nullptr;
  auto it = eq->worn.find("mainhand");
  return it == eq->worn.end() || it->second.empty() ? nullptr : &it->second;
}
Plan planFor(Scene& sc, Entity& vehicle, VehiclePart& p, u32 user) {
  Plan pl;
  std::string nm = partName(p);
  const ItemStack* hand = held(sc, user);
  const ItemDef* hd = hand ? items::def(hand->id) : nullptr;
  auto handHas = [&](const char* tag) { return hd && hd->hasTag(tag); };
  if (p.kind == PartKind::Body) {
    pl.act = Act::Hammer, pl.needs = handHas("hammer") ? "" : "#hammer", pl.hold = 2;
    pl.prompt = strf("Hammer out dents (body %.0f%%)", p.condition);
    return pl;
  }
  if (p.item.empty()) {
    std::string tag = std::string("part:") + partKindName(p.kind);
    std::transform(tag.begin(), tag.end(), tag.begin(), ::tolower);
    const ItemStack* s = hd && hd->hasTag(tag) ? hand : carried(sc, user, [&](const ItemStack& x) { const ItemDef* d = items::def(x.id); return d && d->hasTag(tag); });
    u32 lying = s || !p.entity ? 0 : lyingNear(sc, *p.entity, tag);
    if (s) {
      pl.act = Act::Install, pl.needs = s == hand ? "" : s->id, pl.item = s->id, pl.hold = 1.0f + bolts(p.kind) * 0.25f;
      pl.prompt = "Fit " + items::name(s->id);
    } else if (Entity* le = lying ? sc.get(lying) : nullptr) {
      pl.act = Act::Install, pl.item = le->get<ItemPickup>()->item, pl.lying = lying, pl.hold = 1.0f + bolts(p.kind) * 0.25f;
      pl.needs = p.kind == PartKind::Light || p.kind == PartKind::Window || p.kind == PartKind::Seat ? "#screwdriver" : "#wrench";
      if (handHas(pl.needs.c_str() + 1)) pl.needs.clear();
      pl.prompt = "Fit the " + items::name(pl.item) + " lying here";
    } else {
      pl.act = Act::Install, pl.needs = "#" + tag, pl.hold = 1;
      pl.prompt = "Empty " + p.slot;
    }
    return pl;
  }
  std::string fl = fluidOf(p.kind);
  auto isFluid = [&](const ItemStack& x) { const ItemDef* d = items::def(x.id); return d && d->data.value("fluid", std::string()) == fl; };
  auto refill = [&](const ItemStack& s) {
    pl.act = Act::Refill, pl.needs = s.id, pl.item = s.id, pl.hold = 2;
    pl.prompt = strf("%s (%.0f / %.0f)", fl == "fuel" ? "Refuel" : fl == "coolant" ? "Top up coolant" : fl == "oil" ? "Add oil" : "Charge battery", p.level, p.capacity);
  };
  auto repair = [&]() {
    pl.act = Act::Repair, pl.needs = "#repair", pl.hold = 3;
    pl.prompt = strf("Repair %s (%.0f%%)", nm.c_str(), p.condition);
  };
  Entity* ue = sc.get(user);
  if (ue && ue->get<Equipment>()) {   // hands: what is held says what to do; empty hands (or a tool) take parts off
    if (hand && !fl.empty() && isFluid(*hand) && p.level < p.capacity * 0.98f) return refill(*hand), pl.needs.clear(), pl;
    if (handHas("repair") && p.condition < 99.5f) return repair(), pl.needs.clear(), pl;
  } else {      // no hands: what the inventory allows, fluids and repairs first
    if (!fl.empty() && p.level < p.capacity * 0.98f)
      if (const ItemStack* s = carried(sc, user, isFluid)) return refill(*s), pl;
    if (p.condition < 95 && carried(sc, user, [](const ItemStack& x) { const ItemDef* d = items::def(x.id); return d && d->hasTag("repair"); })) return repair(), pl;
  }
  pl.act = Act::Remove, pl.needs = toolFor(p.kind), pl.hold = 1.0f + bolts(p.kind) * 0.3f;
  if (handHas(pl.needs.c_str() + 1)) pl.needs.clear();   // (held: the kits only count the backpack)
  pl.prompt = strf("Remove %s (%.0f%%)", nm.c_str(), p.condition);
  (void)vehicle;
  return pl;
}
// one of an item used up: from the hand if it is held there, else from the backpack
void useUp(Scene& sc, u32 user, const std::string& want) {
  Entity* u = sc.get(user);
  if (NetObject* no = u ? u->get<NetObject>() : nullptr; no && no->owner != net::localPeer() && net::role() == NetRole::Host) {
    net::rpc(no->owner, "vehicle.useup", json{{"user", user}, {"want", want}});   // (a client's player: its machine owns its hands)
    return;
  }
  Equipment* eq = u ? u->get<Equipment>() : nullptr;
  if (eq) {
    auto it = eq->worn.find("mainhand");
    if (it != eq->worn.end() && !it->second.empty() && items::matches(want, it->second.id)) {
      std::string id = it->second.id;
      if (--it->second.n <= 0) {   // the last one in the hand: another from the backpack, if there is one
        it->second.clear();
        if (items::take(sc, user, id, 1) == 1) it->second = ItemStack(id, 1);
      }
      eq->rev++;
      return;
    }
  }
  items::take(sc, user, want, 1);
}
// the user's eye ray (local players: their camera; others: their entity)
bool eyeRay(Scene& sc, u32 user, dvec3& o, dvec3& d) {
  for (auto& lp : engine().players)
    if (lp.entity == user) {
      o = lp.cam.pos, d = lp.cam.forward();
      return true;
    }
  Entity* u = sc.get(user);
  if (!u) return false;
  WorldXf w = sc.world(u);
  o = w.pos + w.rot * dvec3(0, 1.5, 0), d = w.rot * dvec3(0, 0, -1);
  return true;
}
void onInteract(Scene& sc, const kit::Event& ev) {
  Entity* se = sc.get(ev.entity);
  VehiclePart* p = se ? se->get<VehiclePart>() : nullptr;
  Entity* ve = se ? sc.get(se->parent) : nullptr;
  if (!p || !p->attached || !ve || !vehicleOf(*ve) || !authority()) return;
  Plan pl = planFor(sc, *ve, *p, ev.other);
  if (!pl.needs.empty() && items::count(sc, ev.other, pl.needs) <= 0) return;
  switch (pl.act) {
    case Act::Remove: vehicleDetach(sc, *ve, p->slot, false); break;
    case Act::Install: {
      if (pl.item.empty()) return;
      if (Entity* le = pl.lying ? sc.get(pl.lying) : nullptr) {   // bolted in from the ground
        ItemPickup* ip = le->get<ItemPickup>();
        json tag = ip ? ip->tag : json();
        if (VehiclePart* lp = le->get<VehiclePart>()) tag = json{{"condition", lp->condition}, {"level", lp->level}, {"bend", lp->bend}};
        if (vehicleInstall(sc, *ve, p->slot, pl.item, tag)) sc.destroy(pl.lying);
        break;
      }
      const ItemStack* s = held(sc, ev.other);
      if (!s || s->id != pl.item) s = carried(sc, ev.other, [&](const ItemStack& x) { return x.id == pl.item; });
      json tag = s ? s->tag : json();
      if (vehicleInstall(sc, *ve, p->slot, pl.item, tag)) useUp(sc, ev.other, pl.item);
      break;
    }
    case Act::Repair: {
      useUp(sc, ev.other, "#repair");
      p->condition = std::min(100.0f, p->condition + 40);
      p->bend *= 0.4f;
      if (isPanelKind(p->kind)) {
        WorldXf vx = sc.world(ve), sx = sc.world(se);
        vehicleHammer(*ve, vec3(vx.toLocal(sx.pos)), glm::length(p->size) + 0.2f, 0.6f);
      }
      kit::send(sc, "vehicleRepaired", ve->id, ev.other, json{{"slot", p->slot}, {"condition", p->condition}});
      break;
    }
    case Act::Hammer: {   // where the user looks at the body, else the worst dent
      VehicleDamage* d = damageOf(*ve);
      if (!d || !d->rt) return;
      WorldXf vx = sc.world(ve);
      vec3 at(0);
      float best = -1;
      dvec3 o, dir;
      if (eyeRay(sc, ev.other, o, dir)) {
        vec3 lo = vec3(vx.toLocal(o)), ld = vec3(glm::inverse(vx.rot) * dir);
        for (size_t i = 0; i < d->rt->rest.size(); i++) {   // the dented vertex nearest the ray
          vec3 x = d->rt->rest[i] + d->rt->off[i];
          float t = glm::dot(x - lo, ld);
          if (t < 0 || t > 4) continue;
          float dd = glm::length(x - (lo + ld * t));
          float score = glm::length(d->rt->off[i]) * 2 - dd;
          if (dd < 0.8f && score > best) best = score, at = d->rt->rest[i];
        }
      }
      if (best < 0)
        for (size_t i = 0; i < d->rt->rest.size(); i++)
          if (float l = glm::length(d->rt->off[i]); l > best) best = l, at = d->rt->rest[i];
      vehicleHammer(*ve, at, 0.7f, 0.5f);
      kit::send(sc, "vehicleRepaired", ve->id, ev.other, json{{"slot", "body"}, {"point", {at.x, at.y, at.z}}});
      break;
    }
    case Act::Refill: {
      const ItemDef* d = items::def(pl.item);
      float amount = d ? d->data.value("litres", d->data.value("amount", 10.0f)) : 10.0f;
      useUp(sc, ev.other, pl.item);
      p->level = std::min(p->capacity, p->level + amount);
      kit::send(sc, "vehicleRepaired", ve->id, ev.other, json{{"slot", p->slot}, {"level", p->level}});
      break;
    }
    default: break;
  }
}
}  // namespace
// ---- the running vehicle -------------------------------------------------------------------------------------------------------
namespace {
struct Parts {
  VehiclePart *engine = nullptr, *gearbox = nullptr, *radiator = nullptr, *battery = nullptr, *tank = nullptr, *body = nullptr;
  bool gearboxSlot = false, radiatorSlot = false, engineSlot = false;   // (a bike has no gearbox slot, an air-cooled one no radiator)
  std::vector<VehiclePart*> wheels, susp, lights, windows, panels;
};
Parts gather(Entity& e) {
  Parts P;
  for (VehiclePart* p : vehicleParts(e)) {
    bool in = !p->item.empty() && p->attached;
    P.gearboxSlot |= p->kind == PartKind::Gearbox, P.radiatorSlot |= p->kind == PartKind::Radiator, P.engineSlot |= p->kind == PartKind::Engine;
    switch (p->kind) {
      case PartKind::Engine: if (in) P.engine = p; break;
      case PartKind::Gearbox: if (in) P.gearbox = p; break;
      case PartKind::Radiator: if (in) P.radiator = p; break;
      case PartKind::Battery: if (in) P.battery = p; break;
      case PartKind::FuelTank: if (in) P.tank = p; break;
      case PartKind::Body: P.body = p; break;
      case PartKind::Wheel: P.wheels.push_back(p); break;
      case PartKind::Suspension: P.susp.push_back(p); break;
      case PartKind::Light: P.lights.push_back(p); break;
      case PartKind::Window: P.windows.push_back(p); break;
      default: break;
    }
    if (isPanelKind(p->kind)) P.panels.push_back(p);
  }
  return P;
}

void fxAt(Scene& sc, Entity& vehicle, VehiclePart& p, const char* preset, bool on) {
  Entity* fe = p.fx ? sc.get(p.fx) : nullptr;
  if (!on) {
    if (fe) sc.destroy(p.fx);
    p.fx = 0;
    return;
  }
  if (fe || !p.entity) return;
  for (u32 c : p.entity->children)   // one there already (a save, the network)
    if (Entity* x = sc.get(c); x && x->name.rfind(std::string("FX ") + preset, 0) == 0) {
      p.fx = c;
      return;
    }
  if (!authority()) return;
  WorldXf w = sc.world(p.entity);
  p.fx = vfxSpawn(preset, w.pos + sc.world(&vehicle).rot * dvec3(0, 0.3, 0), p.entity->id);
  if (Entity* x = sc.get(p.fx)) {
    x->name = std::string("FX ") + preset + " (" + p.slot + ")";
    x->pos = dvec3(0, p.size.y + 0.15, 0);
    if (auto* pe = x->get<ParticleEmitter>()) pe->rate *= 0.5f;
  }
}

void simulate(Scene& sc, Entity& e, VehicleDamage& d, Vehicle& v, Parts& P, double dt) {
  float h = (float)dt;
  const VehicleTelemetry& t = v.telemetry;
  Script* s = e.get<Script>();
  bool driver = s && s->props.value("driver", 0u) != 0;
  float load = std::clamp(std::abs(t.throttle), 0.0f, 1.0f) * std::clamp(t.rpm / std::max(1.0f, v.d.maxRpm), 0.1f, 1.0f);
  WorldXf w = sc.world(&e);
  float ambient = env::temperatureAt(w.pos);
  if (VehiclePart* eng = P.engine) {
    bool fuel = P.tank && P.tank->level > 0.01f;
    bool canRun = eng->condition > 0 && fuel && eng->temperature < 130 && (P.gearbox || !P.gearboxSlot);
    if (eng->running && (!canRun || !driver)) {
      eng->running = false;
      if (driver) kit::send(sc, "vehicleEngine", e.id, 0, json{{"state", "stall"}, {"why", eng->condition <= 0 ? "seized" : !fuel ? "no fuel" : eng->temperature >= 130 ? "overheated" : "no gearbox"}});
    }
    bool battery = P.battery && P.battery->level > 2 && P.battery->condition > 10;
    if (!eng->running && canRun && driver && std::abs(t.throttle) > 0.05f && battery) {
      eng->running = true;
      P.battery->level -= 0.4f;
      kit::send(sc, "vehicleEngine", e.id, 0, json{{"state", "start"}});
    }
    // heat in, heat out (coolant through the radiator, faster with speed; a thermostat holds ~88 C)
    float heat = eng->running ? 0.35f + 2.4f * load : 0.0f;
    float coolant = !P.radiatorSlot ? 1.0f : P.radiator && P.radiator->capacity > 0 ? std::clamp(P.radiator->level / P.radiator->capacity, 0.0f, 1.0f) : 0.0f;
    float rad = !P.radiatorSlot ? 1.0f : P.radiator ? std::clamp(P.radiator->condition / 100.0f, 0.0f, 1.0f) * stat(P.radiator->item, "cooling", 1.0f) : 0.0f;
    float cf = coolant * rad * (1.0f + std::abs(t.speed) / 20.0f);
    float cooling = eng->temperature > 88 ? 0.045f * (eng->temperature - ambient) * cf : 0.0f;
    cooling += 0.004f * (eng->temperature - ambient);   // through the block
    float before = eng->temperature;
    eng->temperature += (heat - cooling) * h;
    if (eng->temperature > 110) {
      eng->condition = std::max(0.0f, eng->condition - (eng->temperature - 110) * 0.06f * h);
      if (before <= 110) kit::send(sc, "vehicleEngine", e.id, 0, json{{"state", "overheat"}, {"temperature", eng->temperature}});
    }
    // oil: leaks from a broken engine; too little wears it
    if (eng->condition < 40) eng->level = std::max(0.0f, eng->level - 0.004f * h);
    if (eng->running && eng->level < 1) eng->condition = std::max(0.0f, eng->condition - 0.4f * h);
    if (eng->running && P.tank) P.tank->level = std::max(0.0f, P.tank->level - (0.0003f + 0.0045f * load) * stat(eng->item, "fuelUse", 1.0f) * h);
  }
  if (P.radiator && P.radiator->condition < 70) P.radiator->level = std::max(0.0f, P.radiator->level - (70 - P.radiator->condition) / 70 * 0.04f * h);
  if (P.tank && P.tank->condition < 50) P.tank->level = std::max(0.0f, P.tank->level - (50 - P.tank->condition) / 50 * 0.02f * h);
  if (P.battery) {
    bool run = P.engine && P.engine->running;
    if (run) P.battery->level = std::min(P.battery->capacity, P.battery->level + 0.01f * h);
    else if (d.lights) P.battery->level = std::max(0.0f, P.battery->level - 0.006f * h);
  }
  // tyres wear with slip
  for (VehiclePart* p : P.wheels) {
    if (p->item.empty() || !p->attached || p->wheel < 0 || p->wheel >= (int)t.wheels.size()) continue;
    const WheelState& ws = t.wheels[p->wheel];
    if (!ws.contact) continue;
    float slip = std::min(std::abs(ws.slipLong), 1.0f) + std::min(std::abs(ws.slipLat), 1.0f) * 0.5f;   // (Jolt's slip ratio is unbounded in a wheelspin)
    if (slip > 0.15f) p->condition = std::max(0.0f, p->condition - (slip - 0.15f) * std::abs(t.speed) * 0.004f * stat(p->item, "wear", 1.0f) * h);
  }
  // smoke from a sick engine, steam from a boiling one
  if (P.engine) {
    fxAt(sc, e, *P.engine, "smoke", P.engine->condition < 35);
  }
  if (P.radiator) fxAt(sc, e, *P.radiator, "steam", P.engine && P.engine->temperature > 108);
}

// what the parts make of the vehicle (every machine: a client predicting the car needs the same numbers)
VehicleTuning tuning(Vehicle& v, Parts& P) {
  VehicleTuning t;
  float engine = 0;
  if (P.engine && P.engine->running) {
    engine = stat(P.engine->item, "power", 1.0f) * (0.3f + 0.7f * P.engine->condition / 100.0f);
    if (P.engine->temperature > 115) engine *= 0.5f;
  }
  float gear = P.gearbox ? 0.45f + 0.55f * P.gearbox->condition / 100.0f : P.gearboxSlot ? 0.0f : 1.0f;
  t.torque = engine * gear;
  int n = (int)v.telemetry.wheels.size();
  if (n == 0) n = v.d.type == VehicleType::Motorcycle ? 2 : std::clamp(v.d.axles, 1, 8) * 2;
  t.grip.assign(n, 1.0f), t.toe.assign(n, 0.0f), t.radius.assign(n, 1.0f), t.spring.assign(n, 1.0f);
  for (VehiclePart* p : P.wheels) {
    if (p->wheel < 0 || p->wheel >= n) continue;
    if (p->item.empty() || !p->attached) {
      t.grip[p->wheel] = 0.25f, t.radius[p->wheel] = 0.35f;   // on the hub
      continue;
    }
    float c = p->condition;
    t.grip[p->wheel] = stat(p->item, "grip", 1.0f) * (c < 10 ? 0.35f : 0.72f + 0.28f * c / 100.0f);
    if (c < 10) t.radius[p->wheel] = 0.88f;   // flat
    t.toe[p->wheel] += p->bend;
  }
  for (VehiclePart* s : P.susp) {
    int axle = s->wheel;
    for (int side = 0; side < 2; side++) {
      int w = v.d.type == VehicleType::Motorcycle ? axle : axle * 2 + side;
      if (w < 0 || w >= n) continue;
      if (s->item.empty() || !s->attached) {
        t.spring[w] = 0.35f;
        continue;
      }
      t.toe[w] += s->bend;
      if (s->condition < 50) t.spring[w] = 0.6f + 0.4f * s->condition / 50.0f;
    }
  }
  return t;
}
}  // namespace

void partsFrame(Scene& sc, double dt) {
  Physics& Ph = physics();
  bool auth = authority();
  for (auto& [id, eu] : sc.entities()) {
    Entity& e = *eu;
    VehiclePart* lp = e.get<VehiclePart>();
    // loose parts: a body of their own (made by the machine that owns them), the entity follows it
    if (lp && !lp->attached) {
      if (lp->gen != Ph.generation()) lp->body = NO_BODY, lp->gen = Ph.generation();
      if (lp->body != NO_BODY && !Ph.exists(lp->body)) lp->body = NO_BODY;
      bool owner = auth;
      if (sc.playing && owner && e.parent == sc.activeFrame && lp->body == NO_BODY) {
        BodyDesc bd;
        bd.shape = makeBoxShape(glm::max(lp->size, vec3(0.02f)));
        bd.pos = e.pos, bd.rot = e.rot;
        float vol = 8 * std::max(0.02f, lp->size.x) * std::max(0.02f, lp->size.y) * std::max(0.02f, lp->size.z);
        float mass = stat(lp->item, "mass", partSpec(lp->kind).mass);
        bd.density = std::clamp(mass / vol, 50.0f, 20000.0f);
        bd.friction = 0.7f, bd.restitution = 0.15f;
        bd.user = e.id;
        lp->body = Ph.add(bd);
        auto& kicks = looseKicks();
        if (auto it = kicks.find(e.id); it != kicks.end()) {
          WorldXf fx = frameXfOf(sc);
          Ph.setVelocity(lp->body, vec3(glm::inverse(fx.rot) * dvec3(it->second)));
          Ph.setAngularVelocity(lp->body, vec3(2.5f, 1.2f, -1.8f));
          kicks.erase(it);
        }
      }
      if (lp->body != NO_BODY) {
        Ph.drawTransform(lp->body, e.pos, e.rot);
        if (Ph.isActive(lp->body)) sc.physicsViewers.push_back({sc.activeFrame, e.pos});
      }
      if (!lp->mesh && !engine().server) {   // (a part that came from a save or the network: its plain shape)
        Entity dummy;
        lp->mesh = partMesh(dummy, *lp);
      }
      continue;
    }
    VehicleDamage* d = e.get<VehicleDamage>();
    Vehicle* v = e.get<Vehicle>();
    if (!d || !v) continue;
    Parts P = gather(e);
    if (sc.playing && dt > 0 && auth && d->simulate && d->enabled) simulate(sc, e, *d, *v, P, dt);
    if (sc.playing && v->alive() && (P.engineSlot || !P.wheels.empty())) {
      VehicleTuning tu = tuning(*v, P);
      if (!P.engineSlot) tu.torque = 1;   // (a trailer: nothing to drive it anyway)
      vehicleApplyTuning(v->body, tu);
    }
    // looks: panels that are gone, broken lights, shattered windows; headlights on
    if (d->rt && d->rt->model) {
      VehicleDamageRt& r = *d->rt;
      for (VehiclePart* p : P.panels) {
        int tag = slotIndex(r, p->slot);
        bool gone = p->item.empty() || !p->attached || (p->kind == PartKind::Window && p->condition <= 0);
        bodyHideSlot(r, tag, gone);
        if (p->kind == PartKind::Light && !r.gltf && tag >= 0) {
          int want = p->condition <= 0 ? 6 : (p->slot.size() >= 2 && p->slot[p->slot.size() - 2] == 'r') || p->slot == "light_r" ? 5 : 4;
          bool changed = false;
          for (auto& pr : r.dyn.prims)
            if (pr.tag == tag && pr.material != want && pr.material >= 4 && pr.material <= 6) pr.material = want, changed = true;
          if (changed) r.dyn.syncPrims();
        }
      }
      if (!r.gltf && r.dyn.mats.size() > 5 && r.lightsShown != d->lights) {
        r.lightsShown = d->lights;
        r.dyn.mats[4].emissive = d->lights ? vec3(14, 13, 11) : vec3(0.4f, 0.4f, 0.35f);
        r.dyn.mats[5].emissive = d->lights ? vec3(3, 0.1f, 0.05f) : vec3(0.3f, 0, 0);
        r.dyn.syncPrims();
      }
    }
  }
  // interaction prompts: what the nearest local player could do at each slot
  Engine& en = engine();
  if (!sc.playing || en.players.empty()) return;
  for (auto& [id, eu] : sc.entities()) {
    VehiclePart* p = eu->get<VehiclePart>();
    Interactable* it = eu->get<Interactable>();
    Entity* ve = p && p->attached ? sc.get(eu->parent) : nullptr;
    if (!p || !it || !ve || !vehicleOf(*ve)) continue;
    u32 user = 0;
    double bd = 6;
    WorldXf sx = sc.world(eu.get());
    for (auto& lpl : en.players) {
      Entity* pe = sc.get(lpl.entity);
      if (pe && pe->enabled && glm::distance(sc.world(pe).pos, sx.pos) < bd) bd = glm::distance(sc.world(pe).pos, sx.pos), user = pe->id;
    }
    if (!user) continue;   // (nobody near: left as it is; "enabled" is never toggled, it would replicate to other players)
    Plan pl = planFor(sc, *ve, *p, user);
    if (it->prompt != pl.prompt) it->prompt = pl.prompt;
    if (it->needs != pl.needs) it->needs = pl.needs;
    if (it->hold != pl.hold) it->hold = pl.hold;
    if (it->consume) it->consume = false;
  }
}

// ---- drawing: loose parts and headlights ------------------------------------------------------------------------------------------
void partsDraw(const Scene& sc, FrameScene& fs) {
  for (auto& [id, eu] : sc.entities()) {
    Entity& e = *eu;
    if (!e.enabled) continue;
    if (VehiclePart* p = e.get<VehiclePart>(); p && !p->attached && p->mesh && p->mesh->ready()) {
      WorldXf xf = sc.world(&e);
      ModelDraw md;
      md.model = p->mesh->model.get();
      md.pos = xf.pos, md.rot = xf.rot, md.entity = id;
      fs.models.push_back(md);
      continue;
    }
    VehicleDamage* d = e.get<VehicleDamage>();
    if (!d || !d->lights) continue;
    for (VehiclePart* p : vehicleParts(e)) {
      if (p->kind != PartKind::Light || p->item.empty() || p->condition <= 0 || !p->entity) continue;
      bool rear = (p->slot.size() >= 2 && p->slot[p->slot.size() - 2] == 'r') || p->slot == "light_r";
      if (rear) continue;
      WorldXf xf = sc.world(p->entity);
      LightDraw ld;
      ld.type = LightType::Spot;
      ld.pos = xf.pos;
      ld.dir = vec3(glm::normalize(xf.rot * dvec3(0, -0.12, -1)));
      ld.color = vec3(1, 0.95f, 0.85f) * 60.0f;
      ld.range = 45;
      ld.outerCos = std::cos(0.55f), ld.innerCos = std::cos(0.3f);
      ld.entity = id;
      fs.lights.push_back(ld);
    }
  }
}

// ---- the driver's HUD ---------------------------------------------------------------------------------------------------------
static void hud(LocalPlayer& lp, ivec4 r) {
  Scene& sc = engine().scene;
  Entity* car = nullptr;
  for (auto& [id, e] : sc.entities())
    if (Script* s = e->get<Script>(); s && e->get<VehicleDamage>() && lp.entity && s->props.value("driver", 0u) == lp.entity) car = e.get();
  if (!car) return;
  Parts P = gather(*car);
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  float w = 230, h = 92;
  ImVec2 a(r.x + 24, r.y + r.w - h - 90), b(a.x + w, a.y + h);
  dl->AddRectFilled(a, b, IM_COL32(20, 24, 32, 170), 8);
  ImU32 white = IM_COL32(235, 240, 255, 230), warn = IM_COL32(255, 120, 60, 255), ok = IM_COL32(120, 220, 130, 255);
  float y = a.y + 8;
  auto line = [&](const std::string& s, ImU32 c) {
    dl->AddText(ImVec2(a.x + 12, y), c, s.c_str());
    y += 19;
  };
  if (P.engine) {
    bool hot = P.engine->temperature > 105;
    line(strf("Engine %s %3.0f%%   %3.0f C", P.engine->running ? "on " : "off", P.engine->condition, P.engine->temperature), hot || P.engine->condition < 35 ? warn : white);
  } else line("No engine", warn);
  if (P.tank) line(strf("Fuel %4.1f / %.0f L", P.tank->level, P.tank->capacity), P.tank->level < 5 ? warn : white);
  std::string flags;
  if (P.radiator && P.radiator->level < P.radiator->capacity * 0.4f) flags += "COOLANT ";
  if (P.battery && P.battery->level < 5) flags += "BATTERY ";
  for (auto* wp : P.wheels)
    if (!wp->item.empty() && wp->condition < 10) flags += "FLAT ";
  for (auto* wp : P.wheels)
    if (wp->item.empty()) flags += "WHEEL! ";
  if (P.engine && P.engine->level < 1.5f) flags += "OIL ";
  line(flags.empty() ? "all good" : flags, flags.empty() ? ok : warn);
  if (VehicleDamage* d = car->get<VehicleDamage>()) line(strf("Body %.0f%%  lights %s", P.body ? P.body->condition : 100.0f, d->lights ? "on" : "off"), white);
}

// ---- commands -----------------------------------------------------------------------------------------------------------------
static json fail(const std::string& m) { return json{{"error", m}}; }
static json partJson(const VehiclePart& p) {
  json j = {{"slot", p.slot}, {"kind", partKindName(p.kind)}, {"item", p.item}, {"condition", std::round(p.condition * 10) / 10}};
  if (p.capacity > 0) j["level"] = std::round(p.level * 100) / 100, j["capacity"] = p.capacity;
  if (p.kind == PartKind::Engine) j["temperature"] = std::round(p.temperature * 10) / 10, j["running"] = p.running;
  if (p.bend != 0) j["bendDeg"] = glm::degrees(p.bend);
  if (p.wheel >= 0) j["wheel"] = p.wheel;
  return j;
}

void registerVehicleParts() {
  ComponentType t{"VehiclePart", "Physics",
                  "A slot on a vehicle and the part in it (engine, wheel, hood...): condition, fluids, temperature. Hold interact to remove (wrench), fit, repair, refuel.",
                  {}, [] { return std::make_unique<VehiclePart>(); }};
  t.fields = {
      KFIELD(VehiclePart, slot, FieldType::String, 0, 0, "its name on the vehicle (engine, wheel_fl, hood...)"),
      enumField(KFIELD(VehiclePart, kind, FieldType::Enum),
                {"Body", "Engine", "Gearbox", "Radiator", "Battery", "FuelTank", "Wheel", "Suspension", "Door", "Hood", "Trunk", "Bumper", "Light", "Window", "Seat", "Other"}),
      KFIELD(VehiclePart, item, FieldType::String, 0, 0, "the part fitted (an item id, data/items/vehicle_parts.json); empty = nothing"),
      KFIELD(VehiclePart, condition, FieldType::Float, 0, 100, "0 broken .. 100 new (tyres: tread)"),
      KFIELD(VehiclePart, level, FieldType::Float, 0, 1000, "fuel / coolant / oil (L), charge (Ah)"),
      KFIELD(VehiclePart, capacity, FieldType::Float, 0, 1000),
      KFIELD(VehiclePart, temperature, FieldType::Float, -50, 200, "engines: deg C"),
      KFIELD(VehiclePart, running, FieldType::Bool, 0, 0, "engines: turning"),
      KFIELD(VehiclePart, size, FieldType::Vec3, 0.005f, 5, "half extents: what it covers, its loose shape"),
      KFIELD(VehiclePart, wheel, FieldType::Int, -1, 16, "Wheel: the Vehicle's wheel; Suspension: its axle"),
      KFIELD(VehiclePart, bend, FieldType::Float, -0.5f, 0.5f, "misalignment (rad): the car pulls"),
      KFIELD(VehiclePart, attached, FieldType::Bool, 0, 0, "false: a loose part in the world"),
  };
  registerComponentType(t);
  kit::on("interact", onInteract);
  net::rpcRegister("vehicle.useup", [](const NetCall& c) { useUp(engine().scene, c.args.value("user", 0u), c.args.value("want", std::string())); });
  engine().addHud(hud);
  registerCommand("vehicle.parts", "vehicle.parts [entity]: every slot: part, condition, fluids, engine temperature", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = vehicleArg(sc, a, 1);
    if (!e) return fail("no vehicle");
    json r = json::array();
    for (auto* p : vehicleParts(*e)) r.push_back(partJson(*p));
    return json{{"id", e->id}, {"name", e->name}, {"parts", r}};
  });
  registerCommand("vehicle.setup", "vehicle.setup [entity] [car|truck|bike|trailer|tank]: damage and the default slots and parts on a vehicle", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = vehicleArg(sc, a, 1);
    if (!e) return fail("no vehicle");
    std::string kind = a.size() > 2 ? a[2] : "";
    if (!e->get<VehicleDamage>()) sc.add<VehicleDamage>(e);
    vehicleSetupParts(sc, *e, kind);
    return json{{"id", e->id}, {"slots", vehicleParts(*e).size()}};
  });
  registerCommand("vehicle.repair", "vehicle.repair [entity] [all|body|<slot>] [percent]: repair at once (all: every part, dents and fluids)", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = vehicleArg(sc, a, 1);
    if (!e) return fail("no vehicle");
    size_t i = a.size() > 1 && kit::entityArg(a[1]) == e ? 2 : 1;
    std::string what = i < a.size() ? a[i] : "all";
    float pct = i + 1 < a.size() ? std::stof(a[i + 1]) : 100;
    if (what == "all" || what == "body") {
      VehicleDamage* d = damageOf(*e);
      if (d && d->rt) vehicleHammer(*e, vec3(0), -1, pct / 100.0f);
    }
    for (auto* p : vehicleParts(*e)) {
      if (what != "all" && p->slot != what) continue;
      if (p->item.empty() && p->kind != PartKind::Body && what == "all") continue;
      p->condition = std::min(100.0f, p->condition + pct);
      p->bend *= 1 - pct / 100;
      if (what == "all") {
        if (p->capacity > 0) p->level = p->capacity;
        if (p->kind == PartKind::Engine) p->temperature = 20;
      }
    }
    kit::send(sc, "vehicleRepaired", e->id, 0, json{{"slot", what}, {"amount", pct}});
    return damageJson(*e);
  });
  registerCommand("vehicle.swap", "vehicle.swap <slot> <item> [entity]: replace a part (the old one is dropped beside the car)", [](auto& a) {
    Scene& sc = engine().scene;
    if (a.size() < 3) return fail("vehicle.swap <slot> <item> [entity]");
    Entity* e = vehicleArg(sc, a, 3);
    if (!e || !vehicleSlot(*e, a[1])) return fail("no such vehicle / slot");
    u32 old = vehicleDetach(sc, *e, a[1], false);
    if (!vehicleInstall(sc, *e, a[1], a[2])) return fail("that item does not fit " + a[1]);
    return json{{"slot", a[1]}, {"fitted", a[2]}, {"oldDropped", old}, {"part", partJson(*vehicleSlot(*e, a[1]))}};
  });
  {   // (polishD) a client's request to take a part off: the server checks it has a player next to the vehicle
    RpcOptions any;
    any.from = RpcFrom::AnyPeer;
    any.perSecond = 4;
    net::rpcRegister("vehicle.detach", [](const NetCall& c) {
      if (!authority() || c.from <= 0) return;
      Scene& sc = engine().scene;
      Entity* e = sc.get(c.args.value("vehicle", 0u));
      if (!e || !vehicleOf(*e)) return;
      bool near = false;
      for (auto& [id, pe] : sc.entities())
        if (auto* n = pe->get<NetObject>(); n && n->owner == c.from && pe->get<Script>())
          near |= glm::distance(sc.world(pe.get()).pos, sc.world(e).pos) < 8.0;
      if (!near) return KWARN("vehicle: peer %d asked to take a part off a vehicle it is not next to", c.from);
      vehicleDetach(sc, *e, c.args.value("slot", std::string()), c.args.value("fly", false), vec3(0, 4, -3));
    }, any);
  }
  registerCommand("vehicle.detach", "vehicle.detach <slot> [fly] [entity]: take a part off (fly: thrown, as in a crash)", [](auto& a) {
    Scene& sc = engine().scene;
    if (a.size() < 2) return fail("vehicle.detach <slot> [fly] [entity]");
    bool fly = a.size() > 2 && a[2] == "fly";
    Entity* e = vehicleArg(sc, a, fly ? 3 : 2);
    if (!e) return fail("no vehicle");
    if (!authority() && e->get<NetObject>()) {   // (a network client: the server takes it off)
      net::rpc(0, "vehicle.detach", json{{"vehicle", e->id}, {"slot", a[1]}, {"fly", fly}});
      return json{{"asked", "the server"}};
    }
    u32 id = vehicleDetach(sc, *e, a[1], fly, vec3(0, 4, -3));
    return id ? json{{"loose", id}} : fail("nothing to take off there");
  });
  registerCommand("vehicle.attach", "vehicle.attach <slot> <item> [entity]: fit a part into an empty slot", [](auto& a) {
    Scene& sc = engine().scene;
    if (a.size() < 3) return fail("vehicle.attach <slot> <item> [entity]");
    Entity* e = vehicleArg(sc, a, 3);
    if (!e) return fail("no vehicle");
    if (!vehicleInstall(sc, *e, a[1], a[2])) return fail("slot taken, or the item does not fit it");
    return partJson(*vehicleSlot(*e, a[1]));
  });
  registerCommand("vehicle.slotpos", "vehicle.slotpos <entity> <slot>: where a slot is (world) and which way is out of the car (for tests and tools)", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = vehicleArg(sc, a, 1);
    VehiclePart* p = e && a.size() > 2 ? vehicleSlot(*e, a[2]) : nullptr;
    if (!p || !p->entity) return fail("vehicle.slotpos <entity> <slot>");
    WorldXf vx = sc.world(e), sx = sc.world(p->entity);
    dvec3 up = vx.rot * dvec3(0, 1, 0), out = sx.pos - vx.pos;
    out -= up * glm::dot(out, up);
    if (glm::length(out) < 0.05) out = vx.rot * dvec3(0, 0, -1);
    out = glm::normalize(out);
    return json{{"world", {sx.pos.x, sx.pos.y, sx.pos.z}}, {"out", {out.x, out.y, out.z}}, {"entity", p->entity->id}};
  });
  registerCommand("vehicle.tuning", "vehicle.tuning [entity]: what the parts give the Jolt vehicle now: engine torque, per wheel grip, radius, toe, springs, brakes", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = vehicleArg(sc, a, 1);
    Vehicle* v = e ? vehicleOf(*e) : nullptr;
    if (!v || !v->alive()) return fail("no live vehicle");
    return vehicleTuningInfo(v->body);
  });
  registerCommand("vehicle.refuel", "vehicle.refuel [entity] [litres]: fuel (and coolant, oil, charge) topped up", [](auto& a) {
    Scene& sc = engine().scene;
    Entity* e = vehicleArg(sc, a, 1);
    if (!e) return fail("no vehicle");
    float l = a.size() > 2 ? std::stof(a[2]) : 1e9f;
    json r = json::array();
    for (auto* p : vehicleParts(*e))
      if (p->capacity > 0 && !p->item.empty()) p->level = std::min(p->capacity, p->level + l), r.push_back(partJson(*p));
    return r;
  });
}

}  // namespace kosmos
