// synth.h: the procedural sound kit, ported from DokuQuest (the owner's own synth). Every sound is made, not recorded:
//   * DSP pieces: band-limited oscillators, biquads, WebAudio-style parameter ramps, a Freeverb hall, an FFT;
//   * recipe sounds (SndBuf ops: filtered noise, grains, modal rings, thumps, plucks, formant voices) and "live" sounds
//     (tone / noise-hit / voice / swell / pad / air / crackle / creak / clank graphs), read from data/audio/sfx.json and
//     data/audio/sfx_kosmos.json and played as `synth:<name>`;
//   * babble: a chattering formant voice for lines of text (`synth:babble:<text>`);
//   * the ambience bed: a live synth of layers (a ship's room tone and drive, wind, hiss, rumble, drones, crackle, a
//     crowd, machinery, a star's hum, breathing in a helmet) mixed on the audio thread, eased toward targets.
// Everything renders mono 48 kHz floats. Rendering is safe on any thread (the tables are immutable snapshots).
#pragma once
#include "core.h"

namespace kosmos::snd {

constexpr int SR = 48000;

// mulberry32: the old game's seeded random (its recipes sound the same with it)
struct Rng {
  u32 a;
  explicit Rng(u32 seed = 1) : a(seed) {}
  float operator()() {
    a += 0x6D2B79F5u;
    u32 t = a;
    t = (t ^ (t >> 15)) * (t | 1u);
    t ^= t + (t ^ (t >> 7)) * (t | 61u);
    return (float)((t ^ (t >> 14)) / 4294967296.0);
  }
  float pm() { return (*this)() * 2.f - 1.f; }
};
u32 seedFromString(const std::string& s);

// A biquad: set() is the recipes' own (lp / hp / bp with a 0 dB peak, Q linear); setWA() takes WebAudio's names and
// Q conventions (lowpass/highpass Q in dB, bandpass Q linear).
struct Biquad {
  double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
  void set(char type, double f, double Q, double sr = SR);   // 'l' 'h' 'b'
  void setWA(const std::string& type, double f, double Q, double sr = SR);
  float run(float x) {
    double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
    x2 = x1; x1 = x; y2 = y1; y1 = y;
    return (float)y;
  }
};
char bqType(const std::string& t);   // "lp"/"lowpass" -> 'l' ...

// parameter automation: set / linear ramp / exponential ramp, read forward in time
struct Param {
  struct Ev { int kind; double t; float v; };   // 0 set, 1 linear, 2 exponential
  float init = 0;
  std::vector<Ev> ev;
  size_t cur = 0;
  void set(float v, double t) { ev.push_back({0, t, v}); }
  void lin(float v, double t) { ev.push_back({1, t, v}); }
  void exp(float v, double t) { ev.push_back({2, t, v}); }
  float at(double t);   // times must not go backwards between calls
};

// oscillators: 0 sine 1 square 2 saw (PolyBLEP) 3 triangle 4 one band-limited partial 5 deep pulse 6 BLIT saw
struct Osc {
  int type = 0;
  double ph = 0;
  unsigned long long ibph = 0;
  double integ = 0;
  static int typeOf(const std::string& s);
  float next(double freq);
};

// ---- the rendered-sound buffer ----------------------------------------------------------------------------------------
struct NoiseOpt { float att = 0.002f, curve = 1, sweep = 0; bool brown = false, two = false; };
struct GrainOpt { float front = 1, dMin = 0.004f, dMax = 0.014f; bool fade = false; char type = 'b'; };
struct SndBuf {
  int sr = SR;
  std::vector<float> d;
  Rng* r;
  SndBuf(double dur, Rng* rng) : d(std::max(1, (int)std::ceil(dur * SR)), 0.f), r(rng) {}
  void noise(double t0, double dur, char type, double f, double Q, double gain, const NoiseOpt& o = NoiseOpt());
  void grains(double t0, double span, int count, double fLo, double fHi, double Q, double gain, const GrainOpt& o = GrainOpt());
  struct Mode { double f, dec, a; };
  void modes(double t0, const std::vector<Mode>& list, double gain, double droop = 0);
  void thump(double t0, double f0, double f1, double dur, double gain);
  void pluck(double t0, double f, double dur, double gain, double damp = 0.996);
  void vox(double t0, double dur, double f0, double f1, const std::string& vowel, double gain, double breath = 0.3);
  void throat(double t0, double dur, const json& o);
  void hiss(double t0, double dur, const json& o);
  void clack(double t0, double f, double gain, double ring = 0.012);
  void room(double mix = 0.15, double size = 1);
  void shape(char type, double f, double q = 0.7);
  void creak(double t0, double dur, double f0, double gain);
  void bowDraw();
  void popSweep(double f0);
  void finish(float peak = 0.9f);
};
void runOp(SndBuf& b, const json& op, const std::string& key);   // ["noise", t0, dur, type, f, Q, gain, {opts}] ...

// live (WebAudio-style) graphs rendered into a buffer: ["tone", delay, f, dur, type, gain, slideTo] | ["nh", delay, dur,
// f, q, gain, type] | ["voice", {..}] | ["swell", {..}] | ["pad", {..}] | ["air", {..}] | ["crackle", {..}] | ["creak", {..}]
// | ["clank", {..}]
std::vector<float> renderLive(const json& ops, u32 seed);
std::vector<float> renderSpecial(const std::string& name, u32 seed);              // "cave", "cave_scrape"
std::vector<float> renderNote(int n, const std::string& mat, u32 seed);          // a tuned note (n = 0..24) on a material

void fft(std::vector<float>& re, std::vector<float>& im, bool inverse);   // radix-2, in place
struct Reverb {   // Freeverb-style: 8 combs + 4 allpasses a side
  void init(float t60, float damp, int sr = SR);
  void clear();
  void process(float inL, float inR, float& outL, float& outR);
  struct Comb { std::vector<float> b; int p = 0; float lp = 0; };
  struct AP { std::vector<float> b; int p = 0; };
  Comb c[2][8];
  AP a[2][4];
  float fb = 0.84f, damp = 0.2f, outGain = 1;
  float lowL = 0, lowR = 0;
  float width = 1;
};

// ---- babble: one formant blip per letter, a puff of noise for hard consonants -----------------------------------------
struct BabbleVoice { float pitch = 220, formant = 1; bool triangle = false; int seed = 0; };
std::vector<float> renderBabble(const std::string& text, const BabbleVoice& v, float rate = 26, int maxBlips = 90,
                                double* seconds = nullptr);
// a creature's call ("idle:200:1:0:0.2:7": kind, pitch Hz, formant scale, growl 0..1, breath 0..1, seed; kinds idle call
// angry hurt death) and a bird's song (a species number); also playable as synth:creature:<spec>, synth:bird:<n>
std::vector<float> renderCreature(const std::string& spec, int take, u32 seed);
std::vector<float> renderBird(int species, int take, u32 seed);

// ---- the sound library ----------------------------------------------------------------------------------------------
// Names: a "names" entry of the tables, a recipe key ("stone.step", "fx.click"; "<mat>.<kind>" falls back to stone),
// "babble:[pitch:]<text>", "babble:v<pitch>,<formant>,<triangle 0|1>,<seed>:<text>", "note:<n>[:<mat>]",
// "creature:<kind>:<pitch>:<formant>:<growl>:<breath>:<seed>", "bird:<species>".
struct SynthInfo {
  float gain = 1, pv = 0, gap = 0.04f;   // level, pitch variation (+-), shortest gap between two plays (s)
  int takes = 1;                          // variants: each play picks one
  bool jitter = true;                     // vary the level a little each play
  bool alert = false;                     // a warning: the mixer ducks the rest under it
  bool creature = false;                  // a creature's voice
};
bool synthLoad();                                          // (re)read data/audio/sfx*.json
bool synthInfo(const std::string& name, SynthInfo& out);   // name without "synth:"
std::vector<float> synthRender(const std::string& name, int take, u32 seed);   // empty if unknown
std::vector<std::string> synthNames();
i64 synthTablesMTime();                                    // newest mtime of the tables (hot reload)
void makeSeamless(std::vector<float>& d, float fadeSec);   // for loops: the tail folded over the head (equal power)

// ---- ambience beds (live in the mixer) --------------------------------------------------------------------------------
enum BedParam : int {
  B_AIR, B_FAN, B_HUM, B_BUZZ,                       // a ship's or station's room tone (0..1 each)
  B_ENGINE, B_ENGINE_PITCH, B_ENGINE_L, B_ENGINE_R,  // a drive: level, pitch (x 67.5 Hz), pan gains
  B_ROAR, B_HYPER,                                   // under way: the roar; a jump drive's drone and whine
  B_WIND, B_WIND_F, B_GUST,                          // wind: level, band centre (Hz), gustiness
  B_HISS, B_HISS_F,                                  // dust or sand hiss: level, high-pass (Hz)
  B_RUMBLE, B_RUMBLE_F,                              // a deep rumble: level, low-pass (Hz)
  B_DRONE, B_DRONE_F,                                // a slow beating drone: level, root (Hz)
  B_CRACKLE, B_CRACKLE_RATE,                         // crackle: level, clicks a second
  B_BREATH, B_BREATH_RATE,                           // breathing in a helmet: level, breaths a minute
  B_MURMUR,                                          // a crowd
  B_MACHINE,                                         // big machinery's hum
  B_STAR,                                            // a star's hum in open space
  B_MUFFLE,                                          // 0 in air; 1 heard through a suit (low-passed, quieter)
  B_COUNT
};
const char* bedParamName(int p);
bool bedParamIsLevel(int p);   // a layer's level (else a frequency/rate/pan control)
struct BedTargets {
  float v[B_COUNT] = {};
  BedTargets();
};
// presets: ship, ship_cruise, ship_jump, station, hull, space, airless, dusty, stormy, volcanic, frozen, toxic, lush,
// wind, cave, helmet, helmet_low
bool bedPreset(const std::string& name, BedTargets& out);
const std::vector<std::string>& bedPresetNames();

class BedSynth {
 public:
  void set(const BedTargets& t) { for (int i = 0; i < B_COUNT; i++) want[i].store(t.v[i], std::memory_order_relaxed); }
  void render(float* stereo, int n, float gain);   // audio thread: adds into the stereo block
  float level(int p) const { return cur[p]; }
 private:
  std::atomic<float> want[B_COUNT] = {};
  float cur[B_COUNT] = {};
  bool init = false;
  Rng r{4242};
  double ph[4] = {};
  float lpAir = 0, brownRoar = 0, brownRum = 0, lpRum = 0, muffL = 0, muffR = 0, crack = 0, gust = 0, gustT = 0, gustTarget = 0;
  float murm[3] = {}, murmT[3] = {};
  Biquad fan, wind, hiss, roarLp, murB[3];
  double t = 0;
  int ctr = 0;
};

}  // namespace kosmos::snd
