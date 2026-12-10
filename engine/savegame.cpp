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
#include "worldstore.h"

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

// A thumbnail without a hitch: the GPU shrinks player 1's last frame to 320 px wide, the pixels come back through a
// pixel buffer (no wait on the GPU), and the PNG is written on a job.
struct Thumb {
  std::string path;             // thumb.png
  int stage = 0;                // 0 asked, 1 read back in flight
  u32 tex = 0, pbo = 0;
  GLsync fence = nullptr;
  ivec2 size{0};
  int frames = 0;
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

void thumbStart(Thumb& t) {
  Engine& en = engine();
  const ViewTarget* vt = (en.playing() && !en.players.empty() && en.players[0].view.outTex) ? &en.players[0].view : &en.editorView;
  if (!vt->outTex || vt->size.x <= 0 || vt->size.y <= 0) return void(t.stage = -1);
  t.size = ivec2(std::min(320, vt->size.x), 0);
  t.size.y = std::max(1, vt->size.y * t.size.x / vt->size.x);
  glCreateTextures(GL_TEXTURE_2D, 1, &t.tex);
  glTextureStorage2D(t.tex, 1, GL_RGBA8, t.size.x, t.size.y);
  u32 fb[2];
  glCreateFramebuffers(2, fb);
  glNamedFramebufferTexture(fb[0], GL_COLOR_ATTACHMENT0, vt->outTex, 0);
  glNamedFramebufferTexture(fb[1], GL_COLOR_ATTACHMENT0, t.tex, 0);
  glBlitNamedFramebuffer(fb[0], fb[1], 0, 0, vt->size.x, vt->size.y, 0, 0, t.size.x, t.size.y, GL_COLOR_BUFFER_BIT, GL_LINEAR);
  glDeleteFramebuffers(2, fb);
  size_t bytes = (size_t)t.size.x * t.size.y * 4;
  glCreateBuffers(1, &t.pbo);
  glNamedBufferStorage(t.pbo, (GLsizeiptr)bytes, nullptr, GL_MAP_READ_BIT);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, t.pbo);
  glGetTextureImage(t.tex, 0, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)bytes, nullptr);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  t.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  t.stage = 1;
}

