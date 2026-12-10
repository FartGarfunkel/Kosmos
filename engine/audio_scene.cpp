// audio_scene.cpp: the audio side of the scene and the tools: components (AudioSource, AudioListener, AmbienceBed,
// MusicZone; ReverbZone is audio_env.cpp's, AdaptiveMusic audio_game.cpp's), the audio.* console commands, the editor's
// "Audio" panel, and registerAudioComponents() (Engine::init).
#include <imgui.h>

#include <algorithm>
#include <unordered_set>

#include "app.h"
#include "audio_internal.h"

namespace kosmos {

namespace {
std::unordered_set<AudioSource*> g_sources;   // every AudioSource alive (Scene::update skips disabled entities)
struct ZoneVote { std::string mood; u64 seed = 0; float fade = 3.5f; int priority = -1000000; bool any = false; u8 sync = 0; };
ZoneVote g_zone;               // this frame's music zones
std::string g_zoneMusic;       // what the zones started (so they stop it when the listener leaves them all)
bool sceneLive() { return engine().scene.playing || audio::previewInEditor(); }

double listenerDistance(const Entity* e) {
  dvec3 lp;
  dquat lr;
  audio::listener(lp, lr);
  return glm::length(engine().scene.world(e).pos - lp);
}
}  // namespace

// ---- AudioSource ------------------------------------------------------------------------------------------------------
PlayParams AudioSource::params() const {
  PlayParams p;
  p.volume = volume;
  p.pitch = pitch;
  p.loop = loop;
  p.spatial = spatial;
  p.entity = entity ? entity->id : 0;
  if (entity) p.pos = engine().scene.world(entity).pos;
  p.minDistance = minDistance;
  p.maxDistance = maxDistance;
  p.rolloff = rolloff;
  p.doppler = doppler;
  p.reverb = reverb;
  p.bus = (AudioBus)std::min<u8>(bus, (u8)AudioBus::Count - 1);
  p.stream = stream;
  p.pitchRandom = pitchRandom, p.volumeRandom = volumeRandom;   // (parity1)
  return p;
}
void AudioSource::play() {
  if (handle) audio::stop(handle, 0.05f);
  handle = audio::play(clip, params());
  played = true;
}
void AudioSource::stop(float fade) {
  if (handle) audio::stop(handle, fade);
  handle = 0;
}
bool AudioSource::isPlaying() const { return handle && audio::isPlaying(handle); }
void AudioSource::onAdd(Scene&) { g_sources.insert(this); }
void AudioSource::onRemove(Scene&) {
  stop(0.05f);
  g_sources.erase(this);
}
void AudioSource::onEdited(Scene&, const Field& f) {
  if (!handle) return;
  if (f.name == "volume") audio::setVolume(handle, volume);
  else if (f.name == "pitch") audio::setPitch(handle, pitch);
  else { stop(0.05f); played = false; }   // anything else: start again with the new settings
}
void AudioSource::update(Scene& sc, double) {
  g_sources.insert(this);
  if (handle && !audio::isPlaying(handle)) { handle = 0; previewing = false; }
  const bool on = sc.playing || audio::previewInEditor() || previewing;
  if (!on) {
    if (handle) stop(0.1f);
    played = false;
    return;
  }
  if (autoplay && !handle && !played && !previewing) play();
}

// ---- AudioListener, AmbienceBed, MusicZone ----------------------------------------------------------------------------
void AudioListener::update(Scene& sc, double) {
  if (!active || !sceneLive() || !entity) return;
  WorldXf x = sc.world(entity);
  audio::setListener(x.pos, x.rot);
}
void AmbienceBed::update(Scene&, double) {
  if (!sceneLive() || !entity) return;
  const auto& names = snd::bedPresetNames();
  float w = volume;
  if (radius > 0) {
    double d = listenerDistance(entity);
    w *= (float)std::clamp(1.0 - (d - radius) / std::max(0.1f, falloff), 0.0, 1.0);
  }
  audio::bedAdd(names[std::min<size_t>(preset, names.size() - 1)], w);
}
void MusicZone::update(Scene&, double) {
  if (!engine().scene.playing || !entity) return;
  if (radius > 0 && listenerDistance(entity) > radius) return;
  if (priority > g_zone.priority || !g_zone.any) g_zone = {mood, seed, fade, priority, true, sync};
}
std::string aud::zoneMood() { return g_zoneMusic; }

static void sceneAudio(double dt) {
  // sources on disabled entities (not updated by the scene) stop; a source's entity gone stops it (onRemove)
  for (AudioSource* s : g_sources)
    if (s->handle && s->entity && !s->entity->enabled) s->stop(0.1f), s->played = false;
  // the zones' music: the winning zone's mood; none left -> what they started stops
  if (g_zone.any) {   // (on a change of zone only: music asked for by hand inside a zone stays until the next)
    if (g_zone.mood != g_zoneMusic) {
      if (audio::musicNow() != g_zone.mood) audio::music(g_zone.mood, (u32)g_zone.seed, g_zone.fade, (MusicSync)std::min<u8>(g_zone.sync, 3));
      g_zoneMusic = g_zone.mood;
    }
  } else if (!g_zoneMusic.empty()) {
    if (audio::musicNow() == g_zoneMusic) audio::music("", 0, 2.5f);
    g_zoneMusic.clear();
  }
  g_zone = ZoneVote();
  audio::update(dt);
}

// ---- console commands -------------------------------------------------------------------------------------------------
static json listOf(const std::vector<std::string>& v, const std::string& filter) {
  json a = json::array();
  for (auto& s : v) if (filter.empty() || s.find(filter) != std::string::npos) a.push_back(s);
  return a;
}
static bool parseFloat(const std::string& s, float& out) {
  char* e = nullptr;
  out = std::strtof(s.c_str(), &e);
  return e && *e == 0 && e != s.c_str();
}

static void registerAudioCommands() {
  registerCommand("audio.play", "audio.play <clip|synth:name> [x y z] [bus=sfx] [vol=1] [pitch=1] [loop]: play a sound (x y z: metres from the listener, x right y up z back)",
                  [](const std::vector<std::string>& a) -> json {
    if (a.size() < 2) return json{{"error", "audio.play <clip|synth:name> [x y z] [bus=..] [vol=..] [pitch=..] [loop]"}};
    PlayParams p;
    std::vector<float> xyz;
    for (size_t i = 2; i < a.size(); i++) {
      float f;
      if (parseFloat(a[i], f)) xyz.push_back(f);
      else if (a[i].rfind("bus=", 0) == 0) p.bus = audioBusOf(a[i].substr(4));
      else if (a[i].rfind("vol=", 0) == 0) p.volume = std::strtof(a[i].c_str() + 4, nullptr);
      else if (a[i].rfind("pitch=", 0) == 0) p.pitch = std::strtof(a[i].c_str() + 6, nullptr);
      else if (a[i] == "loop") p.loop = true;
    }
    if (xyz.size() >= 3) {
      dvec3 lp;
      dquat lr;
      audio::listener(lp, lr);
      p.spatial = true;
      p.pos = lp + lr * dvec3(xyz[0], xyz[1], xyz[2]);
    }
    int h = audio::play(a[1], p);
    if (!h) return json{{"error", "nothing played (unknown clip, or the same sound again too soon)"}};
    return json{{"handle", h}};
  });
  registerCommand("audio.stop", "audio.stop [handle|all|music]: stop a sound (no argument: every sound but the music)", [](const std::vector<std::string>& a) -> json {
    if (a.size() < 2 || a[1] == "all") { audio::stopAll(0.1f, a.size() >= 2); return "stopped"; }
    if (a[1] == "music") { audio::music(""); return "music stopped"; }
    audio::stop(std::atoi(a[1].c_str()), 0.05f);
    return "stopped";
  });
  registerCommand("audio.volume", "audio.volume <master|music|sfx|ambience|voice|ui> [0..1]: a bus fader (saved in settings)", [](const std::vector<std::string>& a) -> json {
    if (a.size() < 2) {
      json j = json::object();
      for (int b = 0; b < (int)AudioBus::Count; b++) j[audioBusName((AudioBus)b)] = audio::busVolume((AudioBus)b);
      return j;
    }
    AudioBus b = audioBusOf(a[1]);
    if (audioBusName(b) != a[1]) return json{{"error", "buses: master music sfx ambience voice ui"}};
    if (a.size() >= 3) audio::setBusVolume(b, std::strtof(a[2].c_str(), nullptr));
    return json{{a[1], audio::busVolume(b)}};
  });
  registerCommand("audio.mute", "audio.mute <bus> [on|off]", [](const std::vector<std::string>& a) -> json {
    if (a.size() < 2) return json{{"error", "audio.mute <bus> [on|off]"}};
    bool on = a.size() < 3 || a[2] == "on" || a[2] == "1";
    audio::setBusMute(audioBusOf(a[1]), on);
    return json{{a[1], on ? "muted" : "on"}};
  });
  auto syncOf = [](const std::string& s) { return s == "beat" ? MusicSync::Beat : s == "bar" ? MusicSync::Bar : s == "end" ? MusicSync::End : MusicSync::Now; };
  registerCommand("audio.music", "audio.music <mood|style|file[@bpm]|off> [seed] [fade s] [now|beat|bar|end]: procedural music for a mood (audio.list moods / styles), or a music file; the change on the next beat/bar/end", [syncOf](const std::vector<std::string>& a) -> json {
    if (a.size() < 2) return json{{"music", audio::musicNow()}, {"info", audio::musicInfo()}};
    u32 seed = a.size() >= 3 ? (u32)std::strtoul(a[2].c_str(), nullptr, 10) : 0;
    float fade = a.size() >= 4 ? std::strtof(a[3].c_str(), nullptr) : 3.5f;
    audio::music(a[1], seed, fade, a.size() >= 5 ? syncOf(a[4]) : MusicSync::Now);
    if (a[1] != "off" && audio::musicNow() != a[1]) return json{{"error", "no such mood, style or file: " + a[1]}};
    return json{{"music", audio::musicNow()}, {"info", audio::musicInfo()}};
  });
  registerCommand("audio.stinger", "audio.stinger <fanfare|victory|defeat|danger|discovery|combat|file> [now|beat|bar]: a short piece over the music, in its key", [syncOf](const std::vector<std::string>& a) -> json {
    audio::musicStinger(a.size() >= 2 ? a[1] : "fanfare", a.size() >= 3 ? syncOf(a[2]) : MusicSync::Beat);
    return json{{"info", audio::musicInfo()}};
  });
  registerCommand("audio.intensity", "audio.intensity [0..1]: the music's intensity (layers: drive from 0.2, combat from 0.55)", [](const std::vector<std::string>& a) -> json {
    if (a.size() >= 2) audio::musicIntensity(std::strtof(a[1].c_str(), nullptr));
    return json{{"intensity", audio::musicIntensity()}, {"info", audio::musicInfo()}};
  });
  registerCommand("audio.stems", "audio.stems <bpm> <file>[:from] ...: stems of one piece in sync, faded in by intensity (from 0..1)", [](const std::vector<std::string>& a) -> json {
    if (a.size() < 3) return json{{"error", "audio.stems <bpm> <file>[:from] ..."}};
    std::vector<std::string> files;
    std::vector<float> from;
    for (size_t i = 2; i < a.size(); i++) {
      size_t c = a[i].rfind(':');
      bool num = c != std::string::npos && c + 1 < a[i].size() && (std::isdigit((unsigned char)a[i][c + 1]) || a[i][c + 1] == '.');
      files.push_back(num ? a[i].substr(0, c) : a[i]);
      from.push_back(num ? std::strtof(a[i].c_str() + c + 1, nullptr) : (float)(i - 2) / (a.size() - 2));
    }
    audio::musicStems(files, from, std::strtof(a[1].c_str(), nullptr), 1);
    return json{{"info", audio::musicInfo()}};
  });
  registerCommand("audio.fx", "audio.fx [<bus> [add <type> [k=v..] | set <slot> <param> <v> | bypass <slot> on|off | remove <slot> | clear | save | types]]: effects per bus (Godot's)", [](const std::vector<std::string>& a) -> json {
    if (a.size() < 2) return audio::busFxSave();
    if (a[1] == "types") return audio::fxTypes();
    if (a[1] == "save") return json{{"saved", audio::busFxSaveFile()}};
    AudioBus b = audioBusOf(a[1]);
    if (audioBusName(b) != a[1]) return json{{"error", "buses: master music sfx ambience voice ui"}};
    if (a.size() >= 4 && a[2] == "add") {
      json params = json::object();
      for (size_t i = 4; i < a.size(); i++) { size_t eq = a[i].find('='); if (eq != std::string::npos) params[a[i].substr(0, eq)] = std::strtof(a[i].c_str() + eq + 1, nullptr); }
      int slot = audio::busFxAdd(b, a[3], params);
      if (slot < 0) return json{{"error", "unknown type or the bus is full (audio.fx types)"}};
      return json{{"slot", slot}, {"fx", audio::busFx(b)}};
    }
    if (a.size() >= 6 && a[2] == "set" && !audio::busFxSet(b, std::atoi(a[3].c_str()), a[4], std::strtof(a[5].c_str(), nullptr))) return json{{"error", "no such slot or param"}};
    if (a.size() >= 5 && a[2] == "bypass") audio::busFxBypass(b, std::atoi(a[3].c_str()), a[4] == "on" || a[4] == "1");
    if (a.size() >= 4 && a[2] == "remove") audio::busFxRemove(b, std::atoi(a[3].c_str()));
    if (a.size() >= 3 && a[2] == "clear") audio::busFxClear(b);
    return audio::busFx(b);
  });
  registerCommand("audio.bed", "audio.bed <preset|off> [level]: a live ambience bed (audio.list beds)", [](const std::vector<std::string>& a) -> json {
    if (a.size() < 2) return json{{"bed", audio::status()["bed"]}, {"presets", snd::bedPresetNames()}};
    snd::BedTargets t;
    if (a[1] != "off" && !snd::bedPreset(a[1], t)) return json{{"error", "presets: " + json(snd::bedPresetNames()).dump()}};
    audio::bed(a[1], a.size() >= 3 ? std::strtof(a[2].c_str(), nullptr) : 1.f);
    return json{{"bed", a[1]}};
  });
  // (parity1) what a variation list would play: picks without playing (tests, tuning)
  registerCommand("audio.vary", "audio.vary <\"a|b|c\" | list.sounds.json> [n=10] [pitchRandom] [volumeRandom]: the clips, pitches and volumes n plays would get", [](const std::vector<std::string>& a) -> json {
    if (a.size() < 2) return json{{"error", "audio.vary <\"a|b|c\" | list.sounds.json> [n] [pitchRandom] [volumeRandom]"}};
    int n = a.size() > 2 ? std::clamp(std::atoi(a[2].c_str()), 1, 1000) : 10;
    json r = json::array();
    for (int i = 0; i < n; i++) {
      PlayParams p;
      p.pitchRandom = a.size() > 3 ? (float)std::atof(a[3].c_str()) : 0;
      p.volumeRandom = a.size() > 4 ? (float)std::atof(a[4].c_str()) : 0;
      std::string c = audio::pickVariation(a[1], p);
      r.push_back({{"clip", c}, {"pitch", p.pitch}, {"volume", p.volume}});
    }
    return r;
  });
  registerCommand("audio.list", "audio.list [synth|moods|styles|beds|voices|instruments] [filter]: what there is", [](const std::vector<std::string>& a) -> json {
    std::string what = a.size() >= 2 ? a[1] : "", filt = a.size() >= 3 ? a[2] : "";
    if (what == "synth") return listOf(snd::synthNames(), filt);
    if (what == "moods") return listOf(snd::musicMoodNames(), filt);
    if (what == "styles") return listOf(snd::musicStyleNames(), filt);
    if (what == "beds") return snd::bedPresetNames();
    if (what == "voices") return audio::status(true)["list"];
    if (what == "instruments") { std::vector<std::string> v; for (int i = 0; i < snd::MI_COUNT; i++) v.push_back(snd::musicInsName(i)); return v; }
    return json{{"synth", (int)snd::synthNames().size()}, {"moods", (int)snd::musicMoodNames().size()}, {"styles", (int)snd::musicStyleNames().size()},
                {"beds", snd::bedPresetNames()}, {"voices", audio::status(true)["list"]}, {"usage", "audio.list synth|moods|styles|beds|voices|instruments [filter]"}};
  });
  registerCommand("audio.status", "audio.status: device, buses, music, cache, cpu, voices", [](const std::vector<std::string>&) -> json { return audio::status(true); });
  registerCommand("audio.render", "audio.render <clip|synth:name> <out.wav> [take] [seed]: render one sound offline to a WAV (no mixer)", [](const std::vector<std::string>& a) -> json {
    if (a.size() < 3) return json{{"error", "audio.render <clip> <out.wav> [take] [seed]"}};
    int take = a.size() >= 4 ? std::atoi(a[3].c_str()) : 0;
    u32 seed = a.size() >= 5 ? (u32)std::strtoul(a[4].c_str(), nullptr, 10) : 1;
    double t0 = nowSeconds();
    std::vector<float> s = audio::renderClip(a[1], take, seed);
    double ms = (nowSeconds() - t0) * 1000;
    if (s.empty()) return json{{"error", "nothing rendered: " + a[1]}};
    float pk = 0;
    double e = 0;
    for (float x : s) { pk = std::max(pk, std::abs(x)); e += (double)x * x; }
    bool ok = audio::writeWav(a[2], s, 1, snd::SR);
    return json{{"file", a[2]}, {"written", ok}, {"seconds", s.size() / (double)snd::SR}, {"peak", pk}, {"rms", std::sqrt(e / s.size())}, {"renderMs", ms}};
  });
  registerCommand("audio.capture", "audio.capture <out.wav> [seconds]: record the master mix (stereo)", [](const std::vector<std::string>& a) -> json {
    if (a.size() < 2) return json{{"error", "audio.capture <out.wav> [seconds]"}};
    double sec = a.size() >= 3 ? std::strtod(a[2].c_str(), nullptr) : 5;
    if (!audio::capture(a[1], sec)) return json{{"error", "a capture is already running"}};
    return json{{"capturing", a[1]}, {"seconds", sec}};
  });
  registerCommand("audio.reload", "audio.reload: read data/audio/*.json again (also automatic when they are saved)", [](const std::vector<std::string>&) -> json {
    snd::synthLoad();
    snd::musicReloadTables();
    return json{{"synth", (int)snd::synthNames().size()}, {"styles", (int)snd::musicStyleNames().size()}};
  });
  registerCommand("audio.preview", "audio.preview [on|off]: play scene audio (sources, beds) while editing", [](const std::vector<std::string>& a) -> json {
    if (a.size() >= 2) audio::setPreviewInEditor(a[1] == "on" || a[1] == "1");
    return json{{"preview", audio::previewInEditor()}};
  });
}

// ---- the editor panel -------------------------------------------------------------------------------------------------
namespace {
struct PanelState {
  char filter[64] = "";
  int moodIdx = 0, bedIdx = 0, seed = 0;
  bool styles = false, at3d = false;
  float bedLevel = 1;
  std::vector<std::string> names, moods, styleNames;
  double namesAt = -100;
};
PanelState P;

void meter(float peak) {
  float db = peak > 1e-5f ? 20 * std::log10(peak) : -100;
  float x = std::clamp((db + 60) / 60, 0.f, 1.f);
  ImVec4 col = db > -1 ? ImVec4(0.9f, 0.25f, 0.2f, 1) : db > -9 ? ImVec4(0.9f, 0.75f, 0.2f, 1) : ImVec4(0.3f, 0.8f, 0.4f, 1);
  ImGui::PushStyleColor(ImGuiCol_PlotHistogram, col);
  ImGui::ProgressBar(x, ImVec2(-1, 6), "");
  ImGui::PopStyleColor();
}

void drawPanel() {
  Engine& en = engine();
  json st = audio::status(true);
  if (!st.value("running", false)) { ImGui::TextDisabled("audio is off"); return; }
  if (en.time - P.namesAt > 2) {
    P.names = snd::synthNames();
    P.moods = snd::musicMoodNames();
    P.styleNames = snd::musicStyleNames();
    P.namesAt = en.time;
  }
  std::string mode = st["mode"];
  if (mode == "device") ImGui::Text("%s  (%s)", st["device"].get<std::string>().c_str(), st["backend"].get<std::string>().c_str());
  else ImGui::TextColored(ImVec4(1, 0.7f, 0.3f, 1), mode == "null" ? "silent null device (headless or no sound card)" : "offline: no device");
  ImGui::TextDisabled("cpu %.1f%%  voices %d (mixing %d, music %d)  cache %d (%s)", st["cpu"].get<float>() * 100, st["voices"].get<int>(), st["mixing"].get<int>(),
                      st["musicVoices"].get<int>(), st["cache"]["entries"].get<int>(), fmtBytes(st["cache"]["bytes"].get<double>()).c_str());
  bool pv = audio::previewInEditor();
  if (ImGui::Checkbox("Play scene audio while editing", &pv)) audio::setPreviewInEditor(pv);

  if (ImGui::CollapsingHeader("Buses", ImGuiTreeNodeFlags_DefaultOpen)) {
    for (int b = 0; b < (int)AudioBus::Count; b++) {
      const char* name = audioBusName((AudioBus)b);
      json& bj = st["buses"][name];
      ImGui::PushID(b);
      bool mute = bj["mute"].get<bool>();
      if (ImGui::Checkbox("##m", &mute)) audio::setBusMute((AudioBus)b, mute);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("mute");
      ImGui::SameLine();
      float v = bj["volume"].get<float>();
      ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
      if (ImGui::SliderFloat(name, &v, 0, 1, "%.2f")) audio::setBusVolume((AudioBus)b, v);
      meter(bj["peak"].get<float>());
      ImGui::PopID();
    }
  }
  if (ImGui::CollapsingHeader("Music", ImGuiTreeNodeFlags_DefaultOpen)) {
    json& m = st["music"];
    std::string asked = m["asked"], style = m["style"];
    json mi = audio::musicInfo();
    if (!asked.empty()) {
      double t = m["t"].get<double>(), len = m["length"].get<double>();
      ImGui::Text("%s -> %s  (seed %u)", asked.c_str(), style.empty() ? "between pieces" : style.c_str(), m["seed"].get<u32>());
      ImGui::ProgressBar(len > 0 ? (float)(t / len) : 0, ImVec2(-1, 0), strf("%.0f / %.0f s", t, len).c_str());
      if (mi.contains("bpm")) ImGui::TextDisabled("%.0f bpm, bar %d", mi["bpm"].get<double>(), mi.value("barIndex", 0));
    } else ImGui::TextDisabled("no music");
    static int sync = 2;
    float inten = audio::musicIntensity();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
    if (ImGui::SliderFloat("intensity", &inten, 0, 1)) audio::musicIntensity(inten);
    ImGui::SetNextItemWidth(120);
    ImGui::Combo("change on", &sync, "now\0beat\0bar\0end of piece\0");
    ImGui::Checkbox("styles", &P.styles);
    ImGui::SameLine();
    const auto& list = P.styles ? P.styleNames : P.moods;
    P.moodIdx = std::clamp(P.moodIdx, 0, std::max(0, (int)list.size() - 1));
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
    if (ImGui::BeginCombo("##mood", list.empty() ? "" : list[P.moodIdx].c_str())) {
      for (int i = 0; i < (int)list.size(); i++)
        if (ImGui::Selectable(list[i].c_str(), i == P.moodIdx)) P.moodIdx = i;
      ImGui::EndCombo();
    }
    ImGui::SetNextItemWidth(120);
    ImGui::InputInt("seed (0 random)", &P.seed);
    if (ImGui::Button("Play") && !list.empty()) audio::music(list[P.moodIdx], (u32)std::max(0, P.seed), 3.5f, (MusicSync)sync);
    ImGui::SameLine();
    if (ImGui::Button("Stop##music")) audio::music("");
    for (auto& n : snd::stingerNames()) {
      ImGui::SameLine();
      if (ImGui::SmallButton(n.c_str())) audio::musicStinger(n, MusicSync::Beat);
    }
  }
  if (ImGui::CollapsingHeader("Acoustics")) aud::envDrawPanel();
  if (ImGui::CollapsingHeader("Effects")) aud::fxDrawPanel();
  if (ImGui::CollapsingHeader("Game sound")) aud::gameDrawPanel();
  if (ImGui::CollapsingHeader("Ambience bed")) {
    const auto& beds = snd::bedPresetNames();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
    ImGui::Combo("##bed", &P.bedIdx, [](void* d, int i) { return ((const std::vector<std::string>*)d)->at(i).c_str(); }, (void*)&beds, (int)beds.size());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(100);
    ImGui::SliderFloat("level", &P.bedLevel, 0, 1.5f);
    if (ImGui::Button("Set bed")) audio::bed(beds[P.bedIdx], P.bedLevel);
    ImGui::SameLine();
    if (ImGui::Button("Off##bed")) audio::bed("off");
    ImGui::SameLine();
    ImGui::TextDisabled("now: %s", st["bed"].get<std::string>().empty() ? "-" : st["bed"].get<std::string>().c_str());
  }
  if (ImGui::CollapsingHeader("Synth sounds", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
    ImGui::InputTextWithHint("##filter", "filter (step, dig, ship_, vx.)", P.filter, sizeof P.filter);
    ImGui::SameLine();
    ImGui::Checkbox("3D (4 m right)", &P.at3d);
    ImGui::BeginChild("##synth", ImVec2(0, 180), ImGuiChildFlags_Borders);
    for (auto& n : P.names) {
      if (P.filter[0] && n.find(P.filter) == std::string::npos) continue;
      if (ImGui::Selectable(n.c_str())) {
        if (P.at3d) {
          dvec3 lp;
          dquat lr;
          audio::listener(lp, lr);
          audio::playAt("synth:" + n, lp + lr * dvec3(4, 0, 0));
        } else audio::playUi("synth:" + n);
      }
    }
    ImGui::EndChild();
  }
  if (Entity* sel = en.scene.get(editorSelection()))
    if (AudioSource* src = sel->get<AudioSource>()) {
      ImGui::SeparatorText(strf("AudioSource on %s", sel->name.c_str()).c_str());
      ImGui::TextDisabled("%s", src->clip.c_str());
      if (ImGui::Button(src->isPlaying() ? "Restart" : "Preview")) { src->previewing = true; src->play(); }
      ImGui::SameLine();
      if (ImGui::Button("Stop##src")) { src->stop(); src->previewing = false; }
    }
  if (ImGui::CollapsingHeader("Voices")) {
    if (ImGui::Button("Stop all")) audio::stopAll(0.1f, false);
    if (ImGui::BeginTable("##voices", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("#");
      ImGui::TableSetupColumn("clip");
      ImGui::TableSetupColumn("bus");
      ImGui::TableSetupColumn("dist");
      ImGui::TableSetupColumn("state");
      ImGui::TableHeadersRow();
      for (auto& v : st["list"]) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn(); ImGui::Text("%d", v["handle"].get<int>());
        ImGui::TableNextColumn(); ImGui::TextUnformatted(v["clip"].get<std::string>().c_str());
        ImGui::TableNextColumn(); ImGui::TextUnformatted(v["bus"].get<std::string>().c_str());
        ImGui::TableNextColumn(); if (v["spatial"].get<bool>()) ImGui::Text("%.1f m", v["distance"].get<float>()); else ImGui::TextDisabled("2D");
        ImGui::TableNextColumn(); ImGui::TextUnformatted(v["state"].get<std::string>().c_str());
      }
      ImGui::EndTable();
    }
  }
}
}  // namespace

// ---- registration (Engine::init) --------------------------------------------------------------------------------------
void registerAudioComponents() {
  static const std::vector<std::string> busNames = {"Master", "Music", "Sfx", "Ambience", "Voice", "Ui"};
  {
    ComponentType t{"AudioSource", "Audio", "A sound on this entity: a file (data/, assets/) or synth:<name>; 3D, follows the entity. Plays in play mode.", {},
                    [] { return std::make_unique<AudioSource>(); }};
    t.fields = {KFIELD(AudioSource, clip, FieldType::String, 0, 0, "a file path or synth:<name> (audio.list synth); variations: \"a.wav|b.wav|c.wav\" or a .sounds.json list (a random one each play, never the same twice)"),
                KFIELD(AudioSource, volume, FieldType::Float, 0, 2),
                KFIELD(AudioSource, pitch, FieldType::Float, 0.25f, 4),
                KFIELD(AudioSource, pitchRandom, FieldType::Float, 0, 0.5f, "each play: pitch times 1 +- this"),
                KFIELD(AudioSource, volumeRandom, FieldType::Float, 0, 0.5f, "each play: volume times 1 +- this"),
                KFIELD(AudioSource, loop, FieldType::Bool),
                KFIELD(AudioSource, autoplay, FieldType::Bool, 0, 0, "start in play mode"),
                enumField(KFIELD(AudioSource, bus, FieldType::Enum), busNames),
                inGroup(KFIELD(AudioSource, spatial, FieldType::Bool, 0, 0, "3D: placed at the entity"), "3D"),
                inGroup(KFIELD(AudioSource, minDistance, FieldType::Float, 0.1f, 100, "full volume within (m)"), "3D"),
                inGroup(KFIELD(AudioSource, maxDistance, FieldType::Float, 1, 5000, "silent beyond (m)"), "3D"),
                inGroup(KFIELD(AudioSource, rolloff, FieldType::Float, 0, 8, "how fast it fades with distance"), "3D"),
                inGroup(KFIELD(AudioSource, doppler, FieldType::Float, 0, 4, "pitch shift with relative speed (0 off)"), "3D"),
                inGroup(KFIELD(AudioSource, reverb, FieldType::Float, 0, 1, "send to the reverb"), "3D"),
                inGroup(KFIELD(AudioSource, stream, FieldType::Bool, 0, 0, "decode while playing (long files)"), "Advanced")};
    registerComponentType(t);
  }
  {
    ComponentType t{"AudioListener", "Audio", "Hear the scene from this entity in play mode (else from player 1's camera).", {}, [] { return std::make_unique<AudioListener>(); }};
    t.fields = {KFIELD(AudioListener, active, FieldType::Bool)};
    registerComponentType(t);
  }
  {
    ComponentType t{"AmbienceBed", "Audio", "A live ambience bed (ship hum, station, wind, storm, space, helmet breathing...).", {}, [] { return std::make_unique<AmbienceBed>(); }};
    t.fields = {enumField(KFIELD(AmbienceBed, preset, FieldType::Enum), snd::bedPresetNames()),
                KFIELD(AmbienceBed, volume, FieldType::Float, 0, 1.5f),
                KFIELD(AmbienceBed, radius, FieldType::Float, 0, 5000, "heard within (m); 0 everywhere"),
                KFIELD(AmbienceBed, falloff, FieldType::Float, 0.1f, 500, "fades out over this many metres past the radius")};
    registerComponentType(t);
  }
  {
    ComponentType t{"MusicZone", "Audio", "The music while the listener is inside (radius 0: everywhere); highest priority wins.", {}, [] { return std::make_unique<MusicZone>(); }};
    t.fields = {KFIELD(MusicZone, mood, FieldType::String, 0, 0, "a mood or style (audio.list moods / styles) or a music file"),
                KFIELD(MusicZone, radius, FieldType::Float, 0, 100000, "metres; 0 everywhere"),
                KFIELD(MusicZone, priority, FieldType::Int),
                KFIELD(MusicZone, seed, FieldType::U64, 0, 0, "0: a new piece each time"),
                KFIELD(MusicZone, fade, FieldType::Float, 0, 20, "crossfade seconds"),
                enumField(KFIELD(MusicZone, sync, FieldType::Enum), {"Now", "Beat", "Bar", "End"})};
    registerComponentType(t);
  }
  aud::registerAudioEnv();
  aud::registerAudioGame();
  aud::registerAudioTests();
  registerAudioCommands();
  editorAddPanel("Audio", drawPanel);
  audio::start();
  engine().addUpdateHook(sceneAudio);
  engine().addShutdownHook([] { audio::shutdown(); });
}

}  // namespace kosmos
