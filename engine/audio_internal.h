// audio_internal.h: what the audio files share: the mixer (audio thread), the voices and their commands, the game
// thread's state. Other subsystems use audio.h.
//   audio.cpp       the device, the mixer, voices, decoding, streaming, 3D placement, the API
//   audio_fx.cpp    effects (Godot's, ported): bus and voice chains, the environment's reverb and world filter
//   audio_env.cpp   acoustics: ReverbZone, the listener's enclosure from rays, occlusion, underwater
//   audio_gen.cpp   live synthesised sounds (engines, tyres, wind, rain, thrusters) and creature calls
//   audio_game.cpp  game-driven sound: feel events, vehicles, ambience by biome/time/weather, thunder, voices,
//                   dialogue, the adaptive music driver
//   audio_test.cpp  offline scenario renders, measurements, the mixer benchmark
#pragma once
#include <miniaudio.h>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "audio.h"
#include "music.h"
#include "synth.h"

namespace kosmos {
namespace afx {
struct Fx;
struct Chain;
}  // namespace afx

namespace aud {

constexpr int SR = snd::SR;
constexpr int NB = (int)AudioBus::Count;
constexpr int MAXV = 128, MAX_SAME = 6, FREE_KEEP = 6, BLOCK = 1024, MAX_BUS_FX = 8, MAX_TAPS = 12;

template <class T, u32 N> struct Spsc {   // single producer, single consumer, lock-free
  T q[N];
  std::atomic<u32> head{0}, tail{0};
  bool push(const T& c) {
    u32 h = head.load(std::memory_order_relaxed), n = (h + 1) % N;
    if (n == tail.load(std::memory_order_acquire)) return false;
    q[h] = c;
    head.store(n, std::memory_order_release);
    return true;
  }
  bool pop(T& c) {
    u32 t = tail.load(std::memory_order_relaxed);
    if (t == head.load(std::memory_order_acquire)) return false;
    c = q[t];
    tail.store((t + 1) % N, std::memory_order_release);
    return true;
  }
};

// a value the game thread publishes whole and the audio thread picks up whole (triple buffer, lock-free)
template <class T> struct Triple {
  T buf[3];
  std::atomic<u8> mid{1};   // the middle buffer's index, | 4 when it holds a value not read yet
  u8 back = 0, front = 2;
  T& write() { return buf[back]; }
  void publish() { back = mid.exchange((u8)(back | 4), std::memory_order_acq_rel) & 3; }
  bool read() {   // true: front() is new
    if (!(mid.load(std::memory_order_relaxed) & 4)) return false;
    front = mid.exchange(front, std::memory_order_acq_rel) & 3;
    return true;
  }
  const T& get() const { return buf[front]; }
};

struct Buffer {
  std::vector<float> d;   // interleaved, 48 kHz
  int ch = 1;
  size_t frames() const { return d.size() / (size_t)ch; }
};

// a long file decoded ahead into a ring (stereo) by the streamer thread; the audio thread reads it
struct Stream {
  static constexpr u64 CAP = 1u << 17;   // frames (2.7 s)
  std::string path;
  bool loop = false;
  ma_decoder dec{};
  bool open = false;
  std::vector<float> ring = std::vector<float>(CAP * 2);
  std::atomic<u64> w{0}, r{0};
  std::atomic<bool> eof{false}, failed{false};
  ~Stream() { if (open) ma_decoder_uninit(&dec); }
  void fill(u64 most = CAP);
  int read(float* out, int n);
  bool done() const { return (eof.load() || failed.load()) && w.load() == r.load(); }
};

// a sound made live on the audio thread (engines, tyres, wind, rain): mono. Its controls are atomics the game thread
// sets; the voice playing it owns nothing (the game thread keeps the generator alive until the voice is done).
struct Gen {
  virtual ~Gen() = default;
  virtual void render(float* out, int n) = 0;   // audio thread: writes n samples
};

// the listener's acoustics, published by the game thread (audio_env.cpp) and eased toward on the audio thread
struct EnvParams {
  float roomSize = 0.35f, damp = 0.55f, wet = 0.35f, predelayMs = 12, hpf = 0.05f, spread = 1;   // the late reverb
  int taps = 0;   // early reflections: delays (s) and gains per side
  float tapDelay[MAX_TAPS] = {}, tapL[MAX_TAPS] = {}, tapR[MAX_TAPS] = {};
  float worldLp = 0;     // Hz: the world (sfx, ambience, voice, reverb) heard low-passed (underwater); 0 off
  float worldGain = 1;
  float talkDuck = 0.45f;   // music and ambience under dialogue on the voice bus (gain kept at full speech)
};

struct Cmd {
  enum T : u8 { Play, Stop, Set, StopAll, Music, FxSlot, FxParam, FxBypass } t = Play;
  int handle = 0;
  const Buffer* buf = nullptr;
  Stream* st = nullptr;
  Gen* gen = nullptr;
  afx::Chain* chain = nullptr;   // Play: the voice's own effects
  afx::Fx* fx = nullptr;         // FxSlot: the effect for (bus, slot); nullptr empties it
  u8 bus = 2, slot = 0, param = 0;
  bool loop = false, alert = false, spatial = false;
  float gL = 1, gR = 1, rate = 1, fade = 0, send = 0, lp = 0, delay = 0, value = 0;
  double at = 0;                 // Play: start, Stop: begin fading, at this time on the mixer clock (0 now)
  snd::MusicCmd mus;
};

struct Voice {
  bool on = false, loop = false, alert = false, mono = false;
  int handle = 0;
  const Buffer* buf = nullptr;
  Stream* st = nullptr;
  Gen* gen = nullptr;
  afx::Chain* chain = nullptr;
  double pos = 0;
  float rate = 1, rateT = 1, gL = 0, gR = 0, tL = 0, tR = 0, fade = 1, fadeT = 1, fadeStep = 0, send = 0, sendT = 0;
  int wait = 0, stopWait = -1;   // samples before it starts; before a stop asked ahead begins (-1 none)
  float stopStep = 0;
  u8 bus = 2;
  float lpHz = 0, lpSet = 0;
  snd::Biquad lpL, lpR;
};

struct EnvDsp;   // audio_fx.cpp

struct Mixer {
  Spsc<Cmd, 8192> q;
  Spsc<int, 4096> done;
  Spsc<afx::Fx*, 512> trash;   // effects the audio thread let go of: the game thread deletes them
  Voice voices[MAXV];
  snd::MusicSynth music;
  snd::BedSynth bed;
  std::unique_ptr<EnvDsp> env;
  Triple<EnvParams> envIn;
  afx::Fx* busFx[NB][MAX_BUS_FX] = {};
  std::atomic<float> busVol[NB];
  std::atomic<bool> busMute[NB];
  std::atomic<float> peak[NB];
  float busG[NB] = {};
  std::atomic<u64> frames{0}, callbacks{0};
  std::atomic<int> active{0}, steals{0};
  std::atomic<float> cpu{0}, duckNow{1}, talkNow{1}, worldLpNow{0};
  std::vector<float> bus[NB], alertBuf, sendBuf, wetBuf, tmp, vbuf, gbuf;
  float duckEnv = 0, talkEnv = 0, talkDuck = 0.45f;
  // capture of the master mix (preallocated by the game thread)
  std::atomic<float*> cap{nullptr};
  std::atomic<u64> capLen{0}, capPos{0};

