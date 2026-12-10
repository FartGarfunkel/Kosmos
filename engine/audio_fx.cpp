// audio_fx.cpp: audio effects as chains per bus and per voice, the environment's reverb (early reflections + late
// Freeverb) and the world filter, and the Audio panel's Effects section.
//
// Ported from Godot Engine (servers/audio/effects: reverb_filter, audio_effect_reverb, eq_filter, audio_effect_eq,
// audio_effect_filter + servers/audio/audio_filter_sw, audio_effect_compressor, audio_effect_hard_limiter,
// audio_effect_delay, audio_effect_chorus, audio_effect_phaser, audio_effect_distortion, audio_effect_amplify).
// Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md).
// Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.
// MIT licence (third_party/NOTICES.md). The pitch shifter is our own (two crossfaded taps on a moving delay), not
// Godot's (that one is smbPitchShift under another licence).
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "app.h"
#include "audio_internal.h"

namespace kosmos {
namespace afx {

static constexpr float TAU = 6.28318530717958647692f;
static inline float dbToLin(float db) { return std::exp(db * 0.11512925464970228f); }
static inline float linToDb(float l) { return std::log(std::max(l, 1e-9f)) * 8.6858896380650365f; }
static inline float undenormalize(float v) { return std::abs(v) < 1e-15f ? 0.f : v; }

// ---- the types and their parameters ------------------------------------------------------------------------------------
enum T : int { REVERB, EQ6, EQ10, LOWPASS, HIGHPASS, BANDPASS, NOTCH, LOWSHELF, HIGHSHELF, PEAK, COMPRESSOR, LIMITER, DELAY,
               CHORUS, PHASER, DISTORTION, PITCHSHIFT, GAIN, COUNT };
static const std::vector<TypeInfo>& types() {
  static const std::vector<ParamInfo> filt = {{"cutoff", 20, 20500, 2000, "Hz"}, {"resonance", 0, 1, 0.5f, ""},
                                               {"gain", 0, 4, 1, "shelf/peak gain (x)"}, {"db", 0, 3, 0, "slope: 0 6 dB, 1 12, 2 18, 3 24 dB/oct"}};
  auto eq = [](std::initializer_list<const char*> names) {
    std::vector<ParamInfo> v;
    for (const char* n : names) v.push_back({n, -60, 24, 0, "dB"});
    return v;
  };
  static const std::vector<TypeInfo> t = {
      {"reverb", "Freeverb: a room's tail", {{"room_size", 0, 1, 0.8f, ""}, {"damping", 0, 1, 0.5f, ""}, {"spread", 0, 1, 1, ""}, {"hipass", 0, 1, 0, ""},
                                             {"dry", 0, 1, 1, ""}, {"wet", 0, 1, 0.5f, ""}, {"predelay_ms", 20, 500, 150, ""}, {"predelay_feedback", 0, 0.98f, 0.4f, ""}}},
      {"eq6", "6-band equaliser", eq({"32hz", "100hz", "320hz", "1khz", "3.2khz", "10khz"})},
      {"eq10", "10-band equaliser", eq({"31hz", "62hz", "125hz", "250hz", "500hz", "1khz", "2khz", "4khz", "8khz", "16khz"})},
      {"lowpass", "cuts the highs (underwater, through a wall, a helmet)", filt},
      {"highpass", "cuts the lows (a radio, a small speaker)", filt},
      {"bandpass", "keeps a band", filt},
      {"notch", "cuts a band", filt},
      {"lowshelf", "lifts or lowers the lows (gain)", filt},
      {"highshelf", "lifts or lowers the highs (gain)", filt},
      {"peak", "lifts or lowers a band (gain)", filt},
      {"compressor", "evens the level out", {{"threshold", -60, 0, 0, "dB"}, {"ratio", 1, 48, 4, ""}, {"gain", -20, 20, 0, "make-up dB"},
                                              {"attack_us", 20, 2000, 20, ""}, {"release_ms", 20, 2000, 250, ""}, {"mix", 0, 1, 1, ""}}},
      {"limiter", "a hard ceiling (lookahead)", {{"pre_gain", -24, 24, 0, "dB"}, {"ceiling_db", -24, 0, -0.3f, ""}, {"release", 0.01f, 3, 0.1f, "s"}}},
      {"delay", "echoes: two taps and a feedback line", {{"dry", 0, 1, 1, ""}, {"tap1_active", 0, 1, 1, ""}, {"tap1_delay_ms", 0, 1500, 250, ""},
                                                         {"tap1_level_db", -60, 0, -6, ""}, {"tap1_pan", -1, 1, 0.2f, ""}, {"tap2_active", 0, 1, 1, ""},
                                                         {"tap2_delay_ms", 0, 1500, 500, ""}, {"tap2_level_db", -60, 0, -12, ""}, {"tap2_pan", -1, 1, -0.4f, ""},
                                                         {"feedback_active", 0, 1, 0, ""}, {"feedback_delay_ms", 1, 1500, 340, ""},
                                                         {"feedback_level_db", -60, 0, -6, ""}, {"feedback_lowpass", 1, 16000, 16000, "Hz"}}},
      {"chorus", "thickens: two modulated voices", {{"voice_count", 1, 2, 2, ""}, {"dry", 0, 1, 1, ""}, {"wet", 0, 1, 0.5f, ""},
                                                    {"v1_delay_ms", 0, 50, 15, ""}, {"v1_rate_hz", 0.1f, 20, 0.8f, ""}, {"v1_depth_ms", 0, 20, 2, ""},
                                                    {"v1_level_db", -60, 24, 0, ""}, {"v1_cutoff_hz", 1, 16000, 8000, ""}, {"v1_pan", -1, 1, -0.5f, ""},
                                                    {"v2_delay_ms", 0, 50, 20, ""}, {"v2_rate_hz", 0.1f, 20, 1.2f, ""}, {"v2_depth_ms", 0, 20, 3, ""},
                                                    {"v2_level_db", -60, 24, 0, ""}, {"v2_cutoff_hz", 1, 16000, 8000, ""}, {"v2_pan", -1, 1, 0.5f, ""}}},
      {"phaser", "sweeping notches", {{"range_min_hz", 10, 10000, 440, ""}, {"range_max_hz", 10, 10000, 1600, ""}, {"rate_hz", 0.01f, 20, 0.5f, ""},
                                      {"feedback", 0.1f, 0.9f, 0.7f, ""}, {"depth", 0.1f, 4, 1, ""}}},
      {"distortion", "clip, atan, lofi, overdrive, waveshape", {{"mode", 0, 4, 0, "0 clip 1 atan 2 lofi 3 overdrive 4 waveshape"}, {"pre_gain", -60, 60, 0, "dB"},
                                                                {"keep_hf_hz", 1, 20000, 16000, ""}, {"drive", 0, 1, 0, ""}, {"post_gain", -80, 24, 0, "dB"}}},
      {"pitchshift", "pitch without changing speed", {{"pitch_scale", 0.25f, 4, 1, ""}, {"window_ms", 20, 200, 60, ""}, {"mix", 0, 1, 1, ""}}},
      {"gain", "a plain volume change", {{"volume_db", -80, 24, 0, ""}}},
  };
  return t;
}
int typeCount() { return COUNT; }
const TypeInfo& info(int type) { return types()[std::clamp(type, 0, COUNT - 1)]; }
int typeOf(const std::string& n) {
  for (int i = 0; i < COUNT; i++) if (n == types()[i].name) return i;
  if (n == "eq") return EQ6;
  if (n == "lp") return LOWPASS;
  if (n == "hp") return HIGHPASS;
  return -1;
}
int paramOf(int type, const std::string& n) {
  const auto& ps = info(type).params;
  for (size_t i = 0; i < ps.size(); i++) if (n == ps[i].name) return (int)i;
  return -1;
}

// ---- Freeverb (reverb_filter.cpp) ----------------------------------------------------------------------------------------
static const float kCombTunings[8] = {0.025306122448979593f, 0.026938775510204082f, 0.028956916099773241f, 0.03074829931972789f,
                                      0.032244897959183672f, 0.03380952380952381f, 0.035306122448979592f, 0.036666666666666667f};
static const float kAllpassTunings[4] = {0.0051020408163265302f, 0.007732426303854875f, 0.01f, 0.012607709750566893f};

void Freeverb::configure(float spreadBase) {
  extraSpreadBase = spreadBase;
  const float rate = (float)aud::SR;
  for (auto& c : comb) {
    c.extraSpreadFrames = (int)std::rint(extraSpreadBase * rate);
    int len = std::max(5, (int)std::rint(kCombTunings[&c - comb] * rate) + c.extraSpreadFrames);
    c.buffer.assign(len, 0.f);
    c.size = len;
    c.pos = 0;
  }
  for (auto& a : allpass) {
    a.extraSpreadFrames = (int)std::rint(extraSpreadBase * rate);
    int len = std::max(5, (int)std::rint(kAllpassTunings[&a - allpass] * rate) + a.extraSpreadFrames);
    a.buffer.assign(len, 0.f);
    a.size = len;
    a.pos = 0;
  }
  echo.assign((size_t)(MAX_ECHO_MS / 1000.0 * rate + 1.0), 0.f);
  echoPos = 0;
  input.assign(aud::BLOCK, 0.f);
  update();
}
void Freeverb::update() {
  const float roomScale = 0.28f, roomOffset = 0.7f;
  for (auto& c : comb) {
    c.feedback = std::clamp(roomOffset + roomSize * roomScale, roomOffset, roomOffset + roomScale);
    float auxdmp = damp / 2.f + 0.5f;   // only half the range (0.5 .. 1.0 is enough)
    auxdmp *= auxdmp;
    c.damp = std::exp(-TAU * auxdmp * 10000 / aud::SR);   // 0 .. 10 kHz
  }
}
void Freeverb::process(const float* src, float* dst, int n) {
  n = std::min(n, (int)input.size());
  const int echoSize = (int)echo.size();
  int predelayFrames = std::clamp((int)std::rint(predelay / 1000.0 * aud::SR), 10, echoSize - 1);
  for (int i = 0; i < n; i++) {
    if (echoPos >= echoSize) echoPos = 0;
    int readPos = echoPos - predelayFrames;
    while (readPos < 0) readPos += echoSize;
    float in = undenormalize(echo[readPos] * predelayFb + src[i]);
    echo[echoPos] = in;
    input[i] = in;
    dst[i] = 0;
    echoPos++;
  }
  if (hpf > 0) {
    float hpaux = std::exp(-TAU * hpf * 6000 / aud::SR);
    float a1 = (1.f + hpaux) / 2.f, a2 = -(1.f + hpaux) / 2.f, b1 = hpaux;
    for (int i = 0; i < n; i++) {
      float in = input[i];
      input[i] = in * a1 + hpfH1 * a2 + hpfH2 * b1;
      hpfH2 = input[i];
      hpfH1 = in;
    }
  }
  for (auto& c : comb) {
    int sizeLimit = c.size - (int)std::rint((float)c.extraSpreadFrames * (1.f - extraSpread));
    for (int j = 0; j < n; j++) {
      if (c.pos >= sizeLimit) c.pos = 0;
      float out = undenormalize(c.buffer[c.pos] * c.feedback);
      out = out * (1.f - c.damp) + c.dampH * c.damp;   // low-pass
      c.dampH = out;
      c.buffer[c.pos] = input[j] + out;
      dst[j] += out;
      c.pos++;
    }
  }
  const float allpassFeedback = 0.7f;
  for (auto& a : allpass) {
    int sizeLimit = a.size - (int)std::rint((float)a.extraSpreadFrames * (1.f - extraSpread));
    for (int j = 0; j < n; j++) {
      if (a.pos >= sizeLimit) a.pos = 0;
      float aux = a.buffer[a.pos];
      a.buffer[a.pos] = undenormalize(allpassFeedback * aux + dst[j]);
      dst[j] = aux - allpassFeedback * a.buffer[a.pos];
      a.pos++;
    }
  }
  const float wetScale = 0.6f;
  for (int i = 0; i < n; i++) dst[i] = dst[i] * wet * wetScale + src[i] * dry;
}

namespace {

struct ReverbFx : Fx {   // audio_effect_reverb.cpp: a Freeverb per side, the right one spread
  Freeverb r[2];
  std::vector<float> s, d;
  ReverbFx() {
    r[0].configure(0);
    r[1].configure(0.000521f);
    s.assign(aud::BLOCK, 0.f);
    d.assign(aud::BLOCK, 0.f);
  }
  void changed() override {
    for (auto& v : r) {
      v.roomSize = p[0]; v.damp = p[1]; v.extraSpread = p[2]; v.hpf = std::clamp(p[3], 0.f, 1.f); v.dry = p[4]; v.wet = p[5];
      v.predelay = p[6]; v.predelayFb = std::clamp(p[7], 0.f, 0.98f);
      v.update();
    }
  }
  void process(float* lr, int n) override {
    for (int off = 0; off < n; off += aud::BLOCK) {
      int m = std::min(aud::BLOCK, n - off);
      for (int ch = 0; ch < 2; ch++) {
        for (int j = 0; j < m; j++) s[j] = lr[2 * (off + j) + ch];
        r[ch].process(s.data(), d.data(), m);
        for (int j = 0; j < m; j++) lr[2 * (off + j) + ch] = d[j];
      }
    }
  }
};

struct EqFx : Fx {   // eq_filter.cpp + audio_effect_eq.cpp: band-pass bands summed with their gains
  struct Band { float c1 = 0, c2 = 0, c3 = 0; };
  struct Hist { float a1 = 0, a2 = 0, a3 = 0, b1 = 0, b2 = 0, b3 = 0; };
  std::vector<Band> band;
  std::vector<Hist> h[2];
  float g[24] = {};
  explicit EqFx(int nb) {
    static const double b6[] = {32, 100, 320, 1e3, 3200, 10e3};
    static const double b10[] = {31.25, 62.5, 125, 250, 500, 1e3, 2e3, 4e3, 8e3, 16e3};
    const double* f = nb == 6 ? b6 : b10;
    band.resize(nb);
    h[0].assign(nb, Hist());
    h[1].assign(nb, Hist());
    auto lg = [](double x) { return std::log(x) / std::log(2.0); };
    for (int i = 0; i < nb; i++) {
      double oct;
      if (i == 0) oct = lg(f[1]) - lg(f[0]);
      else if (i == nb - 1) oct = lg(f[i]) - lg(f[i - 1]);
      else oct = ((lg(f[i + 1]) - lg(f[i])) + (lg(f[i]) - lg(f[i - 1]))) / 2.0;
      double frqL = std::round(f[i] / std::pow(2.0, oct / 2.0));
      double sg2 = 0.5;   // SQRT12^2
      double th = 2 * M_PI * f[i] / aud::SR, thL = 2 * M_PI * frqL / aud::SR;
      auto P2 = [](double v) { return v * v; };
      double c2a = sg2 * P2(std::cos(th)) - 2.0 * sg2 * std::cos(thL) * std::cos(th) + sg2 - P2(std::sin(thL));
      double c2b = 2.0 * sg2 * P2(std::cos(thL)) + sg2 * P2(std::cos(th)) - 2.0 * sg2 * std::cos(thL) * std::cos(th) - sg2 + P2(std::sin(thL));
      double c2c = 0.25 * sg2 * P2(std::cos(th)) - 0.5 * sg2 * std::cos(thL) * std::cos(th) + 0.25 * sg2 - 0.25 * P2(std::sin(thL));
      double base = 2 * c2a, sq = c2b * c2b - 4 * c2a * c2c;
      if (base == 0 || sq < 0) continue;
      double r1 = (-c2b + std::sqrt(sq)) / base;
      band[i].c1 = (float)(2.0 * ((0.5 - r1) / 2.0));
      band[i].c2 = (float)(2.0 * r1);
      band[i].c3 = (float)(2.0 * (0.5 + r1) * std::cos(th));
    }
  }
  void changed() override { for (size_t i = 0; i < band.size(); i++) g[i] = dbToLin(p[i]); }
  void process(float* lr, int n) override {
    const int nb = (int)band.size();
    for (int i = 0; i < n; i++)
      for (int ch = 0; ch < 2; ch++) {
        float src = lr[2 * i + ch], dst = 0;
        for (int j = 0; j < nb; j++) {
          Hist& hh = h[ch][j];
          const Band& b = band[j];
          hh.a1 = src;
          hh.b1 = b.c1 * (hh.a1 - hh.a3) + b.c3 * hh.b2 - b.c2 * hh.b3;
          float out = hh.b1;
          hh.a3 = hh.a2; hh.a2 = hh.a1; hh.b3 = hh.b2; hh.b2 = undenormalize(hh.b1);
          dst += out * g[j];
        }
        lr[2 * i + ch] = dst;
      }
  }
};

struct FilterFx : Fx {   // audio_filter_sw.cpp + audio_effect_filter.cpp: RBJ biquads, 1..4 stages
  enum Mode { LP, HP, BP, NOTCH_, PEAK_, LOWSHELF_, HIGHSHELF_ };
  int mode = LP, stages = 1;
  struct C { float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; } c;
  struct H { float ha1 = 0, ha2 = 0, hb1 = 0, hb2 = 0; } h[2][4];
  explicit FilterFx(int m) : mode(m) {}
  void changed() override {
    stages = std::clamp((int)std::lround(p[3]) + 1, 1, 4);
    const double sr = aud::SR, srLimit = sr / 2 + 512;
    double cutoff = std::clamp((double)p[0], 1.0, srLimit);
    double omega = 2 * M_PI * cutoff / sr, sinv = std::sin(omega), cosv = std::cos(omega);
    double Q = p[1] <= 0 ? 0.0001 : p[1];
    if (mode == BP) Q *= 2.0;
    else if (mode == PEAK_) Q *= 3.0;
    double g = std::max(0.001, (double)p[2]);
    if (stages > 1) {
      Q = Q > 1.0 ? std::pow(Q, 1.0 / stages) : Q;
      g = std::pow(g, 1.0 / (stages + 1));
    }
    double alpha = sinv / (2 * Q), a0 = 1.0 + alpha, b0, b1, b2, a1, a2;
    switch (mode) {
      default:
      case LP: b0 = (1.0 - cosv) / 2.0; b1 = 1.0 - cosv; b2 = (1.0 - cosv) / 2.0; a1 = -2.0 * cosv; a2 = 1.0 - alpha; break;
      case HP: b0 = (1.0 + cosv) / 2.0; b1 = -(1.0 + cosv); b2 = (1.0 + cosv) / 2.0; a1 = -2.0 * cosv; a2 = 1.0 - alpha; break;
      case BP: b0 = alpha * std::sqrt(Q + 1); b1 = 0; b2 = -alpha * std::sqrt(Q + 1); a1 = -2.0 * cosv; a2 = 1.0 - alpha; break;
      case NOTCH_: b0 = 1.0; b1 = -2.0 * cosv; b2 = 1.0; a1 = -2.0 * cosv; a2 = 1.0 - alpha; break;
      case PEAK_: b0 = 1.0 + alpha * g; b1 = -2.0 * cosv; b2 = 1.0 - alpha * g; a1 = -2 * cosv; a2 = 1 - alpha / g; break;
      case LOWSHELF_: {
        double tq = std::max(0.001, std::sqrt(Q)), beta = std::sqrt(g) / tq;
        a0 = (g + 1.0) + (g - 1.0) * cosv + beta * sinv;
        b0 = g * ((g + 1.0) - (g - 1.0) * cosv + beta * sinv);
        b1 = 2.0 * g * ((g - 1.0) - (g + 1.0) * cosv);
        b2 = g * ((g + 1.0) - (g - 1.0) * cosv - beta * sinv);
        a1 = -2.0 * ((g - 1.0) + (g + 1.0) * cosv);
        a2 = ((g + 1.0) + (g - 1.0) * cosv - beta * sinv);
        break;
      }
      case HIGHSHELF_: {
        double tq = std::max(0.001, std::sqrt(Q)), beta = std::sqrt(g) / tq;
        a0 = (g + 1.0) - (g - 1.0) * cosv + beta * sinv;
        b0 = g * ((g + 1.0) + (g - 1.0) * cosv + beta * sinv);
        b1 = -2.0 * g * ((g - 1.0) + (g + 1.0) * cosv);
        b2 = g * ((g + 1.0) + (g - 1.0) * cosv - beta * sinv);
        a1 = 2.0 * ((g - 1.0) - (g + 1.0) * cosv);
        a2 = ((g + 1.0) - (g - 1.0) * cosv - beta * sinv);
        break;
      }
    }
    c.b0 = (float)(b0 / a0); c.b1 = (float)(b1 / a0); c.b2 = (float)(b2 / a0);
    c.a1 = (float)(a1 / -a0); c.a2 = (float)(a2 / -a0);
  }
  void process(float* lr, int n) override {
    for (int ch = 0; ch < 2; ch++)
      for (int s = 0; s < stages; s++) {
        H& hh = h[ch][s];
        for (int i = 0; i < n; i++) {
          float pre = lr[2 * i + ch];
          float o = pre * c.b0 + hh.hb1 * c.b1 + hh.hb2 * c.b2 + hh.ha1 * c.a1 + hh.ha2 * c.a2;
          hh.ha2 = hh.ha1; hh.hb2 = hh.hb1; hh.hb1 = pre; hh.ha1 = undenormalize(o);
          lr[2 * i + ch] = o;
        }
      }
  }
};

struct CompressorFx : Fx {   // audio_effect_compressor.cpp
  float rundb = 0, averatio = 0, runratio = 0, runmax = 0, maxover = 0;
  void process(float* lr, int n) override {
    const float sr = aud::SR, threshold = dbToLin(p[0]);
    const float ratatcoef = std::exp(-1 / (0.00001f * sr)), ratrelcoef = std::exp(-1 / (0.5f * sr));
    const float atcoef = std::exp(-1 / (p[3] / 1000000.f * sr)), relcoef = std::exp(-1 / (p[4] / 1000.f * sr));
    const float makeup = dbToLin(p[2]), mix = p[5];
    for (int i = 0; i < n; i++) {
      float peak = std::max(std::abs(lr[2 * i]), std::abs(lr[2 * i + 1]));
      float overdb = std::max(0.f, 2.08136898f * linToDb(peak / threshold));
      if (overdb - rundb > 5) averatio = 4;   // the difference is too large
      if (overdb > rundb) {
        rundb = overdb + atcoef * (rundb - overdb);
        runratio = averatio + ratatcoef * (runratio - averatio);
      } else {
        rundb = overdb + relcoef * (rundb - overdb);
        runratio = averatio + ratrelcoef * (runratio - averatio);
      }
      overdb = rundb;
      averatio = runratio;
      const float cratio = std::max(1.f, p[1]);
      const float gr = -overdb * (cratio - 1) / cratio, grv = dbToLin(gr);
      runmax = maxover + relcoef * (runmax - maxover);
      maxover = runmax;
      for (int ch = 0; ch < 2; ch++) lr[2 * i + ch] = lr[2 * i + ch] * grv * makeup * mix + lr[2 * i + ch] * (1.f - mix);
    }
  }
};

struct LimiterFx : Fx {   // audio_effect_hard_limiter.cpp: 2 ms lookahead, 20 ms sustain
  static constexpr float ATTACK = 0.002f, SUSTAIN = 0.02f;
  std::vector<float> bufL, bufR, buckets;
  int cursor = 0, bucketCursor = 0, bucketSize = 0, toStore = 0;
  float releaseFactor = 0, attackFactor = 0, gain = 1, gainTarget = 1;
  LimiterFx() {
    const float sr = aud::SR;
    bufL.assign((size_t)std::ceil(sr * ATTACK) + 1, 0.f);
    bufR = bufL;
    toStore = (int)std::ceil(sr * (ATTACK + SUSTAIN) + 1);
    bucketSize = (int)(sr * ATTACK);
    for (int i = 0; i < toStore; i += bucketSize) buckets.push_back(1.f);
  }
  void process(float* lr, int n) override {
    const float sr = aud::SR, ceiling = dbToLin(p[1]), release = std::max(0.001f, p[2]), pre = dbToLin(p[0]);
    for (int i = 0; i < n; i++) {
      float l = lr[2 * i] * pre, r = lr[2 * i + 1] * pre;
      float largest = std::max(std::abs(l), std::abs(r));
      releaseFactor = std::min(std::max(0.f, releaseFactor - 1.f / sr), release);
      if (releaseFactor > 0) gain = gainTarget + (1.f - gainTarget) * (1.f - releaseFactor / release);
      if (largest * gain > ceiling) {
        gainTarget = ceiling / largest;
        releaseFactor = release;
        attackFactor = ATTACK;
      }
      attackFactor = std::max(0.f, attackFactor - 1.f / sr);
      if (attackFactor > 0) gain = gainTarget + (gain - gainTarget) * (1.f - attackFactor / ATTACK);
      int bucket = bucketCursor / bucketSize;
      if (bucketCursor % bucketSize == 0) buckets[bucket] = 1.f;
      buckets[bucket] = std::min(buckets[bucket], gain);
      bucketCursor = (bucketCursor + 1) % toStore;
      for (float b : buckets) gain = std::min(gain, b);
      float dl = bufL[cursor], dr = bufR[cursor];
      bufL[cursor] = l;
      bufR[cursor] = r;
      cursor = (cursor + 1) % (int)bufL.size();
      lr[2 * i] = dl * gain;
      lr[2 * i + 1] = dr * gain;
    }
  }
};

struct DelayFx : Fx {   // audio_effect_delay.cpp
  std::vector<float> ring, fb;   // stereo
  u32 mask = 0, pos = 0, fbPos = 0;
  float hL = 0, hR = 0;
  DelayFx() {
    int sz = 1;
    while (sz < (int)((3000 + 100) / 1000.0 * aud::SR)) sz <<= 1;
    ring.assign((size_t)sz * 2, 0.f);
    fb.assign((size_t)sz * 2, 0.f);
    mask = (u32)sz - 1;
  }
  void process(float* lr, int n) override {
    const float sr = aud::SR, main = p[0];
    const float t1 = p[1] > 0.5f ? dbToLin(p[3]) : 0.f, t2 = p[5] > 0.5f ? dbToLin(p[7]) : 0.f;
    const u32 d1 = (u32)(p[2] / 1000.0 * sr), d2 = (u32)(p[6] / 1000.0 * sr);
    const float fbl = p[9] > 0.5f ? dbToLin(p[11]) : 0.f;
    const u32 fbd = std::max<u32>(1, std::min<u32>(mask, (u32)(p[10] / 1000.0 * sr)));
    const float t1L = t1 * std::clamp(1.f - p[4], 0.f, 1.f), t1R = t1 * std::clamp(1.f + p[4], 0.f, 1.f);
    const float t2L = t2 * std::clamp(1.f - p[8], 0.f, 1.f), t2R = t2 * std::clamp(1.f + p[8], 0.f, 1.f);
    const float lpc = std::exp(-TAU * p[12] / sr), lpic = 1.f - lpc;
    for (int i = 0; i < n; i++) {
      const float sl = lr[2 * i], sr2 = lr[2 * i + 1];
      ring[2 * (pos & mask)] = sl;
      ring[2 * (pos & mask) + 1] = sr2;
      const u32 a = (pos - d1) & mask, b = (pos - d2) & mask;
      float ol = sl * main + ring[2 * a] * t1L + ring[2 * b] * t2L + fb[2 * fbPos];
      float orr = sr2 * main + ring[2 * a + 1] * t1R + ring[2 * b + 1] * t2R + fb[2 * fbPos + 1];
      hL = undenormalize(ol * fbl * lpic + hL * lpc);
      hR = undenormalize(orr * fbl * lpic + hR * lpc);
      fb[2 * fbPos] = hL;
      fb[2 * fbPos + 1] = hR;
      lr[2 * i] = ol;
      lr[2 * i + 1] = orr;
      pos++;
      if (++fbPos >= fbd) fbPos = 0;
    }
  }
};

struct ChorusFx : Fx {   // audio_effect_chorus.cpp (two voices)
  std::vector<float> ring;   // stereo
  u32 mask = 0, pos = 0;
  double cycles[2] = {};
  float hL[2] = {}, hR[2] = {};
  std::vector<float> out;
  ChorusFx() {
    int sz = 1;
    while (sz < (int)((50 + 20 + 50) / 1000.0 * aud::SR) * 2) sz <<= 1;
    ring.assign((size_t)sz * 2, 0.f);
    mask = (u32)sz - 1;
    out.assign(aud::BLOCK * 2, 0.f);
  }
  void process(float* lr, int n) override {
    if ((int)out.size() < 2 * n) return;
    const float sr = aud::SR;
    for (int i = 0; i < n; i++) {
      ring[2 * ((pos + i) & mask)] = lr[2 * i];
      ring[2 * ((pos + i) & mask) + 1] = lr[2 * i + 1];
      out[2 * i] = lr[2 * i] * p[1];
      out[2 * i + 1] = lr[2 * i + 1] * p[1];
    }
    const int vc = std::clamp((int)std::lround(p[0]), 1, 2);
    for (int v = 0; v < vc; v++) {
      const float* q = p + 3 + v * 6;   // delay rate depth level cutoff pan
      if (q[4] <= 0) continue;
      u32 delayFrames = (u32)(q[0] / 1000.0 * sr);
      const float maxDepth = q[2] / 1000.f * sr;
      if ((u32)maxDepth + 10 > delayFrames) delayFrames = (u32)maxDepth + 10;
      float c1 = 1, c2 = 0;
      if (q[4] < 16000) { float aux = std::exp(-TAU * q[4] / sr); c1 = 1 - aux; c2 = aux; }
      const float vol = p[2] * dbToLin(q[3]), vL = vol * std::clamp(1.f - q[5], 0.f, 1.f), vR = vol * std::clamp(1.f + q[5], 0.f, 1.f);
      const double inc = q[1] / sr;
      double ph = cycles[v];
      for (int i = 0; i < n; i++) {
        float wave = (float)std::sin(ph * TAU) * maxDepth;
        int wf = (int)std::floor(wave);
        float frac = wave - (float)wf;
        u32 src = (pos + i - delayFrames - (u32)wf) & mask, nxt = (src - 1) & mask;
        float l = ring[2 * src] + (ring[2 * nxt] - ring[2 * src]) * frac;
        float r = ring[2 * src + 1] + (ring[2 * nxt + 1] - ring[2 * src + 1]) * frac;
        l = l * c1 + hL[v] * c2; hL[v] = undenormalize(l);
        r = r * c1 + hR[v] * c2; hR[v] = undenormalize(r);
        out[2 * i] += l * vL;
        out[2 * i + 1] += r * vR;
        ph += inc;
        if (ph >= 1) ph -= 1;
      }
      cycles[v] = ph;
    }
    pos += (u32)n;
    std::copy(out.begin(), out.begin() + 2 * n, lr);
  }
};

struct PhaserFx : Fx {   // audio_effect_phaser.cpp
  struct AP { float a = 0, h = 0; float update(float s) { float y = s * -a + h; h = undenormalize(y * a + s); return y; } } ap[2][6];
  float phase = 0, hh[2] = {};
  void process(float* lr, int n) override {
    const float sr = aud::SR, dmin = p[0] / (sr / 2), dmax = p[1] / (sr / 2), inc = TAU * (p[2] / sr);
    for (int i = 0; i < n; i++) {
      phase += inc;
      while (phase >= TAU) phase -= TAU;
      const float d = dmin + (dmax - dmin) * ((std::sin(phase) + 1.f) / 2.f), a = (1.f - d) / (1.f + d);
      for (int ch = 0; ch < 2; ch++) {
        for (auto& x : ap[ch]) x.a = a;
        float y = lr[2 * i + ch] + hh[ch] * p[3];
        for (int k = 5; k >= 0; k--) y = ap[ch][k].update(y);
        hh[ch] = y;
        lr[2 * i + ch] += y * p[4];
      }
    }
  }
};

struct DistortionFx : Fx {   // audio_effect_distortion.cpp
  float h[2] = {};
  void process(float* lr, int n) override {
    const float lpc = std::exp(-TAU * p[2] / aud::SR), lpic = 1.f - lpc, drive = std::clamp(p[3], 0.f, 1.f);
    const float pre = dbToLin(p[1]), post = dbToLin(p[4]);
    const float atanMult = std::pow(10.f, drive * drive * 3.f) - 1.f + 0.001f, atanDiv = 1.f / (std::atan(atanMult) * (1.f + drive * 8));
    const float lofiMult = std::pow(2.f, 2.f + (1.f - drive) * 14);
    const int mode = std::clamp((int)std::lround(p[0]), 0, 4);
    for (int i = 0; i < n * 2; i++) {
      float out = undenormalize(lr[i] * lpic + lpc * h[i & 1]);
      h[i & 1] = out;
      float a = out, ha = lr[i] - out;   // the highs kept aside
      a *= pre;
      switch (mode) {
        case 0: a = std::clamp(std::pow(std::abs(a), 1.0001f - drive) * (a < 0 ? -1.f : 1.f), -1.f, 1.f); break;
        case 1: a = std::atan(a * atanMult) * atanDiv; break;
        case 2: a = std::floor(a * lofiMult + 0.5f) / lofiMult; break;
        case 3: {
          const double x = a * 0.686306, z = 1 + std::exp(std::sqrt(std::abs(x)) * -0.75);
          a = (float)((std::exp(x) - std::exp(-x * z)) / (std::exp(x) + std::exp(-x)));
          break;
        }
        case 4: { float k = 2 * drive / (1.00001f - drive); a = (1.f + k) * a / (1.f + k * std::abs(a)); break; }
      }
      lr[i] = a * post + ha;
    }
  }
};

// our own pitch shifter: two read taps sweep a delay line at (1 - scale) samples a sample, each faded in and out by
// a raised cosine, half a window apart, so one is always whole while the other jumps back
struct PitchFx : Fx {
  std::vector<float> ring;   // stereo
  u32 mask = 0, pos = 0;
  float ph = 0;
  PitchFx() {
    int sz = 1;
    while (sz < (int)(0.25 * aud::SR)) sz <<= 1;
    ring.assign((size_t)sz * 2, 0.f);
    mask = (u32)sz - 1;
  }
  void process(float* lr, int n) override {
    const float scale = std::clamp(p[0], 0.25f, 4.f), win = std::clamp(p[1], 20.f, 200.f) / 1000.f * aud::SR, mix = p[2];
    const float step = (1.f - scale) / win;
    for (int i = 0; i < n; i++) {
      ring[2 * (pos & mask)] = lr[2 * i];
      ring[2 * (pos & mask) + 1] = lr[2 * i + 1];
      ph += step;
      ph -= std::floor(ph);
      float out[2] = {0, 0};
      for (int k = 0; k < 2; k++) {
        float x = ph + 0.5f * k;
        x -= std::floor(x);
        const float d = 2 + x * win, w = 0.5f - 0.5f * std::cos(TAU * x);
        const float rp = (float)pos - d;
        const float fl = std::floor(rp), fr = rp - fl;
        const u32 a = (u32)(i64)fl & mask, b = (a + 1) & mask;
        for (int ch = 0; ch < 2; ch++) out[ch] += w * (ring[2 * a + ch] + (ring[2 * b + ch] - ring[2 * a + ch]) * fr);
      }
      for (int ch = 0; ch < 2; ch++) lr[2 * i + ch] = lr[2 * i + ch] * (1 - mix) + out[ch] * mix;
      pos++;
    }
  }
};

struct GainFx : Fx {   // audio_effect_amplify.cpp
  void process(float* lr, int n) override {
    const float g = dbToLin(p[0]);
    for (int i = 0; i < 2 * n; i++) lr[i] *= g;
  }
};

}  // namespace

std::unique_ptr<Fx> make(int type) {
  std::unique_ptr<Fx> f;
  switch (type) {
    case REVERB: f = std::make_unique<ReverbFx>(); break;
    case EQ6: f = std::make_unique<EqFx>(6); break;
    case EQ10: f = std::make_unique<EqFx>(10); break;
    case LOWPASS: f = std::make_unique<FilterFx>(FilterFx::LP); break;
    case HIGHPASS: f = std::make_unique<FilterFx>(FilterFx::HP); break;
    case BANDPASS: f = std::make_unique<FilterFx>(FilterFx::BP); break;
    case NOTCH: f = std::make_unique<FilterFx>(FilterFx::NOTCH_); break;
    case LOWSHELF: f = std::make_unique<FilterFx>(FilterFx::LOWSHELF_); break;
    case HIGHSHELF: f = std::make_unique<FilterFx>(FilterFx::HIGHSHELF_); break;
    case PEAK: f = std::make_unique<FilterFx>(FilterFx::PEAK_); break;
    case COMPRESSOR: f = std::make_unique<CompressorFx>(); break;
    case LIMITER: f = std::make_unique<LimiterFx>(); break;
    case DELAY: f = std::make_unique<DelayFx>(); break;
    case CHORUS: f = std::make_unique<ChorusFx>(); break;
    case PHASER: f = std::make_unique<PhaserFx>(); break;
    case DISTORTION: f = std::make_unique<DistortionFx>(); break;
    case PITCHSHIFT: f = std::make_unique<PitchFx>(); break;
    case GAIN: f = std::make_unique<GainFx>(); break;
    default: return nullptr;
  }
  f->type = type;
  const auto& ps = info(type).params;
  for (size_t i = 0; i < ps.size() && i < 24; i++) f->p[i] = ps[i].def;
  f->changed();
  return f;
}
std::unique_ptr<Fx> make(const std::string& type, const json& params) {
  int t = typeOf(type);
  if (t < 0) return nullptr;
  auto f = make(t);
  if (params.is_object())
    for (auto& [k, v] : params.items()) {
      int pi = paramOf(t, k);
      if (pi >= 0 && v.is_number()) f->p[pi] = v.get<float>();
    }
  f->changed();
  return f;
}

std::shared_ptr<Chain> parseChain(const std::string& spec, std::string* err) {
  auto ch = std::make_shared<Chain>();
  size_t a = 0;
  while (a <= spec.size()) {
    size_t b = spec.find('|', a);
    std::string part = spec.substr(a, b == std::string::npos ? std::string::npos : b - a);
    std::vector<std::string> w;
    for (size_t i = 0; i < part.size();) {
      while (i < part.size() && std::isspace((unsigned char)part[i])) i++;
      size_t j = i;
      while (j < part.size() && !std::isspace((unsigned char)part[j])) j++;
      if (j > i) w.push_back(part.substr(i, j - i));
      i = j;
    }
    if (!w.empty()) {
      json params = json::object();
      for (size_t i = 1; i < w.size(); i++) {
        size_t eq = w[i].find('=');
        if (eq != std::string::npos) params[w[i].substr(0, eq)] = std::strtof(w[i].c_str() + eq + 1, nullptr);
      }
      auto f = make(w[0], params);
      if (!f) {
        if (err) *err = "unknown effect '" + w[0] + "'";
        return nullptr;
      }
      ch->fx.push_back(std::move(f));
    }
    if (b == std::string::npos) break;
    a = b + 1;
  }
  return ch;
}

}  // namespace afx

// ---- the environment's reverb (audio thread) ------------------------------------------------------------------------------
namespace aud {

EnvDsp::EnvDsp() {
  late[0].configure(0);
  late[1].configure(0.000521f);
  for (auto& l : late) { l.dry = 0; l.predelayFb = 0.12f; }
  erBuf.assign((size_t)(0.5 * SR), 0.f);
  for (auto* v : {&srcL, &srcR, &dstL, &dstR}) v->assign(BLOCK, 0.f);
  cur = want;
}

void EnvDsp::process(const float* send, float* wet, int n) {
  const float k = 1.f - std::exp(-(float)n / (0.35f * SR)), kd = 1.f - std::exp(-(float)n / (1.2f * SR));
  auto ease = [&](float& c, float w, float kk) { c += (w - c) * kk; };
  ease(cur.roomSize, want.roomSize, k); ease(cur.damp, want.damp, k); ease(cur.wet, want.wet, k);
  ease(cur.predelayMs, want.predelayMs, k); ease(cur.hpf, want.hpf, k); ease(cur.spread, want.spread, k);
  const int taps = std::min(want.taps, MAX_TAPS);
  for (int t = 0; t < MAX_TAPS; t++) {
    bool on = t < taps;
    ease(cur.tapL[t], on ? want.tapL[t] : 0.f, k);
    ease(cur.tapR[t], on ? want.tapR[t] : 0.f, k);
    if (on) { if (cur.tapDelay[t] <= 0) cur.tapDelay[t] = want.tapDelay[t]; else ease(cur.tapDelay[t], want.tapDelay[t], kd); }
  }
  for (auto& l : late) {
    l.roomSize = cur.roomSize; l.damp = cur.damp; l.wet = cur.wet; l.predelay = std::max(1.f, cur.predelayMs);
    l.hpf = std::clamp(cur.hpf, 0.f, 1.f); l.extraSpread = cur.spread;
    l.update();
  }
  const int E = (int)erBuf.size();
  for (int i = 0; i < n; i++) {
    const float m = 0.5f * (send[2 * i] + send[2 * i + 1]);
    erBuf[erPos] = m;
    float el = 0, er = 0;
    for (int t = 0; t < MAX_TAPS; t++) {
      if (cur.tapL[t] < 1e-5f && cur.tapR[t] < 1e-5f) continue;
      float d = std::clamp(cur.tapDelay[t] * SR, 1.f, (float)E - 2);
      int di = (int)d;
      float fr = d - di;
      int a = erPos - di, b = a - 1;
      if (a < 0) a += E;
      if (b < 0) b += E;
      float x = erBuf[a] + (erBuf[b] - erBuf[a]) * fr;
      el += x * cur.tapL[t];
      er += x * cur.tapR[t];
    }
    if (++erPos >= E) erPos = 0;
    srcL[i] = send[2 * i] + el * 0.5f;
    srcR[i] = send[2 * i + 1] + er * 0.5f;
    wet[2 * i] = el;
    wet[2 * i + 1] = er;
  }
  late[0].process(srcL.data(), dstL.data(), n);
  late[1].process(srcR.data(), dstR.data(), n);
  for (int i = 0; i < n; i++) {
    wet[2 * i] += dstL[i];
    wet[2 * i + 1] += dstR[i];
  }
}

void EnvDsp::world(float* lr, int n) {
  const float target = want.worldLp > 0 ? want.worldLp : 20000.f;
  if (wlHz <= 0) wlHz = 20000;
  wlHz *= std::pow(target / wlHz, 1.f - std::exp(-(float)n / (0.25f * SR)));
  if (wlHz > 17500 && target >= 20000) { wlHz = 20000; return; }
  for (auto& ch : wl) for (auto& b : ch) b.set('l', wlHz, 0.9);
  for (int i = 0; i < n; i++)
    for (int c = 0; c < 2; c++) lr[2 * i + c] = wl[c][1].run(wl[c][0].run(lr[2 * i + c]));
}

// ---- bus chains (game thread) ------------------------------------------------------------------------------------------
void fxCollectTrash() {
  afx::Fx* f;
  while (A && A->mx->trash.pop(f)) delete f;
}

}  // namespace aud

using namespace aud;

namespace audio {

static bool busOk(AudioBus b) { return A && (int)b < NB; }

int busFxAdd(AudioBus b, const std::string& type, const json& params) {
  if (!busOk(b) || (int)A->busFx[(int)b].size() >= MAX_BUS_FX) return -1;
  auto f = afx::make(type, params);
  if (!f) return -1;
  BusFxState s;
  s.type = afx::info(f->type).name;
  s.p.assign(f->p, f->p + afx::info(f->type).params.size());
  auto& v = A->busFx[(int)b];
  Cmd c;
  c.t = Cmd::FxSlot;
  c.bus = (u8)b;
  c.slot = (u8)v.size();
  c.fx = f.release();
  if (!A->send(c)) { delete c.fx; return -1; }
  v.push_back(s);
  return (int)v.size() - 1;
}
bool busFxSet(AudioBus b, int slot, const std::string& param, float val) {
  if (!busOk(b) || slot < 0 || slot >= (int)A->busFx[(int)b].size()) return false;
  BusFxState& s = A->busFx[(int)b][slot];
  int t = afx::typeOf(s.type), pi = afx::paramOf(t, param);
  if (pi < 0) return false;
  const auto& pinfo = afx::info(t).params[pi];
  val = std::clamp(val, pinfo.min, pinfo.max);
  s.p[pi] = val;
  Cmd c;
  c.t = Cmd::FxParam;
  c.bus = (u8)b;
  c.slot = (u8)slot;
  c.param = (u8)pi;
  c.value = val;
  return A->send(c);
}
bool busFxBypass(AudioBus b, int slot, bool by) {
  if (!busOk(b) || slot < 0 || slot >= (int)A->busFx[(int)b].size()) return false;
  A->busFx[(int)b][slot].bypass = by;
  Cmd c;
  c.t = Cmd::FxBypass;
  c.bus = (u8)b;
  c.slot = (u8)slot;
  c.value = by ? 1.f : 0.f;
  return A->send(c);
}
void busFxRemove(AudioBus b, int slot) {
  if (!busOk(b) || slot < 0 || slot >= (int)A->busFx[(int)b].size()) return;
  Cmd c;
  c.t = Cmd::FxSlot;
  c.bus = (u8)b;
  c.slot = (u8)slot;
  c.fx = nullptr;
  c.param = 1;   // remove and close the gap
  if (A->send(c)) A->busFx[(int)b].erase(A->busFx[(int)b].begin() + slot);
}
void busFxClear(AudioBus b) {
  if (!busOk(b)) return;
  while (!A->busFx[(int)b].empty()) busFxRemove(b, (int)A->busFx[(int)b].size() - 1);
}
json busFx(AudioBus b) {
  json a = json::array();
  if (!busOk(b)) return a;
  for (auto& s : A->busFx[(int)b]) {
    int t = afx::typeOf(s.type);
    json p = json::object();
    const auto& ps = afx::info(t).params;
    for (size_t i = 0; i < ps.size() && i < s.p.size(); i++) p[ps[i].name] = s.p[i];
    a.push_back({{"type", s.type}, {"bypass", s.bypass}, {"params", p}});
  }
  return a;
}
json fxTypes() {
  json j = json::object();
  for (int t = 0; t < afx::typeCount(); t++) {
    json ps = json::array();
    for (auto& p : afx::info(t).params) ps.push_back({{"name", p.name}, {"min", p.min}, {"max", p.max}, {"default", p.def}, {"tip", p.tip}});
    j[afx::info(t).name] = {{"tip", afx::info(t).tip}, {"params", ps}};
  }
  return j;
}
bool busFxLoad(const json& j) {
  if (!A || !j.is_object()) return false;
  for (int b = 1; b < NB; b++) busFxClear((AudioBus)b);
  busFxClear(AudioBus::Master);
  for (auto& [name, list] : j.items()) {
    AudioBus b = audioBusOf(name);
    if (audioBusName(b) != name || !list.is_array()) continue;
    for (auto& e : list) {
      if (!e.is_object()) continue;
      int slot = busFxAdd(b, e.value("type", ""), e.value("params", json::object()));
      if (slot >= 0 && e.value("bypass", false)) busFxBypass(b, slot, true);
    }
  }
  return true;
}
json busFxSave() {
  json j = json::object();
  for (int b = 0; b < NB; b++) if (A && !A->busFx[b].empty()) j[audioBusName((AudioBus)b)] = busFx((AudioBus)b);
  return j;
}
bool busFxSaveFile() {
  if (!A) return false;
  std::string path = paths::project().empty() ? paths::data("audio/buses.json") : paths::projectFile("data/audio/buses.json");
  bool ok = writeFile(path, busFxSave().dump(2));
  KLOG("audio: bus effects %s %s", ok ? "saved to" : "NOT saved to", path.c_str());
  return ok;
}

}  // namespace audio

namespace aud {

void fxLoadDefaults() {
  json j;
  std::string pf = paths::project().empty() ? "" : paths::projectFile("data/audio/buses.json");
  if ((!pf.empty() && loadJson(pf, j)) || loadJson(paths::data("audio/buses.json"), j)) audio::busFxLoad(j);
}

// ---- the panel's Effects section ---------------------------------------------------------------------------------------------
void fxDrawPanel() {
  static int addType[NB] = {};
  for (int b = 0; b < NB; b++) {
    ImGui::PushID(b + 100);
    auto& v = A->busFx[b];
    std::string head = strf("%s  (%d)###fxbus%d", audioBusName((AudioBus)b), (int)v.size(), b);
    if (ImGui::TreeNode(head.c_str())) {
      int remove = -1;
      for (int s = 0; s < (int)v.size(); s++) {
        ImGui::PushID(s);
        BusFxState& st = v[s];
        int t = afx::typeOf(st.type);
        bool on = !st.bypass;
        if (ImGui::Checkbox("##on", &on)) audio::busFxBypass((AudioBus)b, s, !on);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("on / bypassed");
        ImGui::SameLine();
        bool open = ImGui::TreeNode(st.type.c_str());
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 10);
        if (ImGui::SmallButton("x")) remove = s;
        if (open) {
          const auto& ps = afx::info(t).params;
          for (size_t i = 0; i < ps.size() && i < st.p.size(); i++) {
            float x = st.p[i];
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
            bool log = ps[i].max / std::max(1e-3f, ps[i].min) > 100 && ps[i].min > 0;
            if (ImGui::SliderFloat(ps[i].name, &x, ps[i].min, ps[i].max, "%.3g", log ? ImGuiSliderFlags_Logarithmic : 0))
              audio::busFxSet((AudioBus)b, s, ps[i].name, x);
            if (ps[i].tip[0] && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", ps[i].tip);
          }
          ImGui::TreePop();
        }
        ImGui::PopID();
      }
      if (remove >= 0) audio::busFxRemove((AudioBus)b, remove);
      ImGui::SetNextItemWidth(130);
      ImGui::Combo("##add", &addType[b], [](void*, int i) { return afx::info(i).name; }, nullptr, afx::typeCount());
      ImGui::SameLine();
      if (ImGui::Button("Add effect")) audio::busFxAdd((AudioBus)b, afx::info(addType[b]).name);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", afx::info(addType[b]).tip);
      ImGui::TreePop();
    }
    ImGui::PopID();
  }
  if (ImGui::Button("Save to project")) audio::busFxSaveFile();
  ImGui::SameLine();
  if (ImGui::Button("Reload")) fxLoadDefaults();
  ImGui::SameLine();
  ImGui::TextDisabled("data/audio/buses.json");
}

}  // namespace aud
}  // namespace kosmos
