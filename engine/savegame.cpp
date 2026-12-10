// savegame.cpp: save games (savegame.h): slots, autosave, quick save/load, thumbnails, the Saves panel, save.* commands.
#include "savegame.h"

#include <glad/gl.h>
#include <imgui.h>
#include <miniz.h>
#include <stb_image.h>
#include <stb_image_write.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <unordered_map>

#include "app.h"
#include "net.h"
#include "physics_components.h"

namespace kosmos {
namespace fs = std::filesystem;

namespace {
constexpr const char* FORMAT = "kosmos.save/1";
constexpr u32 FILE_VERSION = 1;

struct Hook {
  std::string key;
  saves::SaveWriteFn write;
  saves::SaveReadFn read;
  int module = 0;
};
std::vector<Hook>& hooks() {
  static std::vector<Hook> h;
  return h;
}

struct Thumb {   // a full-size screenshot waiting to be shrunk into thumb.png
  std::string full, thumb;
  double since = 0;
};

struct State {
  double playSeconds = 0;
  bool wasPlaying = false;
  double playStartedAt = 0;              // engine time when this playthrough started or was loaded
  double lastAutosave = 0;
  std::atomic<int> writing{0};
  std::unordered_map<u32, vec3> pendingVel;   // loaded velocities, applied once the bodies exist
  double pendingUntil = 0;
  std::vector<Thumb> thumbs;
  std::string toast;                     // "Game saved" on every player's view
  double toastUntil = 0;
};
State& st() {
  static State s;
  return s;
}

// project.json "saves": {"autosaveMinutes": 5, "autosaveSlots": 3, "autosaveInEditor": false, "quickKeys": true}
json savesCfg() {
  json d = {{"autosaveMinutes", 5.0}, {"autosaveSlots", 3}, {"autosaveInEditor", false}, {"quickKeys", true}};
  const json& p = engine().project;
  if (p.is_object() && p.contains("saves") && p["saves"].is_object())
    for (auto& [k, v] : p["saves"].items()) d[k] = v;
  return d;
}
bool writeSavesCfg(const json& c) {
  Engine& en = engine();
  en.project["saves"] = c;
  return saveJson(paths::projectFile("project.json"), en.project);
}

bool validSlot(const std::string& s) {
  if (s.empty() || s.size() > 64 || s[0] == '.' || s[0] == ' ') return false;
  for (char c : s)
    if (!(std::isalnum((unsigned char)c) || c == '-' || c == '_' || c == ' ' || c == '.')) return false;
  return true;
}
std::string savesRoot() { return paths::userFile("saves/" + paths::projectName()); }

std::string localTime(i64 t) {
  std::time_t tt = (std::time_t)t;
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &tt);
#else
  localtime_r(&tt, &tm);
#endif
  char b[32];
  std::strftime(b, sizeof b, "%Y-%m-%d %H:%M", &tm);
  return b;
}

// save.ksav: "KSAV", u32 file version, u32 raw size, deflated msgpack
std::string packSave(const json& j) {
  std::vector<u8> raw = json::to_msgpack(j);
  mz_ulong n = mz_compressBound((mz_ulong)raw.size());
  std::string out(12 + n, '\0');
  u32 ver = FILE_VERSION, size = (u32)raw.size();
  memcpy(out.data(), "KSAV", 4);
  memcpy(out.data() + 4, &ver, 4);
  memcpy(out.data() + 8, &size, 4);
  if (mz_compress2((u8*)out.data() + 12, &n, raw.data(), (mz_ulong)raw.size(), 3) != MZ_OK) return {};
  out.resize(12 + n);
  return out;
}
bool unpackSave(const std::string& data, json& j, std::string& err) {
  if (data.size() < 12 || memcmp(data.data(), "KSAV", 4) != 0) return err = "not a Kosmos save", false;
  u32 ver, size;
  memcpy(&ver, data.data() + 4, 4);
  memcpy(&size, data.data() + 8, 4);
  if (ver > FILE_VERSION) return err = strf("saved by a newer engine (file version %u)", ver), false;
  if (size > (1u << 30)) return err = "damaged (size)", false;
  std::vector<u8> raw(size);
  mz_ulong n = size;
  if (mz_uncompress(raw.data(), &n, (const u8*)data.data() + 12, (mz_ulong)(data.size() - 12)) != MZ_OK || n != size)
    return err = "damaged (deflate)", false;
  j = json::from_msgpack(raw, true, false);
  if (j.is_discarded() || !j.is_object()) return err = "damaged (msgpack)", false;
  return true;
}
bool readSave(const std::string& dir, json& j, std::string& err) {
  for (const char* f : {"/save.ksav", "/save.ksav.bak"}) {   // the backup if the last write never finished
    std::string data;
    if (!readFile(dir + f, data)) continue;
    std::string e;
    if (unpackSave(data, j, e)) {
      if (std::string(f).ends_with(".bak")) KWARN("save %s: using the backup (%s)", dir.c_str(), err.empty() ? "no main file" : err.c_str());
      return true;
    }
    err = e;
  }
  if (err.empty()) err = "no such save";
  return false;
}

// shrink a screenshot to a 320 px wide thumbnail (box filter); runs on a job
void makeThumb(const std::string& full, const std::string& thumb) {
  int w = 0, h = 0, n = 0;
  u8* px = stbi_load(full.c_str(), &w, &h, &n, 3);
  if (!px) return;
  int tw = std::min(320, w), th = std::max(1, (int)((i64)h * tw / std::max(1, w)));
  std::vector<u8> out((size_t)tw * th * 3);
  for (int y = 0; y < th; y++)
    for (int x = 0; x < tw; x++) {
      int x0 = x * w / tw, x1 = std::max(x0 + 1, (x + 1) * w / tw), y0 = y * h / th, y1 = std::max(y0 + 1, (y + 1) * h / th);
      u32 sum[3] = {0, 0, 0}, cnt = 0;
      for (int sy = y0; sy < y1; sy++)
        for (int sx = x0; sx < x1; sx++, cnt++)
          for (int c = 0; c < 3; c++) sum[c] += px[((size_t)sy * w + sx) * 3 + c];
      for (int c = 0; c < 3; c++) out[((size_t)y * tw + x) * 3 + c] = (u8)(sum[c] / std::max(1u, cnt));
    }
  stbi_image_free(px);
  std::string tmp = thumb + ".tmp.png";
  if (stbi_write_png(tmp.c_str(), tw, th, 3, out.data(), tw * 3)) {
    std::error_code ec;
    fs::rename(tmp, thumb, ec);
  }
  std::error_code ec;
  fs::remove(full, ec);
}

SaveSlotInfo infoFrom(const std::string& slot, const json& m, const std::string& dir) {
  SaveSlotInfo i;
  i.slot = slot;
  i.title = m.value("title", slot);
  i.scene = m.value("scene", "");
  i.unixTime = m.value("unixTime", (i64)0);
  i.savedAt = i.unixTime ? localTime(i.unixTime) : "";
  i.playSeconds = m.value("playSeconds", 0.0);
  i.gameVersion = m.value("gameVersion", "");
  i.autosave = m.value("autosave", false);
  std::error_code ec;
  i.bytes = (size_t)fs::file_size(dir + "/save.ksav", ec);
  if (fileExists(dir + "/thumb.png")) i.thumb = dir + "/thumb.png";
  return i;
}

std::string hms(double s) {
  int t = (int)s;
  return t >= 3600 ? strf("%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60) : strf("%d:%02d", t / 60, t % 60);
}

void showToast(const std::string& text) {
  st().toast = text;
  st().toastUntil = engine().time + 2.5;
}

bool inSharedSession() { return net::role() == NetRole::Client || (net::role() == NetRole::Host && net::players().size() > 1); }

// next autosave slot: the first missing one, else the oldest
std::string nextAutosaveSlot(int slots) {
  std::string best;
  i64 oldest = INT64_MAX;
  for (int i = 1; i <= std::max(1, slots); i++) {
    std::string s = strf("autosave-%d", i), dir = saves::slotDir(s);
    json m;
    if (!loadJson(dir + "/meta.json", m)) return s;
    i64 t = m.value("unixTime", (i64)0);
    if (t < oldest) oldest = t, best = s;
  }
  return best;
}

void update(double dt) {
  Engine& en = engine();
  State& S = st();
  bool playing = en.playing();
  if (playing && !S.wasPlaying) {   // a new playthrough (a load sets wasPlaying itself)
    S.playSeconds = 0;
    S.playStartedAt = S.lastAutosave = en.time;
  }
  S.wasPlaying = playing;
  if (playing && !en.paused) S.playSeconds += dt;

  // velocities from a loaded save, once physics made the bodies
  if (!S.pendingVel.empty()) {
    for (auto it = S.pendingVel.begin(); it != S.pendingVel.end();) {
      Entity* e = en.scene.get(it->first);
      BodyId b = NO_BODY;
      if (e) {
        if (auto* rb = e->get<RigidBody>()) b = rb->body;
        if (auto* v = e->get<Vehicle>(); v && b == NO_BODY) b = v->body;
      }
      if (b != NO_BODY && physics().exists(b)) {
        physics().setVelocity(b, it->second);
        it = S.pendingVel.erase(it);
      } else ++it;
    }
    if (en.time > S.pendingUntil) S.pendingVel.clear();
  }

  // thumbnails: the screenshot is written at the end of the frame it was asked for
  for (size_t i = 0; i < S.thumbs.size();) {
    Thumb t = S.thumbs[i];
    if (fileExists(t.full)) {
      jobs().submit([t] { makeThumb(t.full, t.thumb); });
      S.thumbs.erase(S.thumbs.begin() + i);
    } else if (en.time - t.since > 10) S.thumbs.erase(S.thumbs.begin() + i);
    else i++;
  }

  if (!playing) return;
  json cfg = savesCfg();
  // quick save / load (input actions quick_save, quick_load); not in the second play started with F5
  if (cfg.value("quickKeys", true) && en.gameInput && en.time - S.playStartedAt > 1.0) {
    if (actions().pressed("quick_save", en.input)) saves::save("quick", "Quick save");
    else if (actions().pressed("quick_load", en.input) && saves::exists("quick")) saves::load("quick");
  }
  // autosave
  double minutes = cfg.value("autosaveMinutes", 5.0);
  bool allowed = en.mode == Mode::Game || en.server || cfg.value("autosaveInEditor", false);
  if (minutes > 0 && allowed && !en.paused && en.time - S.lastAutosave > minutes * 60.0 && !saves::busy()) {
    S.lastAutosave = en.time;
    saves::save(nextAutosaveSlot(cfg.value("autosaveSlots", 3)), "Autosave");
  }
}

// ---- thumbnails in the panel ------------------------------------------------------------------------------------------
struct PanelTex {
  u32 id = 0;
  i64 mtime = 0;
  ivec2 size{0};
};
std::unordered_map<std::string, PanelTex>& panelTex() {
  static std::unordered_map<std::string, PanelTex> m;
  return m;
}
const PanelTex* thumbTex(const std::string& path) {
  if (path.empty()) return nullptr;
  i64 mt = fileMTime(path);
  PanelTex& t = panelTex()[path];
  if (t.id && t.mtime == mt) return &t;
  int w = 0, h = 0, n = 0;
  u8* px = stbi_load(path.c_str(), &w, &h, &n, 4);
  if (!px) return nullptr;
  if (t.id) glDeleteTextures(1, &t.id);
  glCreateTextures(GL_TEXTURE_2D, 1, &t.id);
  glTextureStorage2D(t.id, 1, GL_RGBA8, w, h);
  glTextureSubImage2D(t.id, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
  glTextureParameteri(t.id, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTextureParameteri(t.id, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  stbi_image_free(px);
  t.mtime = mt;
  t.size = ivec2(w, h);
  return &t;
}

void panel() {
  Engine& en = engine();
  State& S = st();
  static char slot[64] = "slot-1", title[96] = "";
  static std::string confirmDelete;
  if (en.playing()) ImGui::Text("Playing: %s played%s", hms(S.playSeconds).c_str(), saves::busy() ? "  (writing...)" : "");
  else ImGui::TextDisabled("Saves hold a game in progress: press Play first.");
  ImGui::BeginDisabled(!en.playing());
  ImGui::SetNextItemWidth(120);
  ImGui::InputText("##slot", slot, sizeof slot);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-90);
  ImGui::InputTextWithHint("##title", "title (optional)", title, sizeof title);
  ImGui::SameLine();
  if (ImGui::Button("Save", ImVec2(-1, 0))) saves::save(slot, title);
  if (ImGui::Button("Quick save (F5)")) saves::save("quick", "Quick save");
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(!saves::exists("quick"));
  if (ImGui::Button("Quick load (F9)")) saves::load("quick");
  ImGui::EndDisabled();

  if (ImGui::CollapsingHeader("Autosave and keys")) {
    json cfg = savesCfg();
    float minutes = cfg.value("autosaveMinutes", 5.0f);
    int slots = cfg.value("autosaveSlots", 3);
    bool inEditor = cfg.value("autosaveInEditor", false), quick = cfg.value("quickKeys", true);
    bool ch = false;
    ImGui::SetNextItemWidth(160);
    ch |= ImGui::SliderFloat("every (minutes, 0 = off)", &minutes, 0.0f, 60.0f, "%.1f");
    ImGui::SetNextItemWidth(160);
    ch |= ImGui::SliderInt("autosave slots", &slots, 1, 10);
    ch |= ImGui::Checkbox("autosave while playing in the editor", &inEditor);
    ch |= ImGui::Checkbox("quick save/load keys (actions quick_save, quick_load)", &quick);
    if (ch) writeSavesCfg({{"autosaveMinutes", minutes}, {"autosaveSlots", slots}, {"autosaveInEditor", inEditor}, {"quickKeys", quick}});
    ImGui::TextDisabled("Stored in project.json \"saves\". Saves go to %s", savesRoot().c_str());
  }
  ImGui::Separator();
  auto list = saves::list();
  if (list.empty()) ImGui::TextDisabled("No saves for project %s yet.", paths::projectName().c_str());
  for (auto& i : list) {
    ImGui::PushID(i.slot.c_str());
    if (const PanelTex* t = thumbTex(i.thumb)) ImGui::Image((ImTextureID)(intptr_t)t->id, ImVec2(112, 112.0f * t->size.y / std::max(1, t->size.x)));
    else ImGui::Dummy(ImVec2(112, 63));
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::Text("%s", i.title.c_str());
    ImGui::TextDisabled("%s  |  %s  |  %s played  |  %.1f MB", i.slot.c_str(), i.savedAt.c_str(), hms(i.playSeconds).c_str(), i.bytes / 1048576.0);
    if (!i.scene.empty()) ImGui::TextDisabled("scene %s%s", i.scene.c_str(), i.gameVersion.empty() ? "" : (", game " + i.gameVersion).c_str());
    if (ImGui::SmallButton("Load")) saves::load(i.slot);
    ImGui::SameLine();
    if (confirmDelete == i.slot) {
      if (ImGui::SmallButton("Really delete?")) saves::remove(i.slot), confirmDelete.clear();
      ImGui::SameLine();
      if (ImGui::SmallButton("Keep")) confirmDelete.clear();
    } else if (ImGui::SmallButton("Delete")) confirmDelete = i.slot;
    ImGui::EndGroup();
    ImGui::PopID();
  }
}

void hud(LocalPlayer&, ivec4 r) {
  State& S = st();
  if (S.toast.empty() || engine().time > S.toastUntil) return;
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  ImVec2 p(r.x + 24.0f, r.y + 24.0f), ts = ImGui::CalcTextSize(S.toast.c_str());
  dl->AddRectFilled(ImVec2(p.x - 10, p.y - 6), ImVec2(p.x + ts.x + 10, p.y + ts.y + 6), IM_COL32(0, 0, 0, 150), 6);
  dl->AddText(p, IM_COL32(255, 255, 255, 235), S.toast.c_str());
}
}  // namespace

// ---- public API -------------------------------------------------------------------------------------------------------
std::string saves::slotDir(const std::string& slot) { return savesRoot() + "/" + slot; }
double saves::playTime() { return st().playSeconds; }
bool saves::busy() { return st().writing.load() > 0; }
bool saves::exists(const std::string& slot) { return validSlot(slot) && fileExists(slotDir(slot) + "/meta.json"); }

void saves::addHook(const std::string& key, SaveWriteFn write, SaveReadFn read) {
  removeHook(key);
  hooks().push_back({key, std::move(write), std::move(read), currentModule()});
}
void saves::removeHook(const std::string& key) {
  std::erase_if(hooks(), [&](const Hook& h) { return h.key == key; });
}
void saves::dropModuleHooks(int module) {
  std::erase_if(hooks(), [&](const Hook& h) { return h.module == module; });
}

bool saves::save(const std::string& slot, const std::string& titleIn) {
  Engine& en = engine();
  if (!en.playing()) return KWARN("save: nothing is being played (press Play first)"), false;
  if (!validSlot(slot)) return KERR("save: bad slot name '%s' (letters, digits, space, - _ .)", slot.c_str()), false;
  if (net::role() == NetRole::Client) return KWARN("save: only the host saves a network game"), false;
  std::string dir = slotDir(slot);
  i64 now = (i64)std::time(nullptr);
  std::string title = titleIn.empty() ? (slot == "quick" ? "Quick save" : en.scene.name + ", " + localTime(now)) : titleIn;
  json meta = {{"format", FORMAT},
               {"slot", slot},
               {"title", title},
               {"scene", en.scene.name},
               {"scenePath", en.scene.path},
               {"project", paths::projectName()},
               {"unixTime", now},
               {"playSeconds", st().playSeconds},
               {"gameVersion", en.project.is_object() ? en.project.value("version", "") : ""},
               {"engine", "Kosmos 0.1"},
               {"autosave", slot.starts_with("autosave")}};
  json sv;
  sv["format"] = FORMAT;
  sv["meta"] = meta;
  sv["scene"] = en.scene.save();
  // runtime state the scene file doesn't carry
  json vel = json::object();
  for (auto& [id, e] : en.scene.entities()) {
    BodyId b = NO_BODY;
    if (auto* rb = e->get<RigidBody>(); rb && rb->motion == Motion::Dynamic) b = rb->body;
    if (auto* v = e->get<Vehicle>(); v && b == NO_BODY) b = v->body;
    if (b == NO_BODY || !physics().exists(b)) continue;
    vec3 v = physics().velocity(b);
    if (glm::dot(v, v) > 1e-6f) vel[std::to_string(id)] = {v.x, v.y, v.z};
  }
  json pl = json::array();
  for (auto& p : en.players) pl.push_back({{"index", p.index}, {"entity", p.entity}});
  sv["runtime"] = {{"velocities", vel}, {"players", pl}, {"timeScale", en.scene.timeScale}};
  json data = json::object();
  for (auto& h : hooks())
    if (h.write) data[h.key] = h.write();
  sv["data"] = data;

  if (!en.server && !en.players.empty()) {   // a thumbnail from player 1's view, shrunk next frame
    std::string full = dir + "/thumb_full.png";
    std::error_code ec;
    fs::create_directories(dir, ec);
    en.requestScreenshot(full, 0);
    st().thumbs.push_back({full, dir + "/thumb.png", en.time});
  }
  st().writing++;
  jobs().submit([sv = std::move(sv), meta, dir, slot] {
    std::string bytes = packSave(sv);
    bool ok = !bytes.empty() && writeFile(dir + "/save.ksav.tmp", bytes);
    std::error_code ec;
    if (ok) {
      if (fileExists(dir + "/save.ksav")) fs::rename(dir + "/save.ksav", dir + "/save.ksav.bak", ec);
      fs::rename(dir + "/save.ksav.tmp", dir + "/save.ksav", ec);
      ok = !ec && saveJson(dir + "/meta.json", meta);
    }
    if (ok) KLOG("saved game '%s' (%.1f KB)", slot.c_str(), bytes.size() / 1024.0);
    else KERR("save '%s' failed: could not write %s", slot.c_str(), dir.c_str());
    st().writing--;
  });
  showToast(slot.starts_with("autosave") ? "Autosaved" : "Game saved");
  return true;
}

bool saves::load(const std::string& slot) {
  Engine& en = engine();
  if (!validSlot(slot)) return KERR("load: bad slot name '%s'", slot.c_str()), false;
  if (inSharedSession()) return KWARN("load: not while other players are connected"), false;
  if (en.server) return KWARN("load: a dedicated server loads its world at start (--world)"), false;
  json sv;
  std::string err;
  if (!readSave(slotDir(slot), sv, err)) return KERR("load '%s': %s", slot.c_str(), err.c_str()), false;
  if (sv.value("format", "") != FORMAT || !sv.contains("scene")) return KERR("load '%s': unknown format", slot.c_str()), false;
  if (!en.loadPlayState(sv["scene"])) return KERR("load '%s': the scene could not be loaded", slot.c_str()), false;
  const json& rt = sv.contains("runtime") ? sv["runtime"] : json::object();
  en.scene.timeScale = rt.value("timeScale", en.scene.timeScale);
  State& S = st();
  S.pendingVel.clear();
  if (rt.contains("velocities"))
    for (auto& [id, v] : rt["velocities"].items()) S.pendingVel[(u32)std::stoul(id)] = vec3(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
  S.pendingUntil = en.time + 3.0;
  const json& meta = sv.contains("meta") ? sv["meta"] : json::object();
  S.playSeconds = meta.value("playSeconds", 0.0);
  S.wasPlaying = true;
  S.playStartedAt = S.lastAutosave = en.time;
  std::string gv = meta.value("gameVersion", "");
  if (sv.contains("data"))
    for (auto& h : hooks())
      if (h.read && sv["data"].contains(h.key)) h.read(sv["data"][h.key], gv);
  en.input.setRelativeMouse(en.mode == Mode::Game);
  KLOG("loaded game '%s' (%s, %d entities)", slot.c_str(), meta.value("title", slot).c_str(), (int)en.scene.entities().size());
  showToast("Game loaded");
  return true;
}

bool saves::remove(const std::string& slot) {
  if (!validSlot(slot) || !fileExists(slotDir(slot) + "/meta.json")) return false;
  std::error_code ec;
  fs::remove_all(slotDir(slot), ec);
  if (!ec) KLOG("deleted save '%s'", slot.c_str());
  return !ec;
}

std::vector<SaveSlotInfo> saves::list() {
  std::vector<SaveSlotInfo> out;
  for (auto& name : listDir(savesRoot(), true)) {
    std::string slot = fs::path(name).filename().string(), dir = slotDir(slot);
    json m;
    if (validSlot(slot) && loadJson(dir + "/meta.json", m)) out.push_back(infoFrom(slot, m, dir));
  }
  std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.unixTime > b.unixTime; });
  return out;
}

// ---- registration -------------------------------------------------------------------------------------------------------
void registerSaveGames() {
  Engine& en = engine();
  en.addUpdateHook(update);
  if (!en.server) {
    en.addHud(hud);
    editorAddPanel("Saves", panel);
  }
  auto infoJson = [](const SaveSlotInfo& i) {
    return json{{"slot", i.slot}, {"title", i.title}, {"scene", i.scene}, {"savedAt", i.savedAt}, {"playSeconds", i.playSeconds},
                {"bytes", i.bytes}, {"thumb", i.thumb}, {"gameVersion", i.gameVersion}, {"autosave", i.autosave}};
  };
  registerCommand("save.game", "save.game [slot] [title...]: save the game being played (default slot 'slot-1')", [](auto& a) {
    std::string slot = a.size() > 1 ? a[1] : "slot-1", title;
    for (size_t i = 2; i < a.size(); i++) title += (i > 2 ? " " : "") + a[i];
    if (!saves::save(slot, title)) return json{{"error", "not saved (see the log)"}};
    return json{{"saving", slot}, {"dir", saves::slotDir(slot)}};
  });
  registerCommand("save.load", "save.load <slot>: load a save (starts Play if needed; Stop returns to the edited scene)", [](auto& a) {
    if (a.size() < 2) return json{{"error", "save.load <slot>"}};
    if (!saves::load(a[1])) return json{{"error", "not loaded (see the log)"}};
    return json{{"loaded", a[1]}, {"entities", engine().scene.entities().size()}};
  });
  registerCommand("save.list", "save.list: this project's saves, newest first", [infoJson](auto&) {
    json l = json::array();
    for (auto& i : saves::list()) l.push_back(infoJson(i));
    return l;
  });
  registerCommand("save.info", "save.info <slot>: one save's details, plus the sections game code stored in it", [infoJson](auto& a) {
    if (a.size() < 2) return json{{"error", "save.info <slot>"}};
    for (auto& i : saves::list())
      if (i.slot == a[1]) {
        json j = infoJson(i), sv;
        std::string err;
        if (readSave(saves::slotDir(i.slot), sv, err)) {
          j["entities"] = sv["scene"].contains("entities") ? sv["scene"]["entities"].size() : 0;
          json keys = json::array();
          if (sv.contains("data"))
            for (auto& [k, v] : sv["data"].items()) keys.push_back(k);
          j["data"] = keys;
          j["velocities"] = sv.contains("runtime") && sv["runtime"].contains("velocities") ? sv["runtime"]["velocities"].size() : 0;
        } else j["error"] = err;
        return j;
      }
    return json{{"error", "no such save"}};
  });
  registerCommand("save.delete", "save.delete <slot>: delete a save", [](auto& a) {
    if (a.size() < 2) return json{{"error", "save.delete <slot>"}};
    return json{{"deleted", saves::remove(a[1])}};
  });
  registerCommand("save.quick", "save.quick: quick save (the 'quick' slot, also the quick_save action, F5)", [](auto&) {
    return json{{"saved", saves::save("quick", "Quick save")}};
  });
  registerCommand("save.quickload", "save.quickload: load the quick save (also the quick_load action, F9)", [](auto&) {
    return json{{"loaded", saves::load("quick")}};
  });
  registerCommand("save.autosave", "save.autosave [minutes] [slots] [editor 0|1]: autosave settings (project.json), 0 minutes = off", [](auto& a) {
    json c = savesCfg();
    if (a.size() > 1) c["autosaveMinutes"] = std::stod(a[1]);
    if (a.size() > 2) c["autosaveSlots"] = std::stoi(a[2]);
    if (a.size() > 3) c["autosaveInEditor"] = a[3] == "1" || a[3] == "on";
    if (a.size() > 1) writeSavesCfg(c);
    c["playSeconds"] = saves::playTime();
    return c;
  });
}

}  // namespace kosmos