  Mixer();
  ~Mixer();
  void startVoice(const Cmd& c);
  void command(const Cmd& c);
  void mix(float* out, int n);
  void mixBlock(float* out, int n);
};
void mixerDefaults(Mixer& m);   // bus volumes to the defaults (offline renders)

// ---- the game thread's state ------------------------------------------------------------------------------------------
struct Loader {   // shared with jobs (outlives the audio system if a job is still running at shutdown)
  std::mutex mx;
  std::vector<std::pair<std::string, std::shared_ptr<Buffer>>> done;
};

struct Live {
  int handle = 0;
  std::string clip, key, holdKey;
  PlayParams p;
  std::shared_ptr<Buffer> buf;
  std::shared_ptr<Stream> st;
  std::shared_ptr<Gen> gen;
  std::shared_ptr<afx::Chain> chain;
  bool sent = false, stopped = false, alert = false;
  double asked = 0;
  float baseGain = 1, baseRate = 1;
  double dPrev = -1;
  float vr = 0;
  u32 frame = 0;      // a fixed position is kept in this entity's frame (planets move fast in world space)
  dvec3 local{0};
  float lastL = -1, lastR = -1, lastRate = -1, lastLp = -1, lastSend = -1;
  float distance = 0;
  // occlusion (audio_env.cpp): 0 clear .. 1 behind thick rock; eased toward occT as rays come back
  float occ = 0, occT = 0, occLp = 20000;
  double occNext = 0, occOpenUntil = 0;   // an opening found beside the line: heard through it until then
  float occOpen = 1;                      // how muffled through that opening
};

enum class DevMode { Device, Null, Offline };

struct BusFxState {   // the game thread's copy of a bus chain (for the panel, saving, setting params)
  std::string type;
  bool bypass = false;
  std::vector<float> p;
};

struct Audio {
  ma_context ctx{};
  ma_device dev{};
  bool ctxOk = false, devOk = false;
  DevMode mode = DevMode::Offline;
  std::string devName, backend;
  std::unique_ptr<Mixer> mx;
  double pumpAcc = 0;
  std::vector<float> pumpBuf;

