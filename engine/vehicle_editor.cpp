// vehicle_editor.cpp: the editor's "Vehicle" panel (vehicle_damage.h): set up damage, crumple zones and part slots on the
// selected vehicle (or the one driven / nearest), see its slots and zones in the viewport, the deformation heat map,
// crash tests (30 / 60 / 90 km/h into a wall or a pole), repair, the node-beam shell and what it costs.
#include <imgui.h>

#include "net.h"
#include "vehicle_internal.h"

namespace kosmos {

namespace {
bool g_showSlots = true, g_showZones = false;
u32 g_guided = 0;          // the vehicle the panel shows (guides are drawn before the frame renders: an update hook)
u64 g_guidedFrame = 0;

Entity* panelVehicle() {
  Scene& sc = engine().scene;
  Entity* e = sc.get(editorSelection());
  for (int i = 0; e && i < 3 && !e->get<Vehicle>(); i++) e = sc.get(e->parent);   // a slot selected: its vehicle
  if (e && e->get<Vehicle>()) return e;
  return vehicleArg(sc, {}, 0);
}

void drawGuides(Scene& sc, Entity& e, VehicleDamage* d) {
  WorldXf vx = sc.world(&e);
  if (g_showSlots)
    for (VehiclePart* p : vehicleParts(e)) {
      if (!p->entity) continue;
      WorldXf sx = sc.world(p->entity);
      float c = std::clamp(p->condition / 100.0f, 0.0f, 1.0f);
      vec4 col = p->item.empty() ? vec4(0.5f, 0.5f, 0.5f, 0.8f) : vec4(1 - c, 0.3f + 0.7f * c, 0.2f, 0.9f);
      renderer().box(sx.pos, sx.rot, glm::max(p->size, vec3(0.01f)), col);
    }
  if (g_showZones && d && d->rt) {
    vec3 h = d->rt->half;
    static const vec4 cols[] = {{1, 0.4f, 0.2f, 0.7f}, {0.3f, 0.8f, 1, 0.7f}, {1, 1, 0.3f, 0.7f}, {0.6f, 1, 0.4f, 0.7f}, {1, 0.4f, 1, 0.7f}};
    int k = 0;
    for (auto& z : d->zones) {
      vec3 mn = glm::clamp(z.min, vec3(-1.3f, -1.3f, -1.3f), vec3(1.3f, 3.0f, 1.3f)) * h, mx = glm::clamp(z.max, vec3(-1.3f, -1.3f, -1.3f), vec3(1.3f, 3.0f, 1.3f)) * h;
      renderer().box(vx.toWorld(dvec3((mn + mx) * 0.5f)), vx.rot, (mx - mn) * 0.5f, cols[k++ % 5]);
    }
  }
}
}  // namespace

void vehiclePanel() {
  Engine& en = engine();
  Scene& sc = en.scene;
  Entity* e = panelVehicle();
  if (!e) {
    ImGui::TextWrapped("Select a vehicle (an entity with a Vehicle component), or spawn one: vehicle.spawn car.");
    return;
  }
  ImGui::Text("%s (%u)", e->name.c_str(), e->id);
  VehicleDamage* d = damageOf(*e);
  if (!d) {
    if (ImGui::Button("Add damage and parts")) {
      sc.add<VehicleDamage>(e);
      vehicleSetupParts(sc, *e);
    }
    return;
  }
  ImGui::Checkbox("slots", &g_showSlots);
  ImGui::SameLine();
  ImGui::Checkbox("crumple zones", &g_showZones);
  ImGui::SameLine();
  ImGui::Checkbox("heat map", &d->heatmap);
  static bool hooked = false;
  if (!hooked) {
    hooked = true;
    engine().addUpdateHook([](double) {
      Entity* v = engine().scene.get(g_guided);
      if (v && engine().frame <= g_guidedFrame + 2) drawGuides(engine().scene, *v, damageOf(*v));
    });
  }
  g_guided = e->id, g_guidedFrame = en.frame;
  // ---- damage
  if (ImGui::CollapsingHeader("Damage", ImGuiTreeNodeFlags_DefaultOpen)) {
    int mode = (int)d->mode;
    if (ImGui::Combo("fidelity", &mode, "Mesh deformation (cheap)\0Node-beam soft body (player car)\0")) {
      d->mode = (DamageMode)mode;
      if (d->rt) nodeBeamRemove(*d->rt);
    }
    ImGui::SliderFloat("crush stiffness (MN/m)", &d->stiffness, 0.5f, 40, "%.1f");
    ImGui::SliderFloat("dent scale", &d->deformScale, 0, 3);
    ImGui::SliderFloat("spread (m)", &d->spread, 0.05f, 1.2f);
    ImGui::SliderFloat("wrinkle", &d->wrinkle, 0, 1);
    ImGui::Checkbox("collision follows dents", &d->updateCollision);
    ImGui::SameLine();
    ImGui::Checkbox("parts take damage", &d->partsDamage);
    ImGui::Checkbox("fluids, heat and wear", &d->simulate);
    ImGui::SameLine();
    ImGui::Checkbox("headlights", &d->lights);
    if (d->mode == DamageMode::NodeBeam) {
      ImGui::SliderInt("lattice across", &d->beamRes, 2, 8);
      ImGui::SliderFloat("beam yield strain", &d->beamYield, 0.002f, 0.2f, "%.3f");
      ImGui::SliderFloat("beam break strain", &d->beamBreak, 0.05f, 1.0f, "%.2f");
      ImGui::SliderFloat("shell mass (kg)", &d->shellMass, 20, 1500, "%.0f");
      ImGui::SliderFloat("core coupling", &d->coupling, 0.05f, 1.0f);
      json nb = nodeBeamInfo(*e, *d);
      if (nb.value("shell", false))
        ImGui::Text("%d nodes, %d beams (%d bent, %d broken)  %.3f ms/step on one thread", nb.value("nodes", 0), nb.value("beams", 0), nb.value("yielded", 0),
                    nb.value("broken", 0), nb.value("msPerStepOneThread", 0.0));
      else ImGui::TextDisabled("the shell is made in play");
    }
    ImGui::Text("deepest dent %.0f mm   %d impacts   %.0f kJ absorbed", d->maxDent * 1000, d->impacts, d->energy / 1000);
    if (d->rt && !d->rt->lastImpact.is_null()) {
      const json& li = d->rt->lastImpact;
      ImGui::TextWrapped("last: %.0f km/h, %.0f N s -> %.0f mm in the %s zone, %d parts hit", li.value("kmh", 0.0), li.value("impulse", 0.0),
                         li.value("dent", 0.0) * 1000, li.value("zone", std::string("-")).c_str(), (int)li.value("parts", json::array()).size());
    }
    if (ImGui::Button("Repair all")) runCommand("vehicle.repair " + std::to_string(e->id) + " all");
    ImGui::SameLine();
    if (ImGui::Button("Hammer out 50%")) vehicleHammer(*e, vec3(0), -1, 0.5f);
  }
  // ---- crash tests
  if (ImGui::CollapsingHeader("Crash test", ImGuiTreeNodeFlags_DefaultOpen)) {
    if (!sc.playing) ImGui::TextDisabled("Play (F5) first: a wall is put 8 m ahead and the car driven into it.");
    else {
      for (int kmh : {30, 60, 90}) {
        if (ImGui::Button(strf("%d km/h wall", kmh).c_str())) runCommand(strf("vehicle.crash %d wall %u", kmh, e->id));
        ImGui::SameLine();
      }
      if (ImGui::Button("50 km/h pole")) runCommand(strf("vehicle.crash 50 pole %u", e->id));
    }
  }
  // ---- crumple zones
  if (ImGui::CollapsingHeader("Crumple zones")) {
    ImGui::TextWrapped("Boxes in the body's normalised space (-1..1 of the chassis half size; the cabin is above y = 1). The first that holds a point "
                       "is its zone: stiffness multiplies the crush stiffness, limit is the deepest a dent may go there.");
    int kill = -1;
    for (size_t i = 0; i < d->zones.size(); i++) {
      CrumpleZone& z = d->zones[i];
      ImGui::PushID((int)i);
      char buf[64];
      snprintf(buf, sizeof buf, "%s", z.name.c_str());
      ImGui::SetNextItemWidth(90);
      if (ImGui::InputText("##n", buf, sizeof buf)) z.name = buf;
      ImGui::SameLine();
      ImGui::SetNextItemWidth(70);
      ImGui::DragFloat("stiff", &z.stiffness, 0.02f, 0.1f, 10);
      ImGui::SameLine();
      ImGui::SetNextItemWidth(70);
      ImGui::DragFloat("limit m", &z.limit, 0.005f, 0.0f, 1.5f);
      ImGui::SameLine();
      if (ImGui::SmallButton("x")) kill = (int)i;
      ImGui::DragFloat3("min", &z.min.x, 0.01f, -9, 9);
      ImGui::DragFloat3("max", &z.max.x, 0.01f, -9, 9);
      ImGui::PopID();
    }
    if (kill >= 0) d->zones.erase(d->zones.begin() + kill);
    if (ImGui::Button("Add zone")) d->zones.push_back(CrumpleZone{"zone", vec3(-1), vec3(1), 1, 0.3f});
    ImGui::SameLine();
    if (ImGui::Button("Apply to body") && d->rt) d->rt->builtFrom.clear();   // (zones are read per vertex when the body is built)
  }
  // ---- parts
  if (ImGui::CollapsingHeader("Parts and slots", ImGuiTreeNodeFlags_DefaultOpen)) {
    if (ImGui::BeginTable("parts", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("slot");
      ImGui::TableSetupColumn("part");
      ImGui::TableSetupColumn("condition");
      ImGui::TableSetupColumn("fluid");
      ImGui::TableSetupColumn("");
      ImGui::TableHeadersRow();
      for (VehiclePart* p : vehicleParts(*e)) {
        ImGui::PushID(p->slot.c_str());
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (ImGui::Selectable(p->slot.c_str(), editorSelection() == p->entity->id)) editorSelection() = p->entity->id;
        ImGui::TableNextColumn();
        // the item: any part item of this kind
        std::string want = std::string("part:") + partKindName(p->kind);
        std::transform(want.begin(), want.end(), want.begin(), ::tolower);
        if (p->kind == PartKind::Body) ImGui::TextDisabled("shell");
        else if (ImGui::BeginCombo("##item", p->item.empty() ? "(empty)" : items::name(p->item).c_str())) {
          if (ImGui::Selectable("(empty)", p->item.empty()) && !p->item.empty()) vehicleDetach(sc, *e, p->slot, false);
          for (const ItemDef& it : items::all())
            if (it.hasTag(want) && ImGui::Selectable(it.name.c_str(), it.id == p->item)) {
              if (!p->item.empty()) vehicleDetach(sc, *e, p->slot, false);
              vehicleInstall(sc, *e, p->slot, it.id);
            }
          ImGui::EndCombo();
        }
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(-1);
        ImGui::SliderFloat("##c", &p->condition, 0, 100, "%.0f%%");
        ImGui::TableNextColumn();
        if (p->capacity > 0) {
          ImGui::SetNextItemWidth(-1);
          ImGui::SliderFloat("##l", &p->level, 0, p->capacity, p->kind == PartKind::Battery ? "%.0f Ah" : "%.1f L");
        } else if (p->kind == PartKind::Engine) ImGui::Text("%.0f C", p->temperature);
        ImGui::TableNextColumn();
        if (!p->item.empty() && p->kind != PartKind::Body && ImGui::SmallButton("off")) vehicleDetach(sc, *e, p->slot, sc.playing);
        ImGui::SameLine();
        if (p->condition < 100 && ImGui::SmallButton("fix")) p->condition = 100, p->bend = 0;
        ImGui::PopID();
      }
      ImGui::EndTable();
    }
    if (ImGui::Button("Add the default slots")) vehicleSetupParts(sc, *e);
    ImGui::SameLine();
    static char slotName[32] = "roof_rack";
    static int kind = (int)PartKind::Other;
    ImGui::SetNextItemWidth(90);
    ImGui::InputText("##sn", slotName, sizeof slotName);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    ImGui::Combo("##sk", &kind, "Body\0Engine\0Gearbox\0Radiator\0Battery\0FuelTank\0Wheel\0Suspension\0Door\0Hood\0Trunk\0Bumper\0Light\0Window\0Seat\0Other\0");
    ImGui::SameLine();
    if (ImGui::Button("Add slot") && !vehicleSlot(*e, slotName)) {
      Entity* c = sc.create(slotName, e->id);
      VehiclePart* p = sc.add<VehiclePart>(c);
      p->slot = slotName, p->kind = (PartKind)kind;
      Interactable* it = sc.add<Interactable>(c);
      it->range = 2.2f, it->hold = 1;
      sc.add<NetObject>(c)->transform = false;
      editorSelection() = c->id;
    }
  }
}

}  // namespace kosmos