// true when finished (written, or given up)
bool thumbPoll(Thumb& t) {
  if (t.stage == 0) thumbStart(t);
  if (t.stage < 0) return true;
  GLenum r = glClientWaitSync(t.fence, 0, 0);
  if (r != GL_ALREADY_SIGNALED && r != GL_CONDITION_SATISFIED && ++t.frames < 120) return false;
  bool ok = r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED;
  std::vector<u8> px;
  if (ok) {
    size_t bytes = (size_t)t.size.x * t.size.y * 4;
    if (const void* p = glMapNamedBufferRange(t.pbo, 0, (GLsizeiptr)bytes, GL_MAP_READ_BIT)) {
      px.assign((const u8*)p, (const u8*)p + bytes);
      glUnmapNamedBuffer(t.pbo);
    }
  }
  glDeleteSync(t.fence);
  glDeleteBuffers(1, &t.pbo);
  glDeleteTextures(1, &t.tex);
  if (!px.empty())
    jobs().submit([px = std::move(px), sz = t.size, path = t.path]() mutable {
      std::vector<u8> rgb((size_t)sz.x * sz.y * 3);   // GL rows go bottom-up; PNG top-down
      for (int y = 0; y < sz.y; y++)
        for (int x = 0; x < sz.x; x++)
          for (int c = 0; c < 3; c++) rgb[((size_t)y * sz.x + x) * 3 + c] = px[((size_t)(sz.y - 1 - y) * sz.x + x) * 4 + c];
      std::string tmp = path + ".tmp.png";
      if (stbi_write_png(tmp.c_str(), sz.x, sz.y, 3, rgb.data(), sz.x * 3)) {
        std::error_code ec;
        fs::rename(tmp, path, ec);
      }
    });
  return true;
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
  if (ec && fs::exists(dir + "/world", ec))   // a world snapshot: its files (shared with the world by hard links)
    for (auto it = fs::recursive_directory_iterator(dir + "/world", ec); it != fs::recursive_directory_iterator(); it.increment(ec))
      if (!ec && it->is_regular_file()) i.bytes += (size_t)it->file_size(ec);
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

  // thumbnails (no stall: see Thumb)
  if (!en.server)
    std::erase_if(S.thumbs, [](Thumb& t) { return thumbPoll(t); });

  if (!playing) return;
  json cfg = savesCfg();
  // a dedicated server started with --world is a world store: it saves itself continuously (worldstore.cpp)
  if (en.server) return;
  // quick save / load (input actions quick_save, quick_load); not in the second play started with F5
  if (cfg.value("quickKeys", true) && en.gameInput && en.time - S.playStartedAt > 1.0) {
    if (actions().pressed("quick_save", en.input)) saves::save("quick", "Quick save");
    else if (actions().pressed("quick_load", en.input) && saves::exists("quick")) saves::load("quick");
  }
  // autosave (a world store saves itself; its slots are snapshots made on request)
  double minutes = cfg.value("autosaveMinutes", 5.0);
  bool allowed = (en.mode == Mode::Game || en.server || cfg.value("autosaveInEditor", false)) && !world::isOpen();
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

std::string backupsDir() { return paths::userFile("backups/" + paths::projectName()); }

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
  if (ImGui::CollapsingHeader("Backups (.zip)")) {
    ImGui::TextDisabled("In %s. Put a backup there to bring it in.", backupsDir().c_str());
    auto zips = saves::backups();
    if (zips.empty()) ImGui::TextDisabled("No backups yet.");
    for (auto& z : zips) {
      ImGui::PushID(z.c_str());
      if (ImGui::SmallButton("Import")) {
        std::string slot, err;
        if (!saves::importBackup(z, slot, err)) KERR("import: %s", err.c_str());
      }
      ImGui::SameLine();
      ImGui::TextUnformatted(fs::path(z).filename().string().c_str());
      ImGui::PopID();
    }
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
    ImGui::SameLine();
    if (ImGui::SmallButton("Back up")) {
      std::string out, err;
      if (!saves::backup(i.slot, out, err)) KERR("backup: %s", err.c_str());
    }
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

json saves::captureRuntime() {
  Engine& en = engine();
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
  return {{"velocities", vel}, {"players", pl}, {"timeScale", en.scene.timeScale}};
}
void saves::restoreRuntime(const json& rt, double playSeconds) {
  Engine& en = engine();
  en.scene.timeScale = rt.value("timeScale", en.scene.timeScale);
  State& S = st();
  S.pendingVel.clear();
  if (rt.contains("velocities") && rt["velocities"].is_object())
    for (auto& [id, v] : rt["velocities"].items()) S.pendingVel[(u32)std::stoul(id)] = vec3(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
  S.pendingUntil = en.time + 3.0;
  S.playSeconds = playSeconds;
  S.wasPlaying = true;
  S.playStartedAt = S.lastAutosave = en.time;
}
json saves::captureHooks() {
  json data = json::object();
  for (auto& h : hooks())
    if (h.write) data[h.key] = h.write();
  return data;
}
void saves::restoreHooks(const json& data, const std::string& gv) {
  for (auto& h : hooks())
    if (h.read && data.contains(h.key)) h.read(data[h.key], gv);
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
  if (!en.server) {   // a thumbnail of player 1's view (taken in the next update, see Thumb)
    std::error_code ec;
    fs::create_directories(dir, ec);
    Thumb t;
    t.path = dir + "/thumb.png";
    st().thumbs.push_back(t);
  }
  if (world::isOpen()) {   // a world store: the slot is a snapshot of it, made once this save is on disk
    meta["world"] = world::dir();
    st().writing++;
    std::error_code ec;
    fs::remove(dir + "/save.ksav", ec);
    world::save(false, [dir, meta, slot](bool ok) {
      if (!ok) {
        KERR("save '%s' failed: the world could not be written", slot.c_str());
        st().writing--;
        return;
      }
      world::snapshot(dir + "/world", [dir, meta, slot](bool ok2) {
        if (ok2 && saveJson(dir + "/meta.json", meta)) KLOG("saved game '%s' (a snapshot of the world)", slot.c_str());
        else KERR("save '%s' failed: could not snapshot the world into %s", slot.c_str(), dir.c_str());
        st().writing--;
      });
    });
    showToast(slot.starts_with("autosave") ? "Autosaved" : "Game saved");
    return true;
  }
  json sv;
  sv["format"] = FORMAT;
  sv["meta"] = meta;
  sv["scene"] = en.scene.save();
  // runtime state the scene file doesn't carry
  sv["runtime"] = captureRuntime();
  sv["data"] = captureHooks();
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
  if (net::role() == NetRole::Client) return KWARN("load: only the host loads a network game"), false;
  if (en.server) return KWARN("load: a dedicated server loads its world at start (--world)"), false;
  bool session = net::role() == NetRole::Host;   // (the clients get the loaded world: net::afterWorldReplace)
  if (session) net::beforeWorldReplace();
  struct After {
    bool on;
    ~After() { if (on) net::afterWorldReplace(); }
  } after{session};
  if (fileExists(slotDir(slot) + "/world/world.json")) {   // a world snapshot: it becomes the world again
    json meta;
    loadJson(slotDir(slot) + "/meta.json", meta);
    std::string live = world::isOpen() ? world::dir() : meta.value("world", std::string());
    if (live.empty()) return KERR("load '%s': no world to put it back into", slot.c_str()), false;
    if (!world::isOpen() && !world::open(live)) return KERR("load '%s': cannot open the world %s", slot.c_str(), live.c_str()), false;
    if (!world::restore(slotDir(slot) + "/world", en.scene)) return KERR("load '%s': the world could not be restored", slot.c_str()), false;
    en.input.setRelativeMouse(en.mode == Mode::Game);
    KLOG("loaded game '%s' (%s, %d entities)", slot.c_str(), meta.value("title", slot).c_str(), (int)en.scene.entities().size());
    showToast("Game loaded");
    return true;
  }
  json sv;
  std::string err;
  if (!readSave(slotDir(slot), sv, err)) return KERR("load '%s': %s", slot.c_str(), err.c_str()), false;
  if (sv.value("format", "") != FORMAT || !sv.contains("scene")) return KERR("load '%s': unknown format", slot.c_str()), false;
  if (!en.loadPlayState(sv["scene"])) return KERR("load '%s': the scene could not be loaded", slot.c_str()), false;
  const json& meta = sv.contains("meta") ? sv["meta"] : json::object();
  restoreRuntime(sv.contains("runtime") ? sv["runtime"] : json::object(), meta.value("playSeconds", 0.0));
  std::string gv = meta.value("gameVersion", "");
  if (sv.contains("data")) restoreHooks(sv["data"], gv);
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

bool saves::rename(const std::string& slot, const std::string& title) {
  json m;
  std::string f = slotDir(slot) + "/meta.json";
  if (!validSlot(slot) || title.empty() || !loadJson(f, m)) return false;
  m["title"] = title;
  return saveJson(f, m);
}

// ---- backups --------------------------------------------------------------------------------------------------------------
// Ported from DokuQuest src/ui/worlds.cpp (backupWorldFolder, importWorldZip; the owner's own code)
static std::string backupsRoot() { return backupsDir(); }

bool saves::backup(const std::string& slot, std::string& out, std::string& err) {
  std::string dir = slotDir(slot);
  if (!exists(slot)) return err = "no such save", false;
  if (busy()) return err = "a save is being written; try again in a moment", false;
  std::error_code ec;
  fs::create_directories(backupsRoot(), ec);
  char buf[32];
  std::time_t t = std::time(nullptr);
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  std::strftime(buf, sizeof buf, "%Y-%m-%d_%H.%M.%S", &tm);
  out = backupsRoot() + "/" + slot + "-" + buf + ".zip";
  mz_zip_archive z{};
  if (!mz_zip_writer_init_file(&z, out.c_str(), 0)) return err = "can't write " + out, false;
  bool ok = true;
  for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (!it->is_regular_file() || it->path().extension() == ".tmp" || it->path().filename() == "save.ksav.bak") continue;
    std::string rel = fs::relative(it->path(), dir, ec).generic_string();
    if (!mz_zip_writer_add_file(&z, rel.c_str(), it->path().string().c_str(), nullptr, 0, MZ_DEFAULT_COMPRESSION)) {
      ok = false;
      err = "couldn't add " + rel;
      break;
    }
  }
  if (ok && !mz_zip_writer_finalize_archive(&z)) ok = false, err = "couldn't finish the file";
  mz_zip_writer_end(&z);
  if (!ok) fs::remove(out, ec);
  else KLOG("backed up save '%s' to %s", slot.c_str(), out.c_str());
  return ok;
}

bool saves::importBackup(const std::string& zip, std::string& slotOut, std::string& err) {
  mz_zip_archive z{};
  if (!mz_zip_reader_init_file(&z, zip.c_str(), 0)) return err = "that file isn't a save backup", false;
  int n = (int)mz_zip_reader_get_num_files(&z), metaIdx = -1;
  for (int i = 0; i < n; i++) {
    char fn[512];
    mz_zip_reader_get_filename(&z, i, fn, sizeof fn);
    if (std::string(fn) == "meta.json") metaIdx = i;
  }
  if (metaIdx < 0) return mz_zip_reader_end(&z), err = "that file isn't a save backup (no meta.json)", false;
  size_t sz = 0;
  void* p = mz_zip_reader_extract_to_heap(&z, metaIdx, &sz, 0);
  json m = json::parse(std::string((const char*)p, sz), nullptr, false);
  mz_free(p);
  std::string base = m.is_object() ? m.value("slot", std::string("imported")) : "imported";
  if (!validSlot(base)) base = "imported";
  std::string slot = base;
  for (int k = 2; fileExists(slotDir(slot) + "/meta.json"); k++) slot = base + "-" + std::to_string(k);
  bool ok = true;
  for (int i = 0; i < n && ok; i++) {
    char fn[512];
    mz_zip_reader_get_filename(&z, i, fn, sizeof fn);
    if (mz_zip_reader_is_file_a_directory(&z, i)) continue;
    std::string rel = fn;
    if (rel.find("..") != std::string::npos || (!rel.empty() && (rel[0] == '/' || rel[0] == '\\' || isAbsPath(rel)))) continue;   // stay inside the slot (C:\... too)
    fs::path dst = fs::path(slotDir(slot)) / fs::path(rel);
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    if (!mz_zip_reader_extract_to_file(&z, i, dst.string().c_str(), 0)) ok = false, err = "couldn't unpack " + rel;
  }
  mz_zip_reader_end(&z);
  if (ok && m.is_object()) {
    m["slot"] = slot;
    saveJson(slotDir(slot) + "/meta.json", m);
    KLOG("imported backup %s as save '%s'", zip.c_str(), slot.c_str());
  }
  slotOut = slot;
  return ok;
}

std::vector<std::string> saves::backups() {
  std::vector<std::pair<i64, std::string>> v;
  for (auto& f : listDir(backupsRoot()))
    if (fs::path(f).extension() == ".zip") {
      std::string full = fs::path(f).is_absolute() ? f : backupsRoot() + "/" + f;
      v.push_back({fileMTime(full), full});
    }
  std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first > b.first; });
  std::vector<std::string> out;
  for (auto& [t, f] : v) out.push_back(f);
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
  registerCommand("save.rename", "save.rename <slot> <title...>: change the title players see", [](auto& a) {
    if (a.size() < 3) return json{{"error", "save.rename <slot> <title...>"}};
    std::string t;
    for (size_t i = 2; i < a.size(); i++) t += (i > 2 ? " " : "") + a[i];
    return json{{"renamed", saves::rename(a[1], t)}};
  });
  registerCommand("save.backup", "save.backup <slot>: the save as a .zip in user()/backups/<project>/", [](auto& a) {
    if (a.size() < 2) return json{{"error", "save.backup <slot>"}};
    std::string out, err;
    if (!saves::backup(a[1], out, err)) return json{{"error", err}};
    return json{{"zip", out}};
  });
  registerCommand("save.import", "save.import <zip|list>: bring a backup back as a new save slot ('list' shows backups)", [](auto& a) {
    if (a.size() < 2 || a[1] == "list") return json(saves::backups());
    std::string slot, err;
    if (!saves::importBackup(a[1], slot, err)) return json{{"error", err}};
    return json{{"slot", slot}};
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