  std::shared_ptr<Loader> loader = std::make_shared<Loader>();
  struct CacheEntry { std::shared_ptr<Buffer> buf; double lastUse = 0; };
  std::unordered_map<std::string, CacheEntry> cache;
  std::unordered_set<std::string> inflight, failed;
  std::unordered_map<std::string, std::pair<std::string, bool>> paths;   // clip -> (file, big enough to stream)
  std::unordered_map<std::string, int> lastTake;                         // synth name -> the take played last
  size_t cacheBytes = 0;

  std::unordered_map<int, Live> live;
  std::unordered_map<std::string, int> holds;
  std::unordered_map<std::string, double> lastPlay;
  int nextHandle = 1;
  double now = 0;
  Rng rng{0x5eedu};

  // the streamer thread
  std::thread streamer;
  std::mutex smx;
  std::condition_variable scv;
  std::vector<std::shared_ptr<Stream>> streams;
  bool squit = false;

  // listener
  dvec3 lpos{0}, lvel{0};
  dquat lrot{1, 0, 0, 0};
  bool lOverride = false;
  dvec3 lOvPos{0};
  dquat lOvRot{1, 0, 0, 0};

  std::unique_ptr<snd::MusicDirector> director;
  std::string musicAsked;
  int musicFile = 0;
  double musicFileStart = 0, musicFileBar = 0;   // a file's start on the mixer clock, its bar length (0 unknown)
  std::vector<int> stems;                        // file stems playing in sync
  std::vector<float> stemFrom;                   // each stem's intensity threshold
  float intensity = 0;
  std::string bedPreset;
  float bedLevel = 1;
  std::vector<std::pair<std::string, float>> bedFrame;
  bool preview = false;
  bool settingsDirty = false;
  double settingsAt = 0;
  i64 sfxMTime = 0, musicMTime = 0;
  double reloadCheck = 0;
  // effects: the game thread's mirror of every bus chain
  std::vector<BusFxState> busFx[NB];
  // capture
  std::vector<float> capBuf;
  std::string capPath;
  u64 capRetire = 0;
  bool capturing = false;

