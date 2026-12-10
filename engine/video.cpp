// video.cpp: (polishA) see video.h. pl_mpeg decodes (two readers over the file: one for the pictures, one for the
// sound, so each streams at its own pace); the sound goes into a ring that a generator voice in the mixer plays, and
// the ring's read position, mapped back to video time, is the clock the pictures follow.
//   Time is kept "unwrapped" (loop n of a looping video is at n * duration + t), so the sound and the pictures can
//   each come back to the start on their own without the clock running backwards.
#include "video.h"

#include <glad/gl.h>

#include <RmlUi/Core.h>
#include <algorithm>
#include <chrono>
#include <deque>
#include <filesystem>
#include <map>

#include "app.h"
#include "audio_internal.h"
#include "graphics.h"
#include "pl_mpeg.h"
extern "C" int plm_seek_audio(plm_t* self, double time);   // third_party/pl_mpeg/pl_mpeg_impl.c

namespace fs = std::filesystem;

namespace kosmos {
namespace {

constexpr int OUT_RATE = aud::SR;   // the mixer's rate
constexpr double LEAD = 0.3;        // seconds of sound decoded ahead of the clock

// the sound: a ring of mono samples at the mixer rate (written here, read on the audio thread)
struct VideoAudio : aud::Gen {
  static constexpr u64 CAP = 1u << 16;   // samples (1.4 s)
  std::vector<float> ring = std::vector<float>(CAP, 0.0f);
  std::atomic<u64> w{0}, r{0}, skipTo{0}, calls{0};
  std::atomic<bool> paused{true};
  void render(float* out, int n) override {
    calls.fetch_add(1, std::memory_order_relaxed);
    u64 rr = r.load(std::memory_order_relaxed);
    if (u64 s = skipTo.exchange(0, std::memory_order_acq_rel); s > rr) rr = s;
    u64 ww = w.load(std::memory_order_acquire);
    int k = paused.load(std::memory_order_relaxed) ? 0 : (int)std::min<u64>((u64)n, ww - rr);
    for (int i = 0; i < k; i++) out[i] = ring[(rr + (u64)i) & (CAP - 1)];
    for (int i = k; i < n; i++) out[i] = 0;
    r.store(rr + (u64)k, std::memory_order_release);
  }
};

struct Video {
  int id = 0;
  std::string path, file;
  VideoOptions o;
  plm_t* pv = nullptr;   // pictures
  plm_t* pa = nullptr;   // sound (null: none)
  int w = 0, h = 0, rate = 0;
  double fps = 30, dur = 0;
  // pictures
  u32 tex = 0, view = 0;
  std::vector<u8> rgba;
  plm_frame_t* next = nullptr;   // decoded, not yet due
  double nextT = 0;              // its unwrapped time
  double shownT = -1;            // the unwrapped time of the frame on the texture
  int vLoops = 0;
  bool vEnded = false, uploaded = false;
  u64 frames = 0;
  // sound
  std::shared_ptr<VideoAudio> gen;
  int voice = 0;
  int aLoops = 0;
  bool aEnded = false;
  std::vector<float> pend;   // mono at the file's rate, not yet resampled
  double pendT = 0;          // unwrapped time of pend[0]
  double phase = 0;          // resampling position in pend
  double pushedT = 0;        // unwrapped time of the next sample to go into the ring
  std::deque<std::pair<u64, double>> marks;   // (ring index, unwrapped time of that sample)
  u64 lastCalls = 0;
  double lastFlow = -1;
  // the clock
  bool isPlaying = false;
  double clock = 0;          // unwrapped
  bool audioClock = false;   // this frame's clock came from the sound
  ~Video() {
    if (pv) plm_destroy(pv);
    if (pa) plm_destroy(pa);
  }
};

std::map<int, std::unique_ptr<Video>> g_videos;
int g_next = 1;
double g_now = 0;   // wall seconds

double wallNow() {
  using namespace std::chrono;
  static const auto t0 = steady_clock::now();
  return duration<double>(steady_clock::now() - t0).count();
}
Video* find(int id) {
  auto it = g_videos.find(id);
  return it == g_videos.end() ? nullptr : it->second.get();
}
bool glUp() { return glad_glCreateTextures != nullptr; }

// ---- pictures ---------------------------------------------------------------------------------------------------------
void ensureTex(Video& v) {
  if (v.tex || !glUp()) return;
  glCreateTextures(GL_TEXTURE_2D, 1, &v.tex);
  glTextureStorage2D(v.tex, 1, GL_RGBA8, v.w, v.h);
  glGenTextures(1, &v.view);   // (a view's name must not have been bound yet)
  glTextureView(v.view, GL_TEXTURE_2D, v.tex, GL_SRGB8_ALPHA8, 0, 1, 0, 1);
  for (u32 t : {v.tex, v.view}) {
    glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(t, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(t, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
  v.rgba.assign((size_t)v.w * v.h * 4, 255);
  for (size_t i = 0; i < v.rgba.size(); i += 4) v.rgba[i] = v.rgba[i + 1] = v.rgba[i + 2] = 0;   // black until the first frame
  glTextureSubImage2D(v.tex, 0, 0, 0, v.w, v.h, GL_RGBA, GL_UNSIGNED_BYTE, v.rgba.data());
}
void upload(Video& v, plm_frame_t* f) {
  if (!glUp() || !f) return;
  ensureTex(v);
  plm_frame_to_rgba(f, v.rgba.data(), v.w * 4);
  glTextureSubImage2D(v.tex, 0, 0, 0, v.w, v.h, GL_RGBA, GL_UNSIGNED_BYTE, v.rgba.data());
  v.uploaded = true;
  v.frames++;
}
// the next decoded frame (null at the end; a looping video starts again)
bool decodeNext(Video& v) {
  for (int tries = 0; tries < 2; tries++) {
    if (plm_frame_t* f = plm_decode_video(v.pv)) {
      v.next = f;
      v.nextT = v.vLoops * v.dur + f->time;
      return true;
    }
    if (!v.o.loop) break;
    plm_rewind(v.pv);
    v.vLoops++;
  }
  v.vEnded = true;
  return false;
}
// show every frame that is due by the clock (each is decoded: MPEG-1 frames depend on the ones before)
void showDue(Video& v) {
  for (int n = 0; n < 240; n++) {
    if (!v.next && (v.vEnded || !decodeNext(v))) return;
    if (v.nextT > v.clock && v.uploaded) return;
    upload(v, v.next);
    v.shownT = v.nextT;
    v.next = nullptr;
  }
}

// ---- sound ------------------------------------------------------------------------------------------------------------
double ringTime(const Video& v, u64 idx) {   // unwrapped time of ring sample idx (-1: unknown)
  const std::pair<u64, double>* m = nullptr;
  for (auto& k : v.marks)
    if (k.first <= idx) m = &k;
  return m ? m->second + (double)(idx - m->first) / OUT_RATE : -1;
}
// one block of sound from the file: false at the end
bool decodeAudio(Video& v, plm_samples_t*& s) {
  for (int tries = 0; tries < 2; tries++) {
    if ((s = plm_decode_audio(v.pa))) return true;
    if (!v.o.loop) break;
    plm_rewind(v.pa);
    v.aLoops++;
  }
  v.aEnded = true;
  return false;
}
void pushAudio(Video& v) {
  VideoAudio& g = *v.gen;
  const double step = (double)v.rate / OUT_RATE;
  for (int blocks = 0; blocks < 64; blocks++) {
    u64 ww = g.w.load(std::memory_order_relaxed), rr = g.r.load(std::memory_order_acquire);
    if (v.pushedT > v.clock + LEAD || ww - rr > VideoAudio::CAP - 4096) return;
    plm_samples_t* s = nullptr;
    if (!decodeAudio(v, s)) return;
    double t = v.aLoops * v.dur + s->time;
    if (v.pend.empty() || std::abs(t - (v.pendT + (double)v.pend.size() / v.rate)) > 0.05) v.pend.clear(), v.pendT = t, v.phase = 0;   // a jump
    for (unsigned i = 0; i < s->count; i++) v.pend.push_back(0.5f * (s->interleaved[i * 2] + s->interleaved[i * 2 + 1]));
    v.marks.push_back({ww, v.pendT + v.phase / v.rate});
    while (v.phase + 1 < (double)v.pend.size()) {
      size_t i = (size_t)v.phase;
      float f = (float)(v.phase - (double)i);
      g.ring[ww & (VideoAudio::CAP - 1)] = v.pend[i] + (v.pend[i + 1] - v.pend[i]) * f;
      ww++;
      v.phase += step;
    }
    size_t used = (size_t)v.phase;
    v.pend.erase(v.pend.begin(), v.pend.begin() + (long)used);
    v.pendT += (double)used / v.rate;
    v.phase -= (double)used;
    v.pushedT = v.pendT + v.phase / v.rate;
    g.w.store(ww, std::memory_order_release);
    while (v.marks.size() > 2 && v.marks[1].first <= rr) v.marks.pop_front();
  }
}
// forget what is queued (a seek, or the mixer not running): the next sound starts where the decoder is
void flushAudio(Video& v) {
  if (!v.gen) return;
  v.gen->skipTo.store(v.gen->w.load());
  v.marks.clear();
  v.pend.clear();
  v.phase = 0;
}

void startVoice(Video& v) {
  if (!v.pa || v.voice || !audio::running()) return;
  v.gen = std::make_shared<VideoAudio>();
  v.gen->paused = !v.isPlaying;
  PlayParams p;
  p.volume = v.o.volume;
  p.bus = v.o.bus;
  p.reverb = v.o.entity ? 0.1f : 0;
  p.occlude = v.o.entity != 0;
  p.spatial = v.o.entity != 0;
  p.entity = v.o.entity;
  p.minDistance = v.o.minDistance;
  p.maxDistance = v.o.maxDistance;
  p.fadeIn = 0.01f;
  v.voice = audio::playGen("video:" + std::to_string(v.id), v.gen, p);
}

// ---- the clock --------------------------------------------------------------------------------------------------------
void tick(Video& v, double dt) {
  if (v.voice && !audio::isPlaying(v.voice)) {   // the mixer let our voice go: a new one, its sound from the clock on
    v.voice = 0, v.gen.reset(), v.lastCalls = 0, v.lastFlow = -1;
    v.marks.clear(), v.pend.clear(), v.phase = 0;
    double t = v.dur < 1e8 ? std::fmod(std::max(0.0, v.clock), v.dur) : v.clock;
    if (v.pa && !plm_seek_audio(v.pa, t)) plm_rewind(v.pa);
    v.aLoops = v.dur < 1e8 ? (int)(std::max(0.0, v.clock) / v.dur) : 0, v.aEnded = false;
    v.pushedT = v.clock;
  }
  if (v.pa && !v.voice) startVoice(v);
  bool flowing = false;
  if (v.gen) {   // is the mixer playing our voice?
    u64 c = v.gen->calls.load(std::memory_order_relaxed);
    if (c != v.lastCalls) v.lastCalls = c, v.lastFlow = g_now;
    flowing = v.lastFlow >= 0 && g_now - v.lastFlow < 0.25;
    v.gen->paused = !v.isPlaying;
  }
  v.audioClock = false;
  if (v.isPlaying) {
    v.clock += dt;
    if (flowing && !v.aEnded) {
      u64 rr = v.gen->r.load(std::memory_order_acquire), ww = v.gen->w.load(std::memory_order_acquire);
      double at = ringTime(v, rr);
      if (at >= 0 && rr < ww) v.clock = at, v.audioClock = true;
    }
  }
  if (v.pa) {
    if (flowing) pushAudio(v);
    else if (v.isPlaying) {   // no mixer: keep the sound decoder at the clock, play nothing
      plm_samples_t* s = nullptr;
      while (!v.aEnded && v.pushedT < v.clock && decodeAudio(v, s)) v.pushedT = v.aLoops * v.dur + s->time + (double)s->count / v.rate;
      flushAudio(v);
    }
  }
  showDue(v);
  // the end (not looping): the last frame shown and the sound played out
  if (v.isPlaying && v.vEnded && !v.next) {
    bool soundDone = !v.gen || (v.aEnded && v.gen->r.load() >= v.gen->w.load());
    if (soundDone || v.clock > v.dur + 1) v.isPlaying = false;
  }
}

void frameHook(double) {
  double now = wallNow();
  double dt = g_now > 0 ? std::min(now - g_now, 0.25) : 0;
  g_now = now;
  for (auto& [id, v] : g_videos) tick(*v, dt);
}

}  // namespace

// ---- API --------------------------------------------------------------------------------------------------------------
std::string video::resolve(const std::string& p, const std::string& relativeTo) {
  if (p.empty()) return "";
  std::vector<std::string> tries;
  if (isAbsPath(p)) tries.push_back(p);   // (platform)
  else {
    if (!relativeTo.empty()) {   // (a document's folder: absolute, project- or root-relative)
      std::string r = (fs::path(relativeTo) / p).string();
      tries.push_back(r);
      if (r[0] != '/') {
        if (!paths::project().empty()) tries.push_back(paths::projectFile(r));
        tries.push_back(paths::root() + "/" + r);
      }
    }
    if (!paths::project().empty()) tries.push_back(paths::projectFile(p)), tries.push_back(paths::projectFile("assets/" + p));
    tries.push_back(paths::root() + "/" + p);
    tries.push_back(paths::asset(p));
    tries.push_back(paths::data(p));
  }
  for (auto& t : tries)
    if (fileExists(t)) return t;
  return "";
}

int video::open(const std::string& path, const VideoOptions& o) {
  std::string file = resolve(path);
  if (file.empty()) {
    KWARN("video %s: not found", path.c_str());
    return 0;
  }
  auto v = std::make_unique<Video>();
  v->path = path, v->file = file, v->o = o;
  v->pv = plm_create_with_filename(file.c_str());
  if (!v->pv || !plm_probe(v->pv, 5000 * 1024) || plm_get_num_video_streams(v->pv) < 1) {
    KWARN("video %s: not an MPEG-1 program stream with video (make one: ffmpeg -i in -c:v mpeg1video -c:a mp2 -f mpeg out.mpg)", path.c_str());
    return 0;
  }
  plm_set_audio_enabled(v->pv, 0);
  plm_set_loop(v->pv, 0);
  v->w = plm_get_width(v->pv), v->h = plm_get_height(v->pv);
  v->fps = plm_get_framerate(v->pv);
  if (v->w <= 0 || v->h <= 0) {
    KWARN("video %s: no picture size", path.c_str());
    return 0;
  }
  v->dur = plm_get_duration(v->pv);
  if (!(v->dur > 0)) v->dur = 1e9;   // (unknown: looping waits for the end)
  if (plm_get_num_audio_streams(v->pv) > 0) {
    v->pa = plm_create_with_filename(file.c_str());
    if (v->pa && plm_probe(v->pa, 5000 * 1024)) {
      plm_set_video_enabled(v->pa, 0);
      plm_set_audio_enabled(v->pa, 1);
      plm_set_loop(v->pa, 0);
      v->rate = plm_get_samplerate(v->pa);
    }
    if (!v->rate) {
      if (v->pa) plm_destroy(v->pa);
      v->pa = nullptr;
    }
  }
  v->id = g_next++;
  v->isPlaying = o.autoplay;
  Video& r = *v;
  g_videos[r.id] = std::move(v);
  showDue(r);   // the first frame now (a poster until it plays)
  startVoice(r);
  KLOG("video %s: %dx%d %.2f fps, %.1f s, %s", path.c_str(), r.w, r.h, r.fps, r.dur < 1e8 ? r.dur : 0.0,
       r.pa ? strf("sound %d Hz", r.rate).c_str() : "no sound");
  return r.id;
}

void video::close(int id) {
  auto it = g_videos.find(id);
  if (it == g_videos.end()) return;
  Video& v = *it->second;
  if (v.voice) audio::stop(v.voice, 0.05f);
  Rml::ReleaseTexture("?video:" + std::to_string(id));   // documents showing it let go first (their renderers skip it)
  if (glUp()) {
    if (v.view) glDeleteTextures(1, &v.view);
    if (v.tex) glDeleteTextures(1, &v.tex);
  }
  g_videos.erase(it);
}
void video::play(int id) {
  if (Video* v = find(id)) {
    if (v->vEnded && !v->o.loop) seek(id, 0);
    v->isPlaying = true;
  }
}
void video::pause(int id) {
  if (Video* v = find(id)) v->isPlaying = false;
}
void video::stop(int id) {
  if (Video* v = find(id)) v->isPlaying = false, seek(id, 0);
}
void video::seek(int id, double t) {
  Video* v = find(id);
  if (!v) return;
  t = std::clamp(t, 0.0, v->dur < 1e8 ? std::max(0.0, v->dur - 0.01) : 1e8);
  plm_seek(v->pv, t, 0);   // (the keyframe before; showDue decodes up to t)
  v->next = nullptr, v->vEnded = false, v->vLoops = 0, v->uploaded = false;
  if (v->pa) {
    if (!plm_seek_audio(v->pa, t)) plm_rewind(v->pa);
    v->aLoops = 0, v->aEnded = false;
    flushAudio(*v);
    v->pushedT = t;
  }
  v->clock = t;
  showDue(*v);
}
void video::setVolume(int id, float vol) {
  if (Video* v = find(id)) {
    v->o.volume = vol;
    if (v->voice) audio::setVolume(v->voice, vol);
  }
}
void video::setLoop(int id, bool loop) {
  if (Video* v = find(id)) v->o.loop = loop;
}
bool video::playing(int id) {
  Video* v = find(id);
  return v && v->isPlaying;
}
bool video::ended(int id) {
  Video* v = find(id);
  return !v || (!v->isPlaying && v->vEnded && !v->next);
}
double video::time(int id) {
  Video* v = find(id);
  if (!v) return 0;
  if (ended(id)) return v->dur < 1e8 ? v->dur : v->clock;
  return v->dur < 1e8 ? std::fmod(std::max(0.0, v->clock), v->dur) : v->clock;
}
double video::duration(int id) {
  Video* v = find(id);
  return v && v->dur < 1e8 ? v->dur : 0;
}
ivec2 video::size(int id) {
  Video* v = find(id);
  return v ? ivec2(v->w, v->h) : ivec2(0);
}
u32 video::texture(int id, bool srgb) {
  Video* v = find(id);
  return v && v->uploaded ? (srgb ? v->view : v->tex) : 0;
}
json video::info(int id) {
  Video* v = find(id);
  if (!v) return json{{"error", "no video " + std::to_string(id)}};
  json j{{"id", id},           {"path", v->path},          {"size", {v->w, v->h}},     {"fps", v->fps},
         {"duration", duration(id)}, {"time", time(id)},     {"playing", v->isPlaying}, {"ended", ended(id)},
         {"loop", v->o.loop},  {"framesShown", v->frames}, {"clock", v->audioClock ? "sound" : "wall"}};
  if (v->shownT >= 0) j["frameLag"] = v->clock - v->shownT;   // how far the picture is behind the sound (< 1 frame when in sync)
  if (v->pa) {
    j["sound"] = json{{"rate", v->rate}, {"voice", v->voice}, {"bus", (int)v->o.bus}, {"spatial", v->o.entity != 0}};
    if (v->gen) j["sound"]["queuedSeconds"] = (double)(v->gen->w.load() - v->gen->r.load()) / OUT_RATE;
  }
  return j;
}
bool video::uiTexture(const std::string& source, u32& tex, ivec2& sz) {
  size_t p = source.find("video:");
  if (p == std::string::npos) return false;
  Video* v = find(std::atoi(source.c_str() + p + 6));
  tex = 0;
  if (!v) return true;
  ensureTex(*v);   // (no frame yet: a black one)
  tex = v->tex;
  sz = ivec2(v->w, v->h);
  return true;
}
bool video::uiOwns(u32 tex) {
  for (auto& [id, v] : g_videos)
    if (v->tex == tex) return true;
  return false;
}

// ---- VideoPlayer ------------------------------------------------------------------------------------------------------
void VideoPlayer::onRemove(Scene&) {
  if (id) video::close(id);
  id = 0, opened.clear();
}
void VideoPlayer::onEdited(Scene&, const Field& f) {
  if (f.name == "volume") video::setVolume(id, volume);
  else if (f.name == "loop") video::setLoop(id, loop);
  else if (f.name != "material" && f.name != "glow" && id) video::close(id), id = 0, opened.clear(), wasOn = false;   // open again
}
void VideoPlayer::update(Scene& sc, double) {
  if (video != opened || (id && !g_videos.count(id))) {
    if (id) video::close(id);
    id = 0;
    opened = video;
    wasOn = false;
    if (!video.empty()) {
      VideoOptions o;
      o.loop = loop, o.autoplay = false, o.volume = volume;
      o.bus = (AudioBus)std::min<u8>(bus, (u8)AudioBus::Count - 1);
      o.entity = spatial && entity ? entity->id : 0;
      o.minDistance = minDistance, o.maxDistance = maxDistance;
      id = video::open(video, o);
    }
  }
  if (!id) return;
  bool on = (sc.playing && autoplay) || (!sc.playing && previewInEditor);
  if (on && !wasOn) video::play(id);
  if (!on && wasOn) video::stop(id);   // (back to its first frame)
  wasOn = on;
}

// ---- the <video> element ----------------------------------------------------------------------------------------------
namespace {
class ElementVideo : public Rml::Element {
 public:
  explicit ElementVideo(const Rml::String& tag) : Rml::Element(tag) {}
  ~ElementVideo() override { closeVideo(); }

 protected:
  void OnAttributeChange(const Rml::ElementAttributes& changed) override {
    Rml::Element::OnAttributeChange(changed);
    if (changed.count("src")) closeVideo(), want_ = true;
    if (changed.count("volume") && id_) video::setVolume(id_, GetAttribute<float>("volume", 1.0f));
    if (changed.count("paused") && id_) {
      if (HasAttribute("paused")) video::pause(id_);
      else video::play(id_);
    }
  }
  void OnUpdate() override {
    if (want_) openVideo();
    if (id_ && !sentEnd_ && video::ended(id_)) {
      sentEnd_ = true;
      DispatchEvent("ended", Rml::Dictionary());
    }
  }

 private:
  void openVideo() {
    want_ = false;
    std::string src = GetAttribute<Rml::String>("src", "");
    if (src.empty()) return;
    std::string base;
    if (Rml::ElementDocument* d = GetOwnerDocument()) {
      std::string u = d->GetSourceURL();
      if (!u.empty()) base = fs::path(u).parent_path().string();
    }
    std::string file = video::resolve(src, base);
    if (file.empty()) {
      KWARN("<video src=\"%s\">: not found", src.c_str());
      return;
    }
    VideoOptions o;
    o.loop = HasAttribute("loop");
    o.autoplay = HasAttribute("autoplay") && !HasAttribute("paused");
    o.volume = GetAttribute<float>("volume", 1.0f);
    std::string bus = GetAttribute<Rml::String>("bus", "voice");
    static const char* names[] = {"master", "music", "sfx", "ambience", "voice", "ui"};
    o.bus = AudioBus::Voice;
    for (int i = 0; i < 6; i++)
      if (bus == names[i]) o.bus = (AudioBus)i;
    id_ = video::open(file, o);
    sentEnd_ = false;
    if (!id_) return;
    if (!img_) {
      Rml::ElementPtr e = Rml::Factory::InstanceElement(this, "img", "img", Rml::XMLAttributes());
      img_ = AppendChild(std::move(e));
      img_->SetProperty("width", "100%");
      img_->SetProperty("height", "100%");
    }
    img_->SetAttribute("src", "?video:" + std::to_string(id_));
  }
  void closeVideo() {
    if (id_) video::close(id_);
    id_ = 0;
  }
  int id_ = 0;
  bool want_ = false, sentEnd_ = false;
  Rml::Element* img_ = nullptr;
};
}  // namespace

void registerVideoElement() {
  static Rml::ElementInstancerGeneric<ElementVideo> inst;
  Rml::Factory::RegisterElementInstancer("video", &inst);
}

// ---- registration -----------------------------------------------------------------------------------------------------
void registerVideo() {
  static const std::vector<std::string> busNames = {"Master", "Music", "Sfx", "Ambience", "Voice", "Ui"};
  {
    ComponentType t{"VideoPlayer", "Rendering",
                    "A video (.mpg: MPEG-1 + MP2) on this entity's MeshRenderer, an in-world screen; its sound comes from the entity. Plays in play mode.",
                    {}, [] { return std::make_unique<VideoPlayer>(); }};
    t.fields = {assetField(KFIELD(VideoPlayer, video, FieldType::String, 0, 0, "an .mpg (ffmpeg -i in -c:v mpeg1video -c:a mp2 -f mpeg out.mpg)"), "video"),
                KFIELD(VideoPlayer, autoplay, FieldType::Bool, 0, 0, "start in play mode"),
                KFIELD(VideoPlayer, loop, FieldType::Bool),
                KFIELD(VideoPlayer, previewInEditor, FieldType::Bool, 0, 0, "play in the editor too"),
                KFIELD(VideoPlayer, volume, FieldType::Float, 0, 2),
                KFIELD(VideoPlayer, material, FieldType::Int, -1, 32, "the MeshRenderer material that shows it (-1: all)"),
                KFIELD(VideoPlayer, glow, FieldType::Float, 0, 8, "how much the screen lights itself"),
                enumField(KFIELD(VideoPlayer, bus, FieldType::Enum), busNames),
                inGroup(KFIELD(VideoPlayer, spatial, FieldType::Bool, 0, 0, "sound placed at the entity"), "3D"),
                inGroup(KFIELD(VideoPlayer, minDistance, FieldType::Float, 0.1f, 100, "full volume within (m)"), "3D"),
                inGroup(KFIELD(VideoPlayer, maxDistance, FieldType::Float, 1, 2000, "silent beyond (m)"), "3D")};
    registerComponentType(t);
  }
  engine().addUpdateHook(frameHook);
  engine().addShutdownHook([] {
    while (!g_videos.empty()) video::close(g_videos.begin()->first);
  });
  auto idOf = [](const std::vector<std::string>& a) -> int {   // a video id, or an entity with a VideoPlayer
    if (a.size() < 2) return g_videos.empty() ? 0 : g_videos.rbegin()->first;
    int n = std::atoi(a[1].c_str());
    if (Entity* e = engine().scene.get((u32)n))
      if (VideoPlayer* vp = e->get<VideoPlayer>()) return vp->id;
    return g_videos.count(n) ? n : 0;
  };
  registerCommand("video.open", "video.open <file.mpg> [loop] [paused] [bus=<name>] [volume=<v>]: open (and play) a video; its id", [](auto& a) {
    if (a.size() < 2) return json{{"error", "video.open <file.mpg> [loop] [paused]"}};
    VideoOptions o;
    for (size_t i = 2; i < a.size(); i++) {
      if (a[i] == "loop") o.loop = true;
      else if (a[i] == "paused") o.autoplay = false;
      else if (a[i].rfind("volume=", 0) == 0) o.volume = (float)std::atof(a[i].c_str() + 7);
      else if (a[i].rfind("bus=", 0) == 0) {
        static const char* names[] = {"master", "music", "sfx", "ambience", "voice", "ui"};
        for (int b = 0; b < 6; b++)
          if (a[i].substr(4) == names[b]) o.bus = (AudioBus)b;
      }
    }
    int id = video::open(a[1], o);
    return id ? video::info(id) : json{{"error", "cannot open " + a[1] + " (see the log)"}};
  });
  registerCommand("video.play", "video.play [id|entity]: play (default: the newest video)", [idOf](auto& a) {
    int id = idOf(a);
    video::play(id);
    return video::info(id);
  });
  registerCommand("video.pause", "video.pause [id|entity]", [idOf](auto& a) {
    int id = idOf(a);
    video::pause(id);
    return video::info(id);
  });
  registerCommand("video.stop", "video.stop [id|entity]: pause and go back to the start", [idOf](auto& a) {
    int id = idOf(a);
    video::stop(id);
    return video::info(id);
  });
  registerCommand("video.seek", "video.seek <id|entity> <seconds>", [idOf](auto& a) {
    if (a.size() < 3) return json{{"error", "video.seek <id|entity> <seconds>"}};
    int id = idOf(a);
    video::seek(id, std::atof(a[2].c_str()));
    return video::info(id);
  });
  registerCommand("video.close", "video.close [id]", [idOf](auto& a) {
    int id = idOf(a);
    video::close(id);
    return json{{"closed", id}};
  });
  registerCommand("video.info", "video.info [id|entity]: size, time, clock (sound or wall), frame lag behind the sound", [idOf](auto& a) {
    return video::info(idOf(a));
  });
  registerCommand("video.list", "video.list: the open videos", [](auto&) {
    json j = json::array();
    for (auto& [id, v] : g_videos) j.push_back(video::info(id));
    return j;
  });
}

}  // namespace kosmos