  bool send(const Cmd& c) {
    if (mx->q.push(c)) return true;
    KWARN("audio: command queue full");
    return false;
  }
  double clock() const { return mx->frames.load(std::memory_order_relaxed) / (double)SR; }
};
extern Audio* A;

}  // namespace aud

// ---- effects (audio_fx.cpp) --------------------------------------------------------------------------------------------
namespace afx {
struct ParamInfo { const char* name; float min, max, def; const char* tip; };
struct TypeInfo { const char* name; const char* tip; std::vector<ParamInfo> params; };
int typeCount();
const TypeInfo& info(int type);
int typeOf(const std::string& name);   // -1 unknown
int paramOf(int type, const std::string& name);

struct Fx {   // stereo, in place. Made on the game thread; process/setParam run on the audio thread (no allocation)
  int type = 0;
  bool bypass = false;
  float p[24] = {};
  virtual ~Fx() = default;
  virtual void process(float* lr, int n) = 0;
  virtual void changed() {}   // after p[] changed
  void setParam(int i, float v) { if (i >= 0 && i < 24) { p[i] = v; changed(); } }
};
std::unique_ptr<Fx> make(int type);   // with default params
std::unique_ptr<Fx> make(const std::string& type, const json& params);

struct Chain {   // a voice's effects ("lowpass cutoff=800 | distortion drive=0.4")
  std::vector<std::unique_ptr<Fx>> fx;
  void process(float* lr, int n) { for (auto& f : fx) if (!f->bypass) f->process(lr, n); }
};
std::shared_ptr<Chain> parseChain(const std::string& spec, std::string* err = nullptr);

// Godot's Freeverb (servers/audio/effects/reverb_filter.cpp), one channel
struct Freeverb {
  static constexpr int MAX_COMBS = 8, MAX_ALLPASS = 4, MAX_ECHO_MS = 500;
  struct Comb { std::vector<float> buffer; int size = 0, pos = 0, extraSpreadFrames = 0; float feedback = 0, damp = 0, dampH = 0; };
  struct AllPass { std::vector<float> buffer; int size = 0, pos = 0, extraSpreadFrames = 0; };
  Comb comb[MAX_COMBS];
  AllPass allpass[MAX_ALLPASS];
  std::vector<float> echo, input;
  int echoPos = 0;
  float hpfH1 = 0, hpfH2 = 0;
  float roomSize = 0.8f, damp = 0.5f, wet = 0, dry = 1, predelay = 150, predelayFb = 0.4f, hpf = 0, extraSpread = 1, extraSpreadBase = 0;
  void configure(float spreadBase);   // allocates (game thread / construction)
  void update();                      // room size and damping -> comb feedback and damp
  void process(const float* src, float* dst, int n);   // n <= 1024
};
}  // namespace afx

// the environment's reverb on the audio thread: early reflections (a tapped delay from the listener's ray distances)
// and a Godot Freeverb pair, eased toward EnvParams; plus the world filter (underwater)
namespace aud {
struct EnvDsp {
  EnvDsp();
  void set(const EnvParams& p) { want = p; }
  void process(const float* sendLR, float* wetLR, int n);   // the reverb send -> the wet return (stereo)
  void world(float* lr, int n);                             // the world filter, in place
  EnvParams want, cur;
  afx::Freeverb late[2];
  std::vector<float> erBuf, srcL, srcR, dstL, dstR;
  int erPos = 0;
  snd::Biquad wl[2][2];
  float wlHz = 0;
};

// audio.cpp
float distanceGain(double d, const PlayParams& p);
std::string resolvePath(const std::string& clip);
bool isAudioExt(const std::string& p);
// audio_fx.cpp
void fxCollectTrash();                                   // game thread: delete effects the mixer let go of
void fxLoadDefaults();                                   // data/audio/buses.json (the project's first)
void fxDrawPanel();                                      // the Audio panel's "Effects" section
// audio_env.cpp
void envUpdate(double dt);                               // the listener's acoustics -> the mixer
void envOcclusion(Live& l, double dt);                   // rays for one voice on the budget; eases l.occ
void envDrawPanel();
void registerAudioEnv();
bool envPreset(const std::string& name, EnvParams& out, float walls);   // a ReverbZone preset as mixer parameters
// audio_game.cpp
void gameAudioUpdate(double dt);
void gameDrawPanel();
json gameStatus();
void registerAudioGame();
// audio_gen.cpp: offline renders of the generators (tests)
std::vector<float> renderGen(const std::string& kind, double seconds, const std::function<void(Gen&, double)>& set);
void genSetEngine(Gen& g, const EngineSound& e);
void genSetTyre(Gen& g, const TyreSound& t);
void genSetWind(Gen& g, float speed);
void genSetRain(Gen& g, float intensity, float roof);
// audio_scene.cpp
std::string zoneMood();                                  // the MusicZone mood in force this frame ("" none)
// audio_test.cpp
void registerAudioTests();

}  // namespace aud

namespace audio {   // audio.cpp, for the audio files
int playGen(const std::string& key, std::shared_ptr<aud::Gen> g, const PlayParams& p);
aud::Gen* holdGen(const std::string& key, const std::function<std::shared_ptr<aud::Gen>()>& make, const PlayParams& p);
int playClock(const std::string& clip, const PlayParams& p, double at);   // starts at `at` on the mixer clock
void stopAt(int handle, float fadeOut, double at);
}  // namespace audio
}  // namespace kosmos
