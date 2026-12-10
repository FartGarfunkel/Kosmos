// music.cpp: see music.h. The instruments and the composer (piece1..4, the battle) are ported line by line from
// DokuQuest's audio/music.cpp (the owner's own); the director is new: a mood, a seed, two decks that crossfade.
#include "music.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>

namespace kosmos::snd {

static constexpr double DPI = 3.14159265358979323846;
static double hz(double m) { return 440.0 * std::pow(2.0, (m - 69) / 12.0); }
// a deck's gain as heard: its linear ramp on a quarter sine (two decks crossing keep the power even)
static float deckCurve(float x) { return x <= 0 ? 0.f : x >= 1 ? x : (float)std::sin(x * DPI / 2); }

static const char* kInsNames[MI_COUNT] = {"piano", "pad", "bell", "drone", "harp", "flute", "strings", "choir", "horn", "brass", "marimba",
  "kalimba", "musicbox", "celesta", "pluck", "clarinet", "cello", "taiko", "timpani", "snare", "hand", "frame", "shaker", "cymbal",
  "dulcimer", "bass", "ubass", "guitar", "bombard", "tremolo", "mandolin", "dulcbow", "bandora", "sawfiddle", "fiddle", "strumbo",
  "zeppelin", "kazoo", "gurdy", "dronelow", "mezzo"};
int musicInsOf(const std::string& n) {
  for (int i = 0; i < MI_COUNT; i++) if (n == kInsNames[i]) return i;
  return MI_PIANO;
}
const char* musicInsName(int i) { return i >= 0 && i < MI_COUNT ? kInsNames[i] : ""; }

// ==== the synth (audio thread) ========================================================================================
// One note: up to 6 oscillators (each with its frequency ramp, detune, vibrato and gain ramp) into an optional filter (or
// the choir's three vowel bands), a gain ramp, and an optional burst of filtered noise beside it.
struct MV {
  int deck = 0, layer = 0;
  double t0 = 0, end = 0;
  struct O { Osc o; Param f; float cents = 0, mul = 1, vibRate = 0; Param vib; bool hasVib = false; Param pg; bool hasPg = false; double stop = 1e9; } o[6];
  int no = 0;
  Param g;
  int filt = 0;   // 0 none, 1 biquad, 2 choir formants
  const char* ftype = "lowpass";
  Param ff;
  float fq = 1;
  Biquad bq, fm[3];
  bool noise = false;
  Param ng;
  Biquad nb;
  double nEnd = 0;
  Rng nr{1};
};

struct MusicSynth::Impl {
  std::vector<MusicCmd> waiting;
  std::vector<MV> voices;
  float deck[NDECK] = {1, 0, 1, 0}, deckT[NDECK] = {1, 0, 1, 0}, deckStep[NDECK] = {}, deckHeard[NDECK] = {1, 0, 1, 0};
  float lay[NLAYER] = {1, 1, 0, 0}, layT[NLAYER] = {1, 1, 0, 0}, layStep[NLAYER] = {};
  MusicCmd pending[32];   // deck changes asked for a later time (a cut on the bar)
  int npending = 0;
  void deckCmd(const MusicCmd& c);
  Biquad tone;
  Reverb verb;
  float comp = 1, wet = 0.5f, wetT = 0.5f, width = 0.4f, widthT = 0.4f;
  u32 seed = 1;
  std::atomic<int> count{0};   // voices sounding (read by other threads)
  std::vector<float> mono[NDECK];
  void build(const MusicCmd& c, MV& v);
};

MusicSynth::MusicSynth() : m(std::make_unique<Impl>()) {
  m->tone.setWA("lowpass", 6500, 1);
  m->verb.init(2.4f, 0.3f);
  m->verb.width = 0.4f;
  m->voices.reserve(192);
  m->waiting.reserve(2048);
  for (auto& b : m->mono) b.reserve(8192);
}
MusicSynth::~MusicSynth() = default;
int MusicSynth::voices() const { return m->count.load(std::memory_order_relaxed); }

void MusicSynth::Impl::deckCmd(const MusicCmd& c) {
  int b = std::clamp((int)c.deck, 0, NDECK - 1);
  deckT[b] = c.a;
  if (c.b <= 0) { deck[b] = c.a; deckStep[b] = 0; deckHeard[b] = deckCurve(c.a); }
  else deckStep[b] = std::abs(c.a - deck[b]) / (c.b * SR);
}
void MusicSynth::command(const MusicCmd& c) {
  if (c.t == MusicCmd::Note) { if (m->waiting.size() < 2000) m->waiting.push_back(c); }
  else if (c.t == MusicCmd::Hall) { m->wetT = std::clamp(c.a, 0.f, 1.2f); m->widthT = std::clamp(c.b, 0.f, 1.f); }
  else if (c.t == MusicCmd::Deck) {
    if (c.at > 0 && m->npending < 32) m->pending[m->npending++] = c;
    else m->deckCmd(c);
  } else if (c.t == MusicCmd::Clear) {
    std::erase_if(m->waiting, [&](const MusicCmd& n) { return n.deck == c.deck; });
    std::erase_if(m->voices, [&](const MV& v) { return v.deck == c.deck; });
    for (int i = 0; i < m->npending;) if (m->pending[i].deck == c.deck) m->pending[i] = m->pending[--m->npending]; else i++;
  } else if (c.t == MusicCmd::ClearAfter) {   // the notes of a deck from a time on (a piece cut on the bar)
    std::erase_if(m->waiting, [&](const MusicCmd& n) { return n.deck == c.deck && n.at >= c.at - 0.001; });
  } else if (c.t == MusicCmd::Layer) {
    int l = std::clamp((int)c.layer, 0, NLAYER - 1);
    m->layT[l] = std::clamp(c.a, 0.f, 1.f);
    m->layStep[l] = c.b <= 0 ? 1.f : std::abs(m->layT[l] - m->lay[l]) / (c.b * SR);
  }
}

void MusicSynth::Impl::build(const MusicCmd& c, MV& v) {
  double mm = c.a, d = c.b, vel = c.c, f = hz(mm);
  v.deck = c.deck;
  v.layer = std::min<int>(c.layer, NLAYER - 1);
  v.t0 = c.at;
  v.nr = Rng(++seed * 2654435761u);
  auto osc = [&](int type, double fr, double stop, float cents = 0, float mul = 1) -> MV::O& {
    MV::O& o = v.o[std::min(v.no++, 5)];
    o.o.type = type; o.f.init = (float)fr; o.f.set((float)fr, 0); o.cents = cents; o.mul = mul; o.stop = stop; o.o.ph = 0;
    return o;
  };
  auto vib = [&](MV::O& o, double rate, double depth, double delay) { o.hasVib = true; o.vibRate = (float)rate; o.vib.set(0, 0); o.vib.lin((float)depth, delay + 0.3); };
  auto filter = [&](const char* type, float q) { v.filt = 1; v.ftype = type; v.fq = q; };
  auto noise = [&](double dur, const char* type, double nf, double q, double gain, double att = 0.002) {
    v.noise = true; v.nb.setWA(type, nf, q); v.ng.set(0.0001f, 0); v.ng.lin((float)gain, att); v.ng.exp(0.0001f, dur); v.nEnd = dur + 0.05;
  };
  auto bar = [&](double m2, std::initializer_list<std::array<double, 3>> parts, double dec, double lvl) {
    double ff = hz(m2);
    v.g.set(0.0001f, 0); v.g.exp((float)(lvl * vel), 0.003); v.g.exp(0.0001f, dec);
    for (auto& p : parts) {
      if (ff * p[0] > 10000 || v.no >= 5) continue;
      auto& o = osc(0, ff * p[0], dec + 0.05);
      o.hasPg = true; o.pg.set((float)p[1], 0); o.pg.exp(0.0001f, dec * p[2]);
    }
    v.end = dec + 0.05;
  };
  auto strings = [&](double m2, double dd, double vv) {
    double ff = hz(m2);
    bool sh = dd < 0.35;
    double att = sh ? 0.02 : std::min(0.5, dd * 0.25), len = std::max(0.12, dd);
    filter("lowpass", 0.6f); v.ff.set(sh ? 2600 : 1700, 0);
    v.g.set(0.0001f, 0); v.g.lin((float)(0.022 * vv), att); v.g.set((float)(0.022 * vv), len); v.g.lin(0.0001f, len + (sh ? 0.08 : 0.5));
    v.end = len + (sh ? 0.12 : 0.6);
    for (float det : {-8.f, 0.f, 7.f}) { auto& o = osc(2, ff, v.end, det); if (!sh) vib(o, 5 + det * 0.03, ff * 0.004, 0.3); }
  };
  switch (c.ins) {
    case MI_PIANO: {   // slightly stretched partials fading at their own rates, a felt-hammer start
      double decay = std::clamp(2.8 - (mm - 48) * 0.035, 0.7, 3.2), len = std::max(d, 0.4) + decay;
      v.g.set(0.0001f, 0); v.g.exp((float)(0.16 * vel), 0.006); v.g.exp((float)(0.06 * vel), 0.25); v.g.exp(0.0001f, len);
      const double parts[5][2] = {{1, 1}, {2.003, 0.42}, {3.009, 0.18}, {4.02, 0.08}, {5.04, 0.04}};
      for (auto& p : parts) {
        if (f * p[0] > 9000) continue;
        auto& o = osc(0, f * p[0], len + 0.05);
        o.hasPg = true; o.pg.set((float)p[1], 0); o.pg.exp((float)(p[1] * 0.05 + 0.0001), len / (p[0] * 0.8));
      }
      v.end = len + 0.05; break;
    }
    case MI_PAD: {     // detuned saws through a slowly opening filter
      filter("lowpass", 0.5f); v.ff.set(400, 0); v.ff.lin((float)(900 + vel * 600), d * 0.5); v.ff.lin(500, d);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.022 * vel), std::min(2.5, d * 0.4)); v.g.set((float)(0.022 * vel), d * 0.7); v.g.lin(0.0001f, d + 1.5);
      osc(2, f, d + 1.6, -3); osc(2, f, d + 1.6, 2); osc(0, f / 2, d + 1.6, 0, 1.4f);
      v.end = d + 1.6; break;
    }
    case MI_BELL: {
      v.g.set(1, 0);
      const double parts[3][3] = {{1, 0.06, 2.2}, {2.76, 0.025, 1.1}, {5.4, 0.012, 0.6}};
      for (auto& p : parts) { auto& o = osc(0, f * p[0], p[2] + 0.05); o.hasPg = true; o.pg.set(0.0001f, 0); o.pg.exp((float)(p[1] * vel), 0.004); o.pg.exp(0.0001f, p[2]); }
      v.end = 2.25; break;
    }
    case MI_DRONE: {
      filter("lowpass", 1); v.ff.set(260, 0);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.03 * vel), 4); v.g.set((float)(0.03 * vel), d - 4); v.g.lin(0.0001f, d);
      osc(3, f, d + 0.1, 0); osc(3, f * 1.5, d + 0.1, 4); osc(3, f * 2, d + 0.1, -3);
      v.end = d + 0.1; break;
    }
    case MI_HARP: {    // bright when plucked, mellowing as it rings
      double dec = std::clamp(2.6 - (mm - 48) * 0.03, 0.9, 3.0);
      filter("lowpass", 1); v.ff.set(5200, 0); v.ff.exp(900, dec * 0.6);
      v.g.set(0.0001f, 0); v.g.exp((float)(0.11 * vel), 0.004); v.g.exp(0.0001f, dec);
      osc(3, f, dec + 0.05); osc(0, f * 2, dec * 0.5, 3);
      v.end = dec + 0.05; break;
    }
    case MI_FLUTE: {   // breathy, with a slow vibrato
      double len = std::max(0.25, d);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.06 * vel), 0.07); v.g.set((float)(0.055 * vel), len * 0.85); v.g.lin(0.0001f, len + 0.25);
      auto& a = osc(0, f, len + 0.3); vib(a, 5.2, f * 0.006, 0.2);
      auto& b = osc(3, f, len + 0.3, 0, 0.15f); vib(b, 5.2, f * 0.006, 0.2);
      noise(std::min(len, 0.4) + 0.2, "bandpass", f * 2, 1.4, 0.012 * vel, 0.05);
      v.end = len + 0.3; break;
    }
    case MI_STRINGS: strings(mm, d, vel); break;
    case MI_CELLO: strings(mm - 12, d, vel * 1.5); break;
    case MI_CHOIR: {   // saws singing "ah" through vowel resonances
      double len = std::max(0.6, d);
      v.filt = 2; v.fm[0].setWA("bandpass", 730, 9); v.fm[1].setWA("bandpass", 1090, 10); v.fm[2].setWA("bandpass", 2440, 12);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.05 * vel), std::min(0.8, len * 0.4)); v.g.set((float)(0.05 * vel), len); v.g.lin(0.0001f, len + 1.2);
      v.end = len + 1.3;
      for (float det : {-10.f, 9.f}) { auto& o = osc(2, f, v.end, det); vib(o, 4.6 + det * 0.02, f * 0.005, 0.4); }
      break;
    }
    case MI_HORN: {
      double len = std::max(0.3, d);
      filter("lowpass", 1); v.ff.set(350, 0); v.ff.lin(1500, 0.15); v.ff.lin(1100, len);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.05 * vel), 0.1); v.g.set((float)(0.045 * vel), len); v.g.lin(0.0001f, len + 0.35);
      v.end = len + 0.4; osc(2, f, v.end, -4); osc(2, f, v.end, 5); osc(0, f / 2, v.end);
      break;
    }
    case MI_BRASS: {
      double len = std::max(0.15, d);
      filter("lowpass", 1.2f); v.ff.set(500, 0); v.ff.lin(3400, 0.05); v.ff.exp(1500, len);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.05 * vel), 0.03); v.g.exp((float)(0.03 * vel), len); v.g.lin(0.0001f, len + 0.2);
      v.end = len + 0.25; osc(2, f, v.end, -6); osc(2, f, v.end, 6);
      break;
    }
    case MI_MARIMBA: bar(mm, {{{1, 1, 1}}, {{3.93, 0.35, 0.12}}, {{9.2, 0.08, 0.05}}}, 0.75, 0.16); break;
    case MI_KALIMBA: bar(mm, {{{1, 1, 1}}, {{5.4, 0.25, 0.1}}, {{2, 0.12, 0.4}}}, 1.1, 0.13); break;
    case MI_MUSICBOX: bar(mm + 12, {{{1, 1, 1}}, {{2.98, 0.3, 0.25}}, {{5.9, 0.1, 0.1}}}, 1.3, 0.07); break;
    case MI_CELESTA: bar(mm + 12, {{{1, 1, 1}}, {{4, 0.2, 0.2}}, {{2, 0.15, 0.5}}}, 1.6, 0.06); break;
    case MI_PLUCK: {   // an oud / lute: bright, then quickly dark
      double dec = std::clamp(1.6 - (mm - 48) * 0.02, 0.6, 1.8);
      filter("lowpass", 2); v.ff.set(3800, 0); v.ff.exp(500, 0.35);
      v.g.set(0.0001f, 0); v.g.exp((float)(0.075 * vel), 0.003); v.g.exp(0.0001f, dec);
      osc(2, f, dec + 0.05); osc(2, f, dec + 0.05, 9); v.end = dec + 0.05; break;
    }
    case MI_CLARINET: {
      double len = std::max(0.25, d);
      filter("lowpass", 1); v.ff.set(1300, 0);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.035 * vel), 0.06); v.g.set((float)(0.032 * vel), len); v.g.lin(0.0001f, len + 0.2);
      auto& o = osc(1, f, len + 0.25); vib(o, 4.8, f * 0.004, 0.3); v.end = len + 0.25; break;
    }
    case MI_TAIKO: {
      v.g.set(0.0001f, 0); v.g.exp((float)(0.5 * vel), 0.004); v.g.exp(0.0001f, 0.55);
      auto& o = osc(0, 150, 0.6); o.f.exp(52, 0.22);
      noise(0.12, "lowpass", 700, 0.7, 0.22 * vel); v.end = 0.6; break;
    }
    case MI_TIMPANI: {
      v.g.set(0.0001f, 0); v.g.exp((float)(0.32 * vel), 0.006); v.g.exp(0.0001f, 1.3);
      auto& o = osc(0, f * 1.03, 1.35); o.f.exp((float)f, 0.1); osc(0, f * 1.5, 0.6);
      noise(0.08, "lowpass", 400, 0.7, 0.12 * vel); v.end = 1.35; break;
    }
    case MI_SNARE: {
      noise(0.14, "highpass", 1400, 0.7, 0.14 * vel);
      v.g.set((float)(0.12 * vel), 0); v.g.exp(0.0001f, 0.08); osc(3, 190, 0.1); v.end = 0.19; break;
    }
    case MI_HAND: {
      double hf = mm > 60 ? 240 : 130;
      v.g.set(0.0001f, 0); v.g.exp((float)(0.16 * vel), 0.003); v.g.exp(0.0001f, mm > 60 ? 0.12 : 0.28);
      auto& o = osc(0, hf * 1.4, 0.3); o.f.exp((float)hf, 0.05);
      if (mm > 60) noise(0.05, "bandpass", 2400, 1.5, 0.05 * vel);
      v.end = 0.3; break;
    }
    case MI_FRAME: {   // doum (low) and tek (high, dry)
      if (mm < 60) { v.g.set(0.0001f, 0); v.g.exp((float)(0.22 * vel), 0.004); v.g.exp(0.0001f, 0.32); auto& o = osc(0, 120, 0.35); o.f.exp(78, 0.12); v.end = 0.35; }
      else { v.g.set(0, 0); noise(0.06, "bandpass", 2600, 1.8, 0.09 * vel); v.end = 0.11; }
      break;
    }
    case MI_SHAKER: v.g.set(0, 0); noise(0.07, "highpass", 6500, 0.7, 0.035 * vel, 0.012); v.end = 0.12; break;
    case MI_BASS: {     // a warm, softly bowed double bass
      double dec = std::clamp(2.6 - (mm - 40) * 0.05, 1.0, 3.0), len = std::max(d, 0.6) + dec;
      filter("lowpass", 1); v.ff.set(900, 0); v.ff.lin(1400, len * 0.4); v.ff.exp(700, len);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.05 * vel), 0.12); v.g.set((float)(0.045 * vel), len * 0.7); v.g.lin(0.0001f, len + 0.3);
      auto& a = osc(3, f, len + 0.35); vib(a, 3.2, f * 0.004, 0.3);
      osc(0, f * 0.997, len + 0.35, 0, 0.6f);
      osc(2, f * 2, len * 0.8, 3);
      v.end = len + 0.35; break;
    }
    case MI_UBASS: {    // plucked upright bass
      double dec = std::clamp(1.4 - (mm - 38) * 0.02, 0.5, 1.6), len = std::max(d, 0.3) + dec;
      filter("lowpass", 1); v.ff.set(1600, 0); v.ff.exp(500, dec * 0.8);
      v.g.set(0.0001f, 0); v.g.exp((float)(0.12 * vel), 0.003); v.g.exp(0.0001f, dec);
      osc(2, f, len + 0.05, -3);
      osc(3, f * 1.998, dec * 0.6, 4);
      osc(0, f * 0.5, len + 0.05, 0, 0.5f);
      v.end = len + 0.05; break;
    }
    case MI_GUITAR: {   // fingerpicked guitar
      double dec = std::clamp(2.2 - (mm - 46) * 0.03, 0.8, 2.6), len = std::max(d, 0.4) + dec;
      filter("lowpass", 1); v.ff.set(3500, 0); v.ff.exp(1200, dec);
      v.g.set(0.0001f, 0); v.g.exp((float)(0.09 * vel), 0.004); v.g.exp((float)(0.02 * vel), 0.18); v.g.exp(0.0001f, dec);
      auto& a = osc(3, f, len + 0.05, -5); vib(a, 9, f * 0.004, 0.1);
      osc(2, f * 1.002, len + 0.05, 7);
      auto& c3 = osc(0, f * 3.02, dec * 0.5, 0); vib(c3, 11, f * 0.01, 0.12);
      v.end = len + 0.05; break;
    }
    case MI_BOMBARD: {  // big bass drum: a soft low boom
      double dur = std::max(d, 0.3);
      filter("lowpass", 1); v.ff.set(240, 0); v.ff.exp(90, dur * 0.6);
      v.g.set(0.0001f, 0); v.g.exp((float)(0.3 * vel), 0.008); v.g.exp(0.0001f, dur + 0.4);
      osc(0, std::max(40., f * 0.16), dur + 0.5, 0, 1.2f);
      v.noise = true; v.nb.setWA("lowpass", 300, 1);
      v.ng.set(0.0001f, 0); v.ng.exp((float)(0.2 * vel), 0.004); v.ng.exp(0.0001f, 0.5); v.nEnd = dur + 0.6;
      v.end = dur + 0.6; break;
    }
    case MI_TREMOLO: {  // a rolled frame drum
      double dur = std::max(d, 0.5);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.09 * vel), 0.03); v.g.set((float)(0.08 * vel), dur * 0.8); v.g.lin(0.0001f, dur + 0.25);
      auto& r = osc(3, 470, dur + 0.3, 0); vib(r, 17, 60, 0);
      osc(3, 150, dur + 0.3, 0, 0.8f);
      noise(dur + 0.2, "bandpass", 1400, 1.6, 0.015 * vel, 0.02);
      v.end = dur + 0.3; break;
    }
    case MI_DULCIMER: { // hammered dulcimer: wire-struck strings, long bright decay
      double dec = std::clamp(3.2 - (mm - 50) * 0.04, 1.2, 3.6), len = std::max(d, 0.5) + dec;
      filter("lowpass", 1); v.ff.set(7000, 0); v.ff.exp(1800, dec);
      v.g.set(0.0001f, 0); v.g.exp((float)(0.13 * vel), 0.002); v.g.exp(0.0001f, dec);
      auto& a = osc(2, f, len + 0.05, -4); vib(a, 6.5, f * 0.01, 0.25);
      osc(3, f * 1.004, len + 0.05, 6);
      auto& c2 = osc(0, f * 2.01, dec * 0.8, 2); vib(c2, 7.5, f * 0.014, 0.15);
      osc(3, f * 1.5, dec * 0.5, -2);
      auto& dd = osc(0, f * 0.5, len + 0.05); vib(dd, 3, f * 0.006, 0.3);
      v.end = len + 0.05; break;
    }
    case MI_MANDOLIN: { // fast tremolo strings, bright and dry
      double dur = std::max(d, 0.4);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.05 * vel), 0.012); v.g.exp(0.0001f, dur + 0.3);
      filter("lowpass", 1); v.ff.set(6000, 0); v.ff.exp(2200, dur * 0.8);
      auto& a = osc(2, f, dur + 0.35, -6); vib(a, 21, f * 0.008, 0.05);
      auto& b = osc(2, f * 1.003, dur + 0.35, 9); vib(b, 24, f * 0.008, 0.05);
      osc(3, f * 0.996, dur * 0.7, 0, 0.5f);
      osc(0, f * 0.5, dur * 0.6, 0, 0.4f);
      v.end = dur + 0.35; break;
    }
    case MI_DULCBOW: {  // dulcimer with bowed mallets: a sustained bright wire tone
      double len = std::max(d, 0.6);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.05 * vel), 0.06); v.g.set((float)(0.045 * vel), len * 0.8); v.g.lin(0.0001f, len + 0.3);
      filter("lowpass", 1); v.ff.set(5200, 0); v.ff.exp(2600, len * 0.5); v.ff.exp(900, len);
      auto& a = osc(2, f, len + 0.3, -4); vib(a, 7, f * 0.005, 0.15);
      auto& b = osc(2, f * 1.004, len + 0.3, 6); vib(b, 9, f * 0.006, 0.15);
      osc(0, f * 2.01, len * 0.8, 0, 0.4f);
      osc(3, f * 0.5, len + 0.3, 0, 0.3f);
      v.end = len + 0.3; break;
    }
    case MI_BANDORA: {  // a low drone course plus a bright strum
      double len = std::max(d, 0.8);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.045 * vel), 0.08); v.g.set((float)(0.04 * vel), len * 0.75); v.g.lin(0.0001f, len + 0.35);
      filter("lowpass", 1); v.ff.set(2600, 0); v.ff.exp(800, len * 0.6);
      osc(1, f * 0.5, len + 0.35, 0, 0.9f);
      auto& a = osc(2, f, len + 0.35, -3); vib(a, 6, f * 0.004, 0.2);
      osc(2, f * 1.998, len * 0.7, 5, 0.5f);
      v.end = len + 0.35; break;
    }
    case MI_SAWFIDDLE: { // musical saw: a wide, vocal glide
      double len = std::max(d, 1.0);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.05 * vel), 0.25); v.g.set((float)(0.045 * vel), len * 0.8); v.g.lin(0.0001f, len + 0.4);
      auto& a = osc(0, f, len + 0.4);
      a.f.set((float)f, 0); a.f.exp((float)(f * 1.35), len * 0.3); a.f.exp((float)(f * 0.8), len);
      osc(2, f * 1.998, len + 0.4, 0, 0.6f);
      auto& dd = osc(0, f * 0.5, len + 0.4); vib(dd, 2, f * 0.004, 0.2);
      osc(1, f * 3.0, len * 0.7, 0, 0.3f);
      noise(len + 0.3, "bandpass", f * 3, 1.2, 0.01 * vel, 0.2);
      v.end = len + 0.4; break;
    }
    case MI_FIDDLE: {   // lively bowing, thin bright tone
      double len = std::max(d, 0.35);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.06 * vel), 0.02); v.g.exp((float)(0.004 * vel), len * 0.9); v.g.exp(0.0001f, len + 0.15);
      filter("lowpass", 1); v.ff.set(4200, 0); v.ff.exp(1600, len * 0.7);
      auto& a = osc(2, f, len + 0.2, -7); vib(a, 4, f * 0.006, 0.08);
      auto& b = osc(1, f * 1.002, len + 0.2, 11, 0.5f); vib(b, 3, f * 0.004, 0.08);
      v.end = len + 0.2; break;
    }
    case MI_STRUMBO: {  // washtub bass: slap-style low booms
      double dur = std::max(d, 0.35);
      filter("lowpass", 1); v.ff.set(900, 0); v.ff.exp(280, dur * 0.7);
      v.g.set(0.0001f, 0); v.g.exp((float)(0.2 * vel), 0.004); v.g.lin((float)(0.05 * vel), dur * 0.3); v.g.exp(0.0001f, dur + 0.3);
      osc(0, std::max(50., f * 0.2), dur + 0.4, 0, 1.6f);
      auto& w = osc(2, f * 0.5, dur + 0.4, 0); w.f.exp((float)(f * 0.55), dur * 0.8);
      v.end = dur + 0.4; break;
    }
    case MI_ZEPPELIN:
    case MI_KAZOO: {    // a buzzy nasal comb
      double len = std::max(d, 0.5);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.03 * vel), 0.04); v.g.set((float)(0.028f * vel), len * 0.85); v.g.lin(0.0001f, len + 0.2);
      filter("lowpass", 1); v.ff.set(2600, 0); v.ff.exp(900, len * 0.8);
      auto& a = osc(2, f, len + 0.25, 0); vib(a, 19, f * 0.03, 0.04);
      osc(1, f * 2.002, len + 0.25, 0, 0.7f);
      v.end = len + 0.25; break;
    }
    case MI_GURDY: {    // hurdy-gurdy: a crank-driven drone with a grinding buzz and a singing string
      double len = std::max(d, 0.8);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.045 * vel), 0.05); v.g.set((float)(0.04 * vel), len * 0.85); v.g.lin(0.0001f, len + 0.3);
      filter("lowpass", 1); v.ff.set(3600, 0); v.ff.exp(1300, len * 0.8);
      auto& a = osc(1, f, len + 0.35, -4); vib(a, 27, f * 0.02, 0.03);
      auto& b = osc(2, f * 1.499, len + 0.35, 8, 0.6f); vib(b, 6, f * 0.005, 0.15);
      osc(1, f * 0.5, len + 0.35, 0, 0.5f);
      osc(0, f * 0.34, len + 0.35, 0, 0.6f);
      v.end = len + 0.35; break;
    }
    case MI_DRONELOW: { // a band-limited deep drone
      double len = std::max(d, 0.8);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.05 * vel), 0.06); v.g.set((float)(0.045 * vel), len * 0.85); v.g.lin(0.0001f, len + 0.3);
      osc(5, f * 1.2, len + 0.35, -3);
      osc(0, f * 1.2, len + 0.35, 8, 0.3f);
      osc(4, f * 2.4, len + 0.35, 4, 0.16f);
      v.end = len + 0.35; break;
    }
    case MI_MEZZO: {   // a band-limited mezzo drone in the voice's band
      double len = std::max(d, 0.8);
      v.g.set(0.0001f, 0); v.g.lin((float)(0.035 * vel), 0.07); v.g.set((float)(0.03 * vel), len * 0.85); v.g.lin(0.0001f, len + 0.3);
      auto& a = osc(5, f, len + 0.35, -2); vib(a, 4.5, f * 0.006, 0.2);
      osc(4, f * 1.99, len + 0.35, 6, 0.8f);
      v.end = len + 0.35; break;
    }
    case MI_CYMBAL: {
      v.g.set(0, 0); v.noise = true; v.nb.setWA("highpass", 5200, 1);
      v.ng.set(0.0001f, 0); v.ng.exp((float)(0.06 * vel), std::max(0.01, d)); v.ng.exp(0.0001f, d + 1.4); v.nEnd = d + 1.5; v.end = d + 1.5; break;
    }
    default: v.end = 0;
  }
  v.no = std::min(v.no, 6);
  v.end = std::max(v.end, v.noise ? v.nEnd : 0.0);
}

void MusicSynth::render(float* out, int n, double t0) {
  Impl& s = *m;
  double t1 = t0 + (double)n / SR;
  for (int i = 0; i < s.npending;) {   // deck changes whose time has come
    if (s.pending[i].at < t1) { s.deckCmd(s.pending[i]); s.pending[i] = s.pending[--s.npending]; }
    else i++;
  }
  for (int l = 0; l < NLAYER; l++)   // the intensity layers ease (once a block: they move over a second or more)
    if (s.lay[l] != s.layT[l]) {
      const float st = s.layStep[l] * n;
      s.lay[l] = s.lay[l] < s.layT[l] ? std::min(s.layT[l], s.lay[l] + st) : std::max(s.layT[l], s.lay[l] - st);
    }
  for (size_t i = 0; i < s.waiting.size();) {   // start the notes whose time has come (not on a silent layer)
    if (s.waiting[i].at < t1) {
      const int ly = std::min<int>(s.waiting[i].layer, NLAYER - 1);
      if (s.voices.size() < 160 && (s.lay[ly] > 0.01f || s.layT[ly] > 0.01f)) {
        s.voices.emplace_back();
        s.build(s.waiting[i], s.voices.back());
        if (s.voices.back().end <= 0) s.voices.pop_back();
      }
      s.waiting[i] = s.waiting.back();
      s.waiting.pop_back();
    } else i++;
  }
  for (auto& b : s.mono) b.assign(n, 0.f);
  constexpr int BLK = 16;
  for (auto& v : s.voices) {
    std::vector<float>& dst = s.mono[std::clamp(v.deck, 0, NDECK - 1)];
    const float lg = s.lay[std::clamp(v.layer, 0, NLAYER - 1)];
    for (int b0 = 0; b0 < n; b0 += BLK) {
      int b1 = std::min(n, b0 + BLK);
      double ta = t0 + (double)b0 / SR - v.t0, tb = t0 + (double)b1 / SR - v.t0;
      if (tb <= 0) continue;
      if (ta > v.end) break;
      double tm = std::max(0.0, ta);
      float ga = v.g.at(tm), gb = v.g.at(std::max(0.0, tb)), gstep = (gb - ga) / (b1 - b0);
      if (v.filt == 1) v.bq.setWA(v.ftype, v.ff.at(tm), v.fq);
      float fr[6], pa[6], pstep[6], vb[6];
      for (int k = 0; k < v.no; k++) {
        auto& o = v.o[k];
        fr[k] = o.f.at(tm) * std::pow(2.f, o.cents / 1200.f);
        vb[k] = o.hasVib ? o.vib.at(tm) : 0;
        pa[k] = o.hasPg ? o.pg.at(tm) : 1;
        float pe = o.hasPg ? o.pg.at(std::max(0.0, tb)) : 1;
        pstep[k] = (pe - pa[k]) / (b1 - b0);
      }
      float na = 0, nstep = 0;
      if (v.noise && tm < v.nEnd) { na = v.ng.at(tm); nstep = (v.ng.at(std::max(0.0, tb)) - na) / (b1 - b0); }
      float g = ga;
      for (int i = b0; i < b1; i++) {
        double t = t0 + (double)i / SR - v.t0;
        if (t < 0) { g += gstep; for (int k = 0; k < v.no; k++) pa[k] += pstep[k]; na += nstep; continue; }
        float x = 0;
        for (int k = 0; k < v.no; k++) {
          auto& o = v.o[k];
          if (t < o.stop) {
            double f2 = fr[k];
            if (o.hasVib) f2 += std::sin(2 * DPI * o.vibRate * t) * vb[k];
            x += o.o.next(f2) * o.mul * pa[k];
          }
          pa[k] += pstep[k];
        }
        if (v.filt == 1) x = v.bq.run(x);
        else if (v.filt == 2) x = (v.fm[0].run(x) + v.fm[1].run(x) * 0.5f + v.fm[2].run(x) * 0.25f) * 3;
        float y = x * g * lg;
        g += gstep;
        if (v.noise && t < v.nEnd) y += v.nb.run(v.nr.pm()) * na * lg;
        na += nstep;
        dst[i] += y;
      }
    }
  }
  std::erase_if(s.voices, [&](const MV& v) { return t1 - v.t0 > v.end; });
  s.count.store((int)s.voices.size(), std::memory_order_relaxed);
  // the decks -> tone -> dry + hall -> a gentle compressor (on the bus at full level: the fader after it is a plain gain)
  constexpr float BUS = 0.55f;
  for (int i = 0; i < n; i++) {
    for (int b = 0; b < NDECK; b++)
      if (s.deck[b] != s.deckT[b]) {
        if (s.deck[b] < s.deckT[b]) s.deck[b] = std::min(s.deckT[b], s.deck[b] + s.deckStep[b]);
        else s.deck[b] = std::max(s.deckT[b], s.deck[b] - s.deckStep[b]);
        s.deckHeard[b] = deckCurve(s.deck[b]);
      }
    if ((i & 63) == 0) { s.wet += (s.wetT - s.wet) * 0.002f; s.width += (s.widthT - s.width) * 0.002f; s.verb.width = s.width; }
    const float* g = s.deckHeard;
    float x = s.tone.run(s.mono[0][i] * g[0] + s.mono[1][i] * g[1] + s.mono[2][i] * g[2] + s.mono[3][i] * g[3]);
    float wl, wr;
    s.verb.process(x, x, wl, wr);
    const float L = x * 0.72f + wl * s.wet, R = x * 0.72f + wr * s.wet;
    float lev = std::max(std::abs(L), std::abs(R)) * BUS, th = 0.158f;   // threshold -16 dB, ratio 4
    float want = lev > th ? std::pow(lev / th, -0.75f) : 1.f;
    s.comp += (want - s.comp) * (want < s.comp ? 0.0021f : 0.00007f);
    out[2 * i] += L * s.comp * BUS;
    out[2 * i + 1] += R * s.comp * BUS;
  }
}

// ==== the composer (game thread) ======================================================================================
static const std::map<std::string, std::vector<int>>& modes() {
  static const std::map<std::string, std::vector<int>> M = {
      {"major", {0, 2, 4, 5, 7, 9, 11}}, {"lydian", {0, 2, 4, 6, 7, 9, 11}}, {"mixolydian", {0, 2, 4, 5, 7, 9, 10}},
      {"dorian", {0, 2, 3, 5, 7, 9, 10}}, {"aeolian", {0, 2, 3, 5, 7, 8, 10}}, {"phrygian", {0, 1, 3, 5, 7, 8, 10}},
      {"harmonic", {0, 2, 3, 5, 7, 8, 11}}, {"hijaz", {0, 1, 4, 5, 7, 8, 10}}, {"penta", {0, 2, 4, 7, 9, 12, 14}},
      {"minpenta", {0, 3, 5, 7, 10, 12, 15}}, {"whole", {0, 2, 4, 6, 8, 10, 12}}};
  return M;
}
struct Mood {
  std::vector<std::string> modes;
  std::vector<int> roots;
  float tempo[2];
  float density;
  int reg;
  std::vector<std::vector<int>> progs;
  float bell;
  bool drone = false, arp = false;
  std::string lead, lead2, lh, padIns, perc, bellIns;
  bool edm = false;       // melodic dance on a hammered dulcimer (piece3)
  bool ambient = false;   // slow pads, echoing arpeggios, long lines (piece4)
  float wet = 0.5f, width = 0.4f;
  std::string form, bass, pulse, counter;
};
static std::map<std::string, Mood> builtinMoods() {
  return {
      {"day", {{"major", "lydian", "mixolydian"}, {48, 50, 53, 55}, {62, 76}, 0.62f, 0, {{0, 4, 5, 3}, {0, 5, 3, 4}, {3, 0, 4, 5}, {0, 3, 5, 4}, {0, 2, 3, 4}}, 0}},
      {"night", {{"dorian", "aeolian"}, {45, 47, 50, 52}, {52, 64}, 0.45f, -2, {{0, 5, 3, 4}, {0, 3, 6, 4}, {0, 6, 5, 4}, {0, 4, 5, 3}}, 0.35f}},
      {"cave", {{"phrygian", "aeolian", "dorian"}, {40, 43, 45}, {46, 56}, 0.3f, -5, {{0, 1, 0, 6}, {0, 5, 6, 0}, {0, 3, 1, 0}}, 0.2f, true}},
      {"sky", {{"lydian", "major"}, {53, 55, 57}, {60, 70}, 0.55f, 5, {{0, 1, 4, 0}, {0, 4, 1, 5}}, 0.6f}},
      {"depths", {{"harmonic", "phrygian"}, {38, 40, 41}, {48, 58}, 0.35f, -5, {{0, 1, 0, 4}, {0, 5, 1, 4}}, 0, true}},
      {"menu", {{"major", "dorian", "lydian"}, {48, 50, 52}, {58, 68}, 0.55f, 0, {{0, 5, 3, 4}, {0, 3, 0, 4}, {5, 3, 0, 4}}, 0.25f}},
      {"creative", {{"lydian", "major"}, {50, 52, 55}, {66, 80}, 0.75f, 3, {{0, 4, 5, 3}, {3, 4, 0, 5}, {0, 1, 4, 3}}, 0.4f}},
      {"plains", {{"major", "lydian", "mixolydian"}, {50, 52, 53, 55}, {66, 80}, 0.6f, 2, {{0, 4, 5, 3}, {0, 3, 4, 0}, {0, 5, 3, 4}, {3, 4, 0, 0}}, 0.12f, false, false, "dulcimer", "sawfiddle", "bandora", "mandolin", "strumbo", "gurdy"}},
      {"forest", {{"dorian", "mixolydian", "major"}, {48, 50, 52}, {58, 70}, 0.55f, 0, {{0, 6, 3, 4}, {0, 3, 0, 4}, {0, 5, 6, 4}}, 0.2f, false, false, "piano", "flute", "harp", "strings"}},
      {"jungle", {{"penta", "mixolydian"}, {50, 53, 55}, {84, 100}, 0.7f, 2, {{0, 4, 3, 4}, {0, 3, 4, 3}, {0, 5, 3, 4}}, 0, false, false, "marimba", "kalimba", "kalimba", "pad", "hand"}},
      {"desert", {{"hijaz", "phrygian"}, {50, 52}, {70, 84}, 0.55f, 0, {{0, 1, 0, 6}, {0, 6, 1, 0}, {0, 3, 1, 0}}, 0, true, false, "pluck", "flute", "pluck", "pad", "frame"}},
      {"savanna", {{"penta", "minpenta"}, {48, 50, 53}, {64, 76}, 0.55f, 0, {{0, 3, 4, 3}, {0, 4, 3, 0}}, 0, false, false, "kalimba", "flute", "pluck", "pad", "shaker"}},
      {"frost", {{"lydian", "aeolian", "dorian"}, {52, 55, 57}, {50, 60}, 0.4f, 5, {{0, 5, 3, 4}, {0, 1, 4, 0}, {0, 3, 5, 4}}, 0.55f, false, false, "musicbox", "piano", "piano", "strings", "", "celesta"}},
      {"peaks", {{"dorian", "mixolydian", "aeolian"}, {45, 48, 50}, {54, 64}, 0.45f, 0, {{0, 6, 0, 4}, {0, 3, 6, 4}, {0, 4, 3, 0}}, 0.1f, true, false, "horn", "flute", "harp", "strings"}},
      {"swamp", {{"dorian", "aeolian"}, {43, 45, 48}, {52, 62}, 0.45f, -3, {{0, 6, 0, 4}, {0, 3, 1, 0}}, 0, true, false, "clarinet", "", "pluck", "pad", "hand"}},
      {"ocean", {{"lydian", "major", "mixolydian"}, {50, 53, 55}, {56, 68}, 0.5f, 2, {{0, 4, 1, 4}, {0, 3, 4, 0}, {0, 5, 3, 4}}, 0.3f, false, true, "flute", "piano", "harp", "choir"}},
      {"village", {{"major", "mixolydian"}, {50, 52, 55}, {76, 92}, 0.72f, 2, {{0, 3, 4, 0}, {0, 4, 5, 3}, {0, 3, 0, 4}}, 0.1f, false, false, "pluck", "flute", "harp", "pad", "shaker"}},
      {"deep", {{"lydian", "dorian"}, {43, 45, 48}, {44, 52}, 0.3f, -2, {{0, 1, 0, 4}, {0, 5, 3, 0}}, 0.45f, true, false, "musicbox", "", "pad", "choir", "", "musicbox"}},
      {"sky2", {{"lydian", "major"}, {53, 55, 57}, {60, 72}, 0.55f, 5, {{0, 1, 4, 0}, {0, 4, 1, 5}, {0, 5, 3, 4}}, 0.5f, false, true, "flute", "harp", "harp", "choir"}},
      {"depths2", {{"harmonic", "phrygian", "hijaz"}, {38, 40, 41}, {48, 58}, 0.4f, -5, {{0, 1, 0, 4}, {0, 5, 1, 4}}, 0, true, false, "cello", "clarinet", "pluck", "choir", "frame"}},
      {"cave2", {{"phrygian", "aeolian", "whole"}, {40, 43, 45}, {46, 56}, 0.3f, -4, {{0, 1, 0, 6}, {0, 5, 6, 0}}, 0.35f, true, false, "piano", "musicbox", "harp", "strings", "", "musicbox"}},
      // melodic dance on a hammered dulcimer (warm, bass-heavy, gentle; slow to mid tempo)
      {"dance", {{"major"}, {54, 53}, {94, 108}, 0.6f, 0, {{0, 4, 5, 3}, {0, 5, 3, 4}, {5, 3, 0, 4}, {0, 3, 4, 4}}, 0.15f, false, false, "dulcimer", "", "piano", "pad", "", "bell", true}},
      {"dance_minor", {{"aeolian"}, {48}, {90, 104}, 0.55f, 0, {{0, 5, 2, 6}, {0, 3, 6, 4}, {0, 6, 5, 4}, {5, 6, 0, 0}}, 0.2f, false, false, "dulcimer", "", "piano", "pad", "", "bell", true}},
      {"sky_edm", {{"lydian"}, {57, 55}, {88, 100}, 0.55f, 0, {{0, 1, 4, 0}, {0, 4, 1, 5}, {0, 5, 3, 4}}, 0.45f, false, false, "dulcimer", "", "harp", "choir", "", "celesta", true}},
      {"forge_edm", {{"harmonic", "phrygian"}, {41, 43}, {86, 98}, 0.5f, 0, {{0, 1, 0, 4}, {0, 5, 1, 4}, {0, 6, 5, 4}}, 0.1f, true, false, "dulcimer", "", "cello", "pad", "", "bell", true}},
      {"void_edm", {{"phrygian", "aeolian"}, {40, 42}, {84, 94}, 0.4f, 0, {{0, 1, 0, 6}, {0, 5, 6, 0}}, 0.3f, true, false, "celesta", "", "musicbox", "choir", "none", "musicbox", true}},
      {"void_drift", {{"whole", "phrygian"}, {40, 42}, {50, 60}, 0.3f, -2, {{0, 1, 0, 4}, {0, 5, 1, 0}}, 0.45f, true, false, "celesta", "choir", "musicbox", "choir", "", "musicbox"}},
      {"abyss", {{"phrygian", "harmonic"}, {38}, {44, 52}, 0.25f, -4, {{0, 1, 0, 1}, {0, 1, 6, 0}}, 0.2f, true, false, "mezzo", "", "cello", "choir", "", "musicbox"}},
      {"redlands", {{"minpenta", "dorian"}, {50, 52}, {78, 90}, 0.6f, 0, {{0, 3, 4, 3}, {0, 4, 3, 0}}, 0, false, false, "guitar", "bandora", "pluck", "pad", "hand"}},
      {"glacier", {{"lydian", "aeolian"}, {55, 57}, {48, 58}, 0.4f, 4, {{0, 5, 3, 4}, {0, 1, 4, 0}}, 0.6f, false, true, "celesta", "musicbox", "harp", "strings", "", "celesta"}},
      {"mossmire", {{"dorian", "aeolian"}, {45, 48}, {56, 66}, 0.45f, -2, {{0, 6, 0, 4}, {0, 3, 1, 0}}, 0, true, false, "clarinet", "flute", "pluck", "pad", "hand"}},
      {"highlands", {{"dorian", "mixolydian"}, {45, 48, 50}, {60, 72}, 0.5f, 0, {{0, 6, 0, 4}, {0, 3, 6, 4}}, 0.1f, true, false, "fiddle", "horn", "harp", "strings"}},
      {"seasonal", {{"major", "lydian"}, {50, 52, 55}, {64, 76}, 0.55f, 2, {{0, 4, 5, 3}, {0, 5, 3, 4}}, 0.25f, false, true, "harp", "flute", "harp", "strings", "", "celesta"}},
      {"thornscrub", {{"hijaz", "phrygian"}, {50, 52}, {72, 84}, 0.5f, 0, {{0, 1, 0, 6}, {0, 6, 1, 0}}, 0, true, false, "pluck", "flute", "bandora", "pad", "frame"}},
      {"tundra", {{"aeolian", "dorian"}, {50, 52}, {50, 60}, 0.38f, 2, {{0, 5, 3, 4}, {0, 3, 5, 4}}, 0.45f, false, false, "musicbox", "piano", "piano", "strings", "", "celesta"}},
      {"meadow", {{"major", "lydian"}, {52, 55}, {66, 78}, 0.6f, 2, {{0, 4, 5, 3}, {0, 3, 4, 0}}, 0.15f, false, false, "flute", "dulcimer", "harp", "pad", "shaker"}},
      // off a home world: open space slow and wide; a station calmer but busy; a ship homely and warm; each world its colour
      {"space", {{"lydian", "whole", "aeolian"}, {45, 47, 50}, {50, 60}, 0.3f, 0, {{0, 4, 1, 4}, {0, 5, 3, 4}, {0, 1, 0, 5}}, 0.5f, true, true, "choir", "flute", "celesta", "pad", "", "bell", false, true, 0.95f, 1.0f}},
      {"space2", {{"dorian", "lydian"}, {43, 45}, {44, 54}, 0.25f, -2, {{0, 6, 3, 4}, {0, 3, 6, 0}}, 0.4f, true, true, "flute", "choir", "kalimba", "pad", "", "celesta", false, true, 0.95f, 1.0f}},
      {"station", {{"mixolydian", "major", "dorian"}, {50, 52, 55}, {84, 96}, 0.6f, 0, {{0, 4, 5, 3}, {0, 3, 4, 0}, {0, 5, 3, 4}}, 0.2f, false, true, "marimba", "kalimba", "pluck", "pad", "shaker", "celesta", false, false, 0.6f, 0.6f}},
      {"ship", {{"major", "lydian"}, {48, 50, 53}, {60, 70}, 0.5f, 0, {{0, 4, 5, 3}, {0, 3, 4, 0}, {3, 4, 0, 0}}, 0.25f, false, false, "piano", "guitar", "harp", "strings", "", "musicbox", false, false, 0.35f, 0.4f}},
      {"world_lush", {{"major", "lydian", "penta"}, {50, 53, 55}, {70, 84}, 0.6f, 2, {{0, 4, 3, 4}, {0, 3, 4, 0}}, 0.3f, false, true, "kalimba", "flute", "harp", "pad", "shaker", "celesta", false, false, 0.6f, 0.7f}},
      {"world_frozen", {{"lydian", "aeolian"}, {52, 55, 57}, {46, 56}, 0.35f, 4, {{0, 5, 3, 4}, {0, 1, 4, 0}}, 0.6f, false, true, "celesta", "musicbox", "harp", "strings", "", "celesta", false, true, 0.8f, 0.9f}},
      {"world_airless", {{"whole", "phrygian", "lydian"}, {40, 43}, {40, 50}, 0.22f, -2, {{0, 1, 0, 4}, {0, 5, 1, 0}}, 0.45f, true, false, "piano", "choir", "pad", "pad", "", "bell", false, true, 0.9f, 1.0f}},
      {"world_dusty", {{"mixolydian", "dorian", "hijaz"}, {48, 50}, {60, 72}, 0.45f, 0, {{0, 6, 0, 4}, {0, 3, 1, 0}}, 0.1f, true, false, "guitar", "flute", "pluck", "pad", "frame", "bell", false, false, 0.6f, 0.7f}},
      {"world_volcanic", {{"harmonic", "phrygian"}, {38, 40}, {54, 64}, 0.4f, -4, {{0, 1, 0, 4}, {0, 5, 1, 4}}, 0, true, false, "cello", "horn", "dronelow", "choir", "frame", "bell", false, false, 0.55f, 0.6f}},
      {"world_toxic", {{"phrygian", "whole", "harmonic"}, {41, 43}, {52, 62}, 0.4f, -2, {{0, 1, 6, 0}, {0, 5, 1, 0}}, 0.2f, true, false, "clarinet", "tremolo", "pluck", "pad", "hand", "musicbox", false, false, 0.65f, 0.7f}},
      {"world_stormy", {{"aeolian", "dorian"}, {43, 45}, {66, 76}, 0.5f, -2, {{0, 5, 6, 4}, {0, 3, 5, 4}}, 0, true, false, "strings", "horn", "cello", "strings", "", "bell", false, false, 0.7f, 0.8f}},
  };
}
static Mood moodFromJson(const json& j, Mood M) {
  auto str = [&](const char* k, std::string& f) { if (j.contains(k) && j[k].is_string()) f = j[k].get<std::string>(); };
  auto num = [&](const char* k, float& f) { if (j.contains(k) && j[k].is_number()) f = j[k].get<float>(); };
  if (j.contains("modes")) { M.modes.clear(); for (auto& x : j["modes"]) if (x.is_string() && modes().count(x.get<std::string>())) M.modes.push_back(x.get<std::string>()); }
  if (j.contains("roots")) { M.roots.clear(); for (auto& x : j["roots"]) if (x.is_number()) M.roots.push_back(x.get<int>()); }
  if (j.contains("tempo") && j["tempo"].is_array() && j["tempo"].size() == 2) { M.tempo[0] = j["tempo"][0].get<float>(); M.tempo[1] = j["tempo"][1].get<float>(); }
  if (j.contains("progs")) {
    M.progs.clear();
    for (auto& pr : j["progs"]) { std::vector<int> v; for (auto& x : pr) v.push_back(x.get<int>()); if (!v.empty()) M.progs.push_back(v); }
  }
  num("density", M.density); num("bell", M.bell); num("wet", M.wet); num("width", M.width);
  if (j.contains("reg") && j["reg"].is_number()) M.reg = j["reg"].get<int>();
  if (j.contains("drone")) M.drone = j["drone"].get<bool>();
  if (j.contains("arp")) M.arp = j["arp"].get<bool>();
  str("lead", M.lead); str("lead2", M.lead2); str("lh", M.lh); str("pad", M.padIns); str("perc", M.perc); str("bellIns", M.bellIns);
  str("bass", M.bass); str("pulse", M.pulse); str("counter", M.counter); str("form", M.form);
  if (!M.form.empty()) { M.edm = M.form == "dance"; M.ambient = M.form == "ambient"; }
  if (M.modes.empty()) M.modes = {"major"};
  if (M.roots.empty()) M.roots = {48};
  if (M.progs.empty()) M.progs = {{0, 4, 5, 3}};
  return M;
}

// the tables: built-in styles + data/audio/music_styles.json (styles over them, and the moods), as one snapshot
struct MusicTables {
  std::map<std::string, Mood> styles;
  json moods = json::object();
};
static std::mutex g_mtMx;
static std::shared_ptr<const MusicTables> g_mt;
static std::shared_ptr<const MusicTables> loadTables() {
  auto t = std::make_shared<MusicTables>();
  t->styles = builtinMoods();
  json j;
  if (loadJson(paths::data("audio/music_styles.json"), j)) {
    if (j.contains("moods") && j["moods"].is_object()) t->moods = j["moods"];
    if (j.contains("styles") && j["styles"].is_object()) {
      std::vector<std::string> left;   // (in order of need: a style extending another waits for it)
      for (auto& [k, v] : j["styles"].items()) if (k.rfind("_", 0) != 0) left.push_back(k);
      for (int pass = 0; pass < 4 && !left.empty(); pass++) {
        std::vector<std::string> later;
        for (auto& k : left) {
          const json& s = j["styles"][k];
          const std::string ext = s.value("extends", std::string());
          Mood base{};
          base.tempo[0] = 60; base.tempo[1] = 70; base.density = 0.5f; base.reg = 0; base.bell = 0;
          if (auto it = t->styles.find(ext.empty() ? k : ext); it != t->styles.end()) base = it->second;
          else if (!ext.empty()) { later.push_back(k); continue; }
          t->styles[k] = moodFromJson(s, base);
        }
        left.swap(later);
      }
    }
  } else KWARN("music: data/audio/music_styles.json missing: built-in styles only");
  return t;
}
static std::shared_ptr<const MusicTables> mtables() {
  std::lock_guard<std::mutex> l(g_mtMx);
  if (!g_mt) g_mt = loadTables();
  return g_mt;
}
void musicReloadTables() {
  auto t = loadTables();
  std::lock_guard<std::mutex> l(g_mtMx);
  g_mt = t;
}
i64 musicTablesMTime() { return fileMTime(paths::data("audio/music_styles.json")); }

// night: the same instruments, darker and slower
static Mood night(Mood M) {
  bool hij = std::find(M.modes.begin(), M.modes.end(), "hijaz") != M.modes.end();
  M.modes = hij ? std::vector<std::string>{"hijaz", "phrygian"} : std::vector<std::string>{"dorian", "aeolian"};
  M.tempo[0] *= 0.85f; M.tempo[1] *= 0.85f; M.density *= 0.8f; M.bell = std::max(M.bell, 0.3f);
  if (M.perc == "shaker") M.perc = "";
  M.reg -= 2;
  return M;
}

struct Composer {
  Rng r;
  const Mood& M;
  std::vector<int> mode;
  int root = 48;
  double beat = 1;
  std::vector<MusicNote> notes;
  Composer(const Mood& m, u32 seed) : r(seed), M(m) {}
  template <class T> T pick(const std::vector<T>& a) { return a[std::min(a.size() - 1, (size_t)std::floor(r() * a.size()))]; }
  int deg(int d, int oct = 0) { int o = (int)std::floor(d / 7.0); return root + mode[((d % 7) + 7) % 7] + 12 * (o + oct); }
  int layerNow = -1;   // >= 0: the layer of the notes added now
  void add(double bt, const std::string& ins, double m, double d, double v) {
    if (ins.empty() || ins == "none") return;
    const u8 l = layerNow >= 0 ? (u8)layerNow : (ins == "bell" || ins == "celesta" || ins == "musicbox") ? 1 : 0;
    notes.push_back({bt * beat, (u8)musicInsOf(ins), (u8)0, (float)m, (float)(d * beat), (float)v, l});
  }
  // the intensity layers over one bar (T0 in beats, ch the chord): silent until setIntensity brings them in
  void intensity(double T0, int ch, int bar) {
    layerNow = 2;   // drive: drums and a pulsing bass
    add(T0, "taiko", 36, 0.3, 0.42);
    add(T0 + 2.5, "taiko", 36, 0.3, 0.28);
    for (double x : {1.0, 1.5, 3.0, 3.5}) add(T0 + x, "hand", x == 1.0 || x == 3.0 ? 48 : 72, 0.2, 0.3);
    for (int i = 0; i < 8; i++) add(T0 + i * 0.5, "shaker", 0, 0.08, i % 2 ? 0.3 : 0.18);
    for (double x : {0.0, 1.5, 2.0, 3.5}) add(T0 + x, "ubass", deg(ch, -2), 0.45, 0.55);
    layerNow = 3;   // combat: a string ostinato, brass, timpani, snare
    for (int i = 0; i < 8; i++) add(T0 + i * 0.5, "strings", deg(ch, -1) + (i % 4 == 3 ? 7 : 0), 0.42, i % 4 == 0 ? 0.75 : 0.55);
    if (bar % 2 == 0) for (int k : {0, 2, 4}) add(T0, "brass", deg(ch + k), 1.2, 0.6);
    else for (int k : {0, 2, 4}) add(T0 + 2.5, "brass", deg(ch + k), 0.4, 0.45);
    add(T0, "timpani", deg(0, -2), 0.4, 0.6);
    if (bar % 4 == 3) for (int i = 0; i < 8; i++) add(T0 + 3 + i * 0.125, "timpani", deg(0, -2), 0.1, 0.25 + i * 0.06);
    for (double x : {1.0, 3.0}) add(T0 + x, "snare", 60, 0.1, 0.38);
    if (bar % 8 == 0) add(T0, "cymbal", 0, 1.5, 0.45);
    layerNow = -1;
  }
  void start() {
    mode = modes().at(pick(M.modes));
    root = pick(M.roots) + M.reg;
    double bpm = M.tempo[0] + r() * (M.tempo[1] - M.tempo[0]);
    beat = 60 / bpm;
  }
  struct Step { double s, len; bool rest; };
  std::vector<Step> motif(double restP, bool eight) {
    std::vector<std::vector<double>> rh = {{2, 1, 1}, {1.5, 0.5, 2}, {1, 1, 2}, {3, 1}, {1, 0.5, 0.5, 2}, {2, 2}, {1, 1, 1, 1}};
    if (eight) rh.push_back({0.5, 0.5, 1, 2});
    std::vector<Step> mo;
    double st = 0;
    for (double len : pick(rh)) { mo.push_back({st, len, r() < restP}); st += pick(std::vector<int>{-2, -1, -1, 1, 1, 2, 0, 3}); }
    return mo;
  }
  // the layers that enter and leave: a bass on the chord's root and fifth, a slow pulse, a counter-line over the chord
  void layers(bool bassOn, bool pulseOn, bool counterOn, int b, double T0, int ch, double lvl) {
    if (bassOn && !M.bass.empty()) { add(T0, M.bass, deg(ch, -2), 1.8, 0.7 * lvl); add(T0 + 2, M.bass, deg(ch + (b % 2 ? 4 : 0), -2), 1.8, 0.6 * lvl); }
    if (pulseOn && !M.pulse.empty()) { add(T0, M.pulse, deg(0, -2), 0.5, 0.75 * lvl); add(T0 + 2, M.pulse, deg(0, -2), 0.5, 0.45 * lvl); }
    if (counterOn && !M.counter.empty() && b % 2 == 0) add(T0 + 0.5, M.counter, deg(ch + 2), 7, 0.42 * lvl);
  }
  int arpOff(int p, bool second) { return p == 0 ? 0 : p == 2 ? 2 : p == 4 ? 4 : p == 7 ? (second ? 4 : 6) : (second ? 5 : 7); }
  // a quiet piano piece: a pad, the left hand's broken chords, a motif and its variations, a bell now and then
  void piece1() {
    start();
    const auto& prog = pick(M.progs);
    struct Sec { int bars; bool mel; double lh; bool vary = false; int up = 0; bool end = false; };
    std::vector<Sec> secs = {{2, true, 0.85}, {8, true, 1}};
    Sec s3{8, true, 1, true};
    s3.up = r() < 0.4 ? 7 : 0;
    secs.push_back(s3);
    Sec s4{4, r() < 0.5, 0.5};
    s4.end = true;
    secs.push_back(s4);
    auto mo = motif(0.12, false);
    double t = 0;
    int bar = 0;
    for (auto& S : secs) {
      for (int b = 0; b < S.bars; b++, bar++) {
        int pc = prog[(bar / 2) % prog.size()];
        bool last = S.end && b == S.bars - 1;
        int ch = last ? 0 : pc;
        double barT = t + b * 4;
        if (!last) intensity(barT, ch, bar);
        if (bar % 2 == 0 || last) for (int k : {0, 2, 4}) add(barT, "pad", deg(ch + k, -1), last ? 6 : 8, 0.7 + r() * 0.3);
        if (bar == 0) { add(barT, "piano", deg(ch), 2, 0.75); add(barT + 1, "piano", deg(ch + 2), 1.5, 0.62); add(barT + 2.5, "piano", deg(ch + 4), 1.5, 0.7); }
        if (M.drone && bar % 4 == 0) add(barT, "drone", root - 12, 16, 0.8);
        if (r() < 0.85 * S.lh) {
          const auto& pat = pick(std::vector<std::vector<int>>{{0, 4, 7, 4}, {0, 2, 4, 7}, {0, 4, 9, 7}, {0, 7, 4, 2}});
          for (int i = 0; i < 4; i++) if (r() < 0.82) add(barT + i, "piano", deg(ch + arpOff(pat[i], false), -1), 1.5, 0.45 + r() * 0.2);
        }
        if (S.mel && (b % 2 == 0 || r() < M.density * 0.6) && r() < M.density + 0.3) {
          double at = barT + (r() < 0.5 ? 0 : pick(std::vector<double>{0.5, 1, 2}));
          int st = ch + pick(std::vector<int>{0, 2, 4}) + 7 + S.up;
          for (auto& n : mo) {
            int vary = S.vary && r() < 0.35 ? pick(std::vector<int>{-1, 1, 2}) : 0;
            if (!n.rest && at < barT + 4.5) add(at, "piano", deg(st + (int)n.s + vary), n.len, 0.7 + r() * 0.25);
            at += n.len;
          }
        }
        if (M.bell > 0 && r() < M.bell * 0.5) add(barT + pick(std::vector<double>{1, 2, 3, 3.5}), "bell", deg(ch + pick(std::vector<int>{0, 2, 4}), 2), 1, 0.6);
      }
      t += S.bars * 4;
    }
    add(t, "piano", deg(0, -1), 4, 0.5); add(t + 0.02, "piano", deg(4, -1), 4, 0.4); add(t + 0.04, "piano", deg(0), 4, 0.45);
  }
  // a band: intro, A, A varied, B on its own progression, A, ending; percussion, layers in and out
  void piece2() {
    start();
    const auto& prog = pick(M.progs);
    const auto& progB = pick(M.progs);
    std::string lead = M.lead.empty() ? "piano" : M.lead, lead2 = M.lead2.empty() ? lead : M.lead2, lh = M.lh.empty() ? "piano" : M.lh,
                padI = M.padIns.empty() ? "pad" : M.padIns;
    struct Sec { int bars; bool mel; double lh; bool vary = false; int up = 0; bool end = false, B = false; std::string ins; };
    std::vector<Sec> secs;
    secs.push_back({2, false, 0.4});
    secs.push_back({8, true, 1, false, 0, false, false, lead});
    { Sec s{8, true, 1, true}; s.up = r() < 0.4 ? 7 : 0; s.ins = lead2; secs.push_back(s); }
    { Sec s{8, r() < 0.7, 0.8}; s.B = true; s.ins = lead2; secs.push_back(s); }
    secs.push_back({8, true, 1, true, 0, false, false, lead});
    { Sec s{4, r() < 0.5, 0.5}; s.end = true; s.ins = lead; secs.push_back(s); }
    auto mo = motif(0.1, true), moB = motif(0.1, true);
    double t = 0;
    int bar = 0;
    for (size_t si = 0; si < secs.size(); si++) {
      const Sec& S = secs[si];
      const auto& P = S.B ? progB : prog;
      for (int b = 0; b < S.bars; b++, bar++) {
        bool last = S.end && b == S.bars - 1;
        int ch = last ? 0 : P[(b / 2) % P.size()];
        double barT = t + b * 4;
        if (!last) intensity(barT, ch, bar);
        if (b % 2 == 0 || last) for (int k : {0, 2, 4}) add(barT, padI, deg(ch + k, -1), last ? 6 : 8, 0.65 + r() * 0.25);
        if (M.drone && bar % 4 == 0) add(barT, "drone", root - 12, 16, 0.8);
        layers(si >= 1 && !S.B && !last, si >= 2 && !S.end, S.vary, b, barT, ch, 1.0);
        if (r() < 0.88 * S.lh) {
          if (M.arp || (lh == "harp" && r() < 0.5)) {
            const int up[8] = {0, 2, 4, 7, 9, 7, 4, 2};
            for (int i = 0; i < 8; i++) if (r() < 0.9) add(barT + i * 0.5, lh, deg(ch + up[i], -1), 1.2, 0.4 + r() * 0.15);
          } else {
            const auto& pat = pick(std::vector<std::vector<int>>{{0, 4, 7, 4}, {0, 2, 4, 7}, {0, 4, 9, 7}, {0, 7, 4, 2}});
            for (int i = 0; i < 4; i++) if (r() < 0.82) add(barT + i, lh, deg(ch + arpOff(pat[i], true), -1) + (pat[i] == 7 ? 12 : 0), 1.5, 0.42 + r() * 0.2);
          }
        }
        if (!M.perc.empty() && S.lh >= 0.8 && !last) {
          if (M.perc == "frame") { const double P5[5][3] = {{0, 0, 0.9}, {1, 1, 0.5}, {1.5, 1, 0.4}, {2, 0, 0.7}, {3, 1, 0.5}}; for (auto& p : P5) add(barT + p[0], "frame", p[1] ? 72 : 48, 0.2, p[2]); }
          else if (M.perc == "hand") { const double P6[6][3] = {{0, 0, 0.8}, {0.75, 1, 0.4}, {1.5, 1, 0.5}, {2, 0, 0.6}, {2.5, 1, 0.4}, {3.5, 1, 0.45}}; for (auto& p : P6) add(barT + p[0], "hand", p[1] ? 72 : 48, 0.2, p[2] * (0.85 + r() * 0.3)); }
          else if (M.perc == "shaker") for (int i = 0; i < 8; i++) add(barT + i * 0.5, "shaker", 0, 0.1, i % 2 ? 0.5 : 0.8);
        }
        const auto& m2 = S.B ? moB : mo;
        if (S.mel && (b % 2 == 0 || r() < M.density * 0.6) && r() < M.density + 0.3) {
          double at = barT + (r() < 0.5 ? 0 : pick(std::vector<double>{0.5, 1, 2}));
          int st = ch + pick(std::vector<int>{0, 2, 4}) + 7 + S.up;
          for (auto& n : m2) {
            int vary = S.vary && r() < 0.35 ? pick(std::vector<int>{-1, 1, 2}) : 0;
            if (!n.rest && at < barT + 4.5) add(at, S.ins.empty() ? lead : S.ins, deg(st + (int)n.s + vary), n.len, 0.7 + r() * 0.25);
            at += n.len;
          }
        }
        if (M.bell > 0 && r() < M.bell * 0.5) add(barT + pick(std::vector<double>{1, 2, 3, 3.5}), M.bellIns.empty() ? "bell" : M.bellIns, deg(ch + pick(std::vector<int>{0, 2, 4}), 2), 1, 0.6);
      }
      t += S.bars * 4;
    }
    add(t, lh, deg(0, -1), 4, 0.5); add(t + 0.03, lh, deg(4, -1), 4, 0.4); add(t + 0.06, lead == "horn" ? "harp" : lead, deg(0), 4, 0.45);
  }
  // melodic dance on a hammered dulcimer: a pad and a round bass, a soft four-on-the-floor in the busy parts, offbeat
  // stabs in the drop, rippling arpeggios, the tune, and a quiet breakdown on the keys
  void piece3() {
    start();
    const auto& prog = pick(M.progs);
    const auto& progB = pick(M.progs);
    const std::string lead = M.lead.empty() ? "dulcimer" : M.lead, pad = M.padIns.empty() ? "pad" : M.padIns, keys = M.lh.empty() ? "piano" : M.lh;
    const bool drums = M.perc != "none";
    struct Sec { int bars, kind; };   // 0 intro, 1 verse, 2 breakdown, 3 build, 4 drop, 5 outro
    std::vector<Sec> secs = r() < 0.5 ? std::vector<Sec>{{8, 0}, {16, 1}, {8, 2}, {4, 3}, {16, 4}, {8, 2}, {16, 4}, {8, 5}}
                                      : std::vector<Sec>{{8, 0}, {16, 1}, {4, 3}, {16, 4}, {8, 2}, {4, 3}, {16, 4}, {8, 5}};
    auto mo = motif(0.12, true), moB = motif(0.15, true);
    double t = 0;
    for (auto& S : secs) {
      for (int b = 0; b < S.bars; b++) {
        const bool B = S.kind == 2 || (S.kind == 4 && (b / 8) % 2 == 1);
        const auto& P = B ? progB : prog;
        const bool last = S.kind == 5 && b == S.bars - 1;
        const int ch = last ? 0 : P[(b / 2) % P.size()];
        const double T0 = t + b * 4;
        if (!last) intensity(T0, ch, (int)(T0 / 4));
        const double lvl = S.kind == 0 ? std::min(1.0, 0.4 + b * 0.08) : S.kind == 5 ? std::max(0.25, 1.0 - b * 0.1) : 1.0;
        if (b % 2 == 0 || last) for (int k : {0, 2, 4}) add(T0, pad, deg(ch + k, -1), 8, (0.45 + r() * 0.15) * lvl);
        if (S.kind == 1 || S.kind == 4) for (int i = 0; i < 4; i++) add(T0 + i + 0.5, "ubass", deg(ch, -2), 0.45, 0.75 * lvl);
        else if (S.kind != 3 && !(S.kind == 0 && b < 4)) add(T0, "bass", deg(ch, -2), 3.8, 0.6 * lvl);
        if (drums) {
          if (S.kind == 1 || S.kind == 4) for (int i = 0; i < 4; i++) add(T0 + i, "taiko", 36, 0.3, S.kind == 4 ? 0.55 : 0.42);
          if (S.kind == 4) { add(T0 + 1, "snare", 60, 0.2, 0.28); add(T0 + 3, "snare", 60, 0.2, 0.3); }
          if (S.kind == 1 || S.kind == 4) for (int i = 0; i < 8; i++) add(T0 + i * 0.5, "shaker", 0, 0.08, i % 2 ? 0.35 : 0.18);
          if (S.kind == 3) { const int n = b < 2 ? 4 : b < 3 ? 8 : 16; for (int i = 0; i < n; i++) add(T0 + i * 4.0 / n, "snare", 60, 0.1, 0.12 + 0.3 * (b * n + i) / (S.bars * 16.0)); }
        }
        if (S.kind == 4) for (int i = 0; i < 4; i++) for (int k : {0, 2, 4}) add(T0 + i + 0.5, "pluck", deg(ch + k), 0.4, 0.2);
        if (S.kind != 5 || b < 4) {
          static const int up[8] = {0, 2, 4, 7, 9, 7, 4, 2};
          const double step = S.kind == 4 || S.kind == 3 ? 0.25 : 0.5;
          const int n = (int)(4 / step);
          for (int i = 0; i < n; i++) if (r() < (S.kind == 0 ? 0.5 : 0.85)) add(T0 + i * step, lead, deg(ch + up[i % 8] + (S.kind == 3 ? (i / 8) * 2 : 0)), step * 1.8, (0.3 + r() * 0.1) * lvl);
        }
        if ((S.kind == 1 || S.kind == 4 || S.kind == 2) && (b % 2 == 0 || r() < M.density * 0.6)) {
          const auto& m2 = B ? moB : mo;
          double at = T0 + (r() < 0.5 ? 0 : 0.5);
          const int st = ch + pick(std::vector<int>{0, 2, 4}) + 7 + (S.kind == 4 ? 7 : 0);
          const std::string ins = S.kind == 2 ? keys : lead;
          for (auto& nn : m2) { if (!nn.rest && at < T0 + 4.5) add(at, ins, deg(st + (int)nn.s), nn.len, (0.6 + r() * 0.2) * lvl); at += nn.len; }
        }
        if (M.bell > 0 && S.kind == 2 && r() < M.bell) add(T0 + pick(std::vector<double>{1, 2, 3}), M.bellIns.empty() ? "bell" : M.bellIns, deg(ch + pick(std::vector<int>{0, 2, 4}), 2), 1.2, 0.4);
      }
      t += S.bars * 4;
    }
    add(t, pad, deg(0, -1), 6, 0.5); add(t, "bass", deg(0, -2), 6, 0.5); add(t + 0.05, lead, deg(0), 4, 0.5); add(t + 0.1, lead, deg(4), 4, 0.4);
  }
  // open space: long pad chords with a ninth, a low drone, an arpeggio echoing into the hall, long slow lines, bells
  void piece4() {
    start();
    const auto& prog = pick(M.progs);
    const auto& progB = pick(M.progs);
    const std::string lead = M.lead.empty() ? "choir" : M.lead, lead2 = M.lead2.empty() ? lead : M.lead2, arp = M.lh.empty() ? "celesta" : M.lh,
                      pad = M.padIns.empty() ? "pad" : M.padIns, sparkle = M.bellIns.empty() ? "bell" : M.bellIns;
    struct Sec { int bars, kind; };   // 0 intro (pads), 1 arpeggio, 2 arpeggio and the line, 3 the pads and bells, 4 outro
    const std::vector<Sec> secs = {{4, 0}, {8, 1}, {8, 2}, {4, 3}, {8, 2}, {4, 4}};
    auto mo = motif(0.25, false);
    double t = 0;
    int bar = 0;
    for (const Sec& S : secs) {
      for (int b = 0; b < S.bars; b++, bar++) {
        const auto& P = S.kind == 3 ? progB : prog;
        const bool last = S.kind == 4 && b == S.bars - 1;
        const int ch = last ? 0 : P[(b / 2) % P.size()];
        const double T0 = t + b * 4;
        if (!last) intensity(T0, ch, (int)(T0 / 4));
        const double lvl = S.kind == 0 ? 0.5 + 0.12 * b : S.kind == 4 ? std::max(0.25, 1.0 - 0.18 * b) : 1.0;
        if (b % 2 == 0 || last) { for (int k : {0, 2, 4}) add(T0, pad, deg(ch + k, -1), 8.5, (0.5 + r() * 0.15) * lvl); add(T0 + 0.5, pad, deg(ch + 8, -1), 7.5, 0.25 * lvl); }
        if (M.drone && bar % 4 == 0) add(T0, "drone", root - 12, 16, 0.7 * lvl);
        layers(S.kind == 1 || S.kind == 2, S.kind == 2, S.kind == 3 || (S.kind == 2 && bar > 16), b, T0, ch, lvl);
        if (S.kind == 1 || S.kind == 2) {
          static const int up[8] = {0, 2, 4, 7, 9, 7, 4, 2};
          for (int i = 0; i < 8; i++) {
            if (r() > 0.85) continue;
            const int m = deg(ch + up[i]);
            const double at = T0 + i * 0.5, v = (0.32 + r() * 0.08) * lvl;
            add(at, arp, m, 0.9, v); add(at + 0.75, arp, m, 0.9, v * 0.4); add(at + 1.5, arp, m, 0.9, v * 0.16);
          }
        }
        if (S.kind == 2 && (b % 2 == 0) && r() < M.density + 0.45) {
          double at = T0 + (r() < 0.5 ? 0 : 1);
          const int st = ch + pick(std::vector<int>{0, 2, 4}) + 7;
          const std::string ins = b % 4 == 0 ? lead : lead2;
          for (auto& n : mo) { if (!n.rest && at < T0 + 8) add(at, ins, deg(st + (int)n.s), n.len * 2, 0.55 + r() * 0.15); at += n.len * 2; }
        }
        if (M.bell > 0 && r() < M.bell * (S.kind == 3 ? 1.2 : 0.5)) add(T0 + pick(std::vector<double>{0.5, 1.5, 2.5, 3}), sparkle, deg(ch + pick(std::vector<int>{0, 2, 4}), 2), 1.5, 0.35);
      }
      t += S.bars * 4;
    }
    for (int k : {0, 2, 4}) add(t, pad, deg(k, -1), 8, 0.4);
    add(t + 0.1, arp, deg(0, 1), 3, 0.3); add(t + 0.85, arp, deg(0, 1), 3, 0.12);
  }
};

// ---- battle: an ostinato, a drum, stabs, a choir, the tune ------------------------------------------------------------
struct Battle {
  double bpm = 140;
  int root = 50;
  std::vector<int> mode;
  std::vector<std::vector<int>> progs;
  std::vector<int> prog{0, 5, 3, 4};
  std::vector<std::pair<double, double>> motif;
  int bar = 0;
  float hp = 1;
  int ost = MI_STRINGS, drum = MI_TAIKO, stab = MI_BRASS, choir = MI_CHOIR, lead = MI_STRINGS, leadUp = 12;
  float choirV = 0.7f;
};
static void battleSetup(Battle& b, const Mood* M, Rng& r) {
  auto pick = [&](const auto& a) { return a[std::min(a.size() - 1, (size_t)std::floor(r() * a.size()))]; };
  std::vector<std::vector<double>> rh = {{1, 0.5, 0.5, 1, 1}, {1.5, 0.5, 1, 1}, {0.5, 0.5, 1, 0.5, 0.5, 1}, {2, 1, 1}};
  double st = 0;
  for (double len : pick(rh)) { b.motif.push_back({st, len}); st += pick(std::vector<int>{-1, 1, 2, -2, 1, 3}); }
  auto ins = [&](const std::string& n, int def) { return n.empty() ? def : musicInsOf(n); };
  b.bpm = M ? M->tempo[0] + r() * (M->tempo[1] - M->tempo[0]) : 142 + r() * 8;
  b.root = M ? pick(M->roots) + M->reg : pick(std::vector<int>{45, 50, 52});
  b.mode = modes().at(M ? pick(M->modes) : std::string("harmonic"));
  b.progs = M ? M->progs : std::vector<std::vector<int>>{{0, 5, 3, 4}, {0, 3, 5, 4}, {0, 5, 6, 4}, {0, 1, 0, 4}};
  if (M) { b.ost = ins(M->lh, MI_STRINGS); b.drum = ins(M->perc, MI_TAIKO); b.stab = ins(M->padIns, MI_BRASS); b.choir = ins(M->bellIns, MI_CHOIR); b.lead = ins(M->lead, MI_STRINGS); b.choirV = M->bell > 0 ? M->bell : 0.7f; }
  b.leadUp = b.lead == MI_STRINGS || b.lead == MI_FIDDLE || b.lead == MI_CLARINET ? 12 : 0;
  b.prog = b.progs[0];
}
static void battleBarNotes(Battle& b, double t0, Rng& r, std::vector<MusicNote>& out) {
  const double beat = 60 / b.bpm;
  auto deg = [&](int d, int oct = 0) { int k = (int)std::floor(d / 7.0); return b.root + b.mode[((d % 7) + 7) % 7] + 12 * (k + oct); };
  auto note = [&](double at, int ins, double m, double d, double v) { out.push_back({at, (u8)ins, (u8)0, (float)m, (float)d, (float)v}); };
  const int bar = b.bar, fierce = b.hp < 0.5f ? 2 : 1;
  if (bar % 8 == 0) b.prog = b.progs[(size_t)(r() * b.progs.size()) % b.progs.size()];
  const int ch = b.prog[(bar / 2) % b.prog.size()];
  auto T = [&](double x) { return t0 + x * beat; };
  for (int i = 0; i < 8; i++) note(T(i * 0.5), b.ost, deg(ch, -1) + (i % 4 == 3 ? 12 : 0), 0.42 * beat, i % 4 == 0 ? 1 : 0.7);
  auto drum = [&](double x, double v) { note(T(x), b.drum, b.drum == MI_TIMPANI && x == 2 ? deg(4, -2) : deg(0, -2), 0.3, v); };
  for (auto [x, v] : {std::pair{0.0, 1.0}, {1.5, 0.6}, {2.0, 0.85}, {3.0, 0.6}}) drum(x, v);
  if (fierce > 1 || bar % 2 == 1) for (auto [x, v] : {std::pair{0.75, 0.5}, {2.5, 0.55}, {3.5, 0.6}}) drum(x, v);
  if (bar % 4 == 3) for (int i = 0; i < 8; i++) note(T(3 + i * 0.125), MI_SNARE, 0, 0.1, 0.3 + i * 0.08);
  else for (double x : {1.0, 3.0}) note(T(x), MI_SNARE, 0, 0.1, 0.45);
  if (bar % 8 == 7) note(T(2), MI_CYMBAL, 0, 2 * beat, 1);
  if (bar < 2) { b.bar++; return; }
  if (bar % 2 == 0) {
    for (int k : {0, 2, 4}) note(T(0), b.stab, deg(ch + k), 1.3 * beat, 0.8);
    for (int k : {0, 2, 4}) note(T(0), b.choir, deg(ch + k), 7.5 * beat, b.choirV);
  }
  if (fierce > 1) for (int k : {0, 2, 4}) note(T(2.5), b.stab, deg(ch + k), 0.4 * beat, 0.6);
  const int ph = bar % 16;
  if ((ph >= 4 && ph < 8) || (ph >= 12 && ph < 16) || (fierce > 1 && ph >= 8 && ph < 12)) {
    double at = 0;
    for (auto& [st, len] : b.motif) { if (at < 4) note(T(at), b.lead, deg(ch + 7 + (int)st + (ph >= 12 ? 2 : 0)) + b.leadUp, len * beat, 0.9); at += len; }
  }
  b.bar++;
}
static std::vector<MusicNote> composeBattleEx(const std::string& style, u32 seed, int bars, double* beat, int* root) {
  auto t = mtables();
  auto it = t->styles.find(style.substr(0, style.find(':')));
  Rng r(seed);
  Battle b;
  battleSetup(b, it != t->styles.end() ? &it->second : nullptr, r);
  if (beat) *beat = 60 / b.bpm;
  if (root) *root = b.root;
  std::vector<MusicNote> out;
  double tt = 0;
  for (int i = 0; i < bars; i++) { b.hp = i >= bars / 2 ? 0.4f : 1.f; battleBarNotes(b, tt, r, out); tt += 4 * 60 / b.bpm; }
  std::stable_sort(out.begin(), out.end(), [](const MusicNote& a, const MusicNote& c) { return a.t < c.t; });
  return out;
}
std::vector<MusicNote> composeBattle(const std::string& style, u32 seed, int bars) { return composeBattleEx(style, seed, bars, nullptr, nullptr); }
std::vector<MusicNote> composeFanfare(int root) {
  std::vector<MusicNote> o;
  const double beat = 0.5;
  auto note = [&](double k, int ins, double m, double d, double v) { o.push_back({k * beat, (u8)ins, (u8)2, (float)m, (float)d, (float)v}); };
  const int up[4] = {0, 4, 7, 12};
  for (int i = 0; i < 4; i++) { note(i * 0.5, MI_BRASS, root + up[i], 0.45 * beat, 0.9); note(i * 0.5, MI_BRASS, root + up[i] - 12, 0.45 * beat, 0.6); }
  for (int s : {0, 4, 7, 12, 16}) note(2, MI_BRASS, root + s, 3.5 * beat, 0.8);
  for (int s : {0, 4, 7}) note(2, MI_CHOIR, root + s, 5 * beat, 0.9);
  for (int i = 0; i < 12; i++) note(i * 0.125, MI_TIMPANI, root - 12, 0.2, 0.3 + i * 0.05);
  note(2, MI_TIMPANI, root - 12, 1, 1);
  note(1.6, MI_CYMBAL, 0, 0.4, 1);
  note(2, MI_STRINGS, root - 12, 4 * beat, 1);
  return o;
}

// stingers in the key of the piece (root), on its beat; deck 2, times in seconds
const std::vector<std::string>& stingerNames() {
  static const std::vector<std::string> v = {"fanfare", "victory", "defeat", "danger", "discovery", "combat"};
  return v;
}
std::vector<MusicNote> composeStinger(const std::string& name, int root, double beat) {
  if (name == "fanfare" || name == "victory") return composeFanfare(root);
  std::vector<MusicNote> o;
  beat = std::clamp(beat, 0.3, 1.0);
  auto note = [&](double k, int ins, double m, double d, double v) { o.push_back({k * beat, (u8)ins, (u8)2, (float)m, (float)d, (float)v}); };
  if (name == "defeat") {   // a falling minor line over a low drone, a last soft chord
    const int down[4] = {7, 3, 0, -5};
    for (int i = 0; i < 4; i++) { note(i, MI_STRINGS, root + down[i], 0.95 * beat, 0.8); note(i, MI_CELLO, root + down[i], 0.95 * beat, 0.5); }
    for (int s : {0, 3, 7}) note(4, MI_CHOIR, root - 12 + s, 4 * beat, 0.7);
    note(4, MI_TIMPANI, root - 24, 1, 0.7);
    note(0, MI_DRONELOW, root - 24, 6 * beat, 0.6);
  } else if (name == "danger") {   // a low brass cluster, a timpani roll swelling into a hit, a cymbal swell
    for (int s : {-12, -11, -5}) note(0, MI_BRASS, root + s, 0.8 * beat, 0.85);
    for (int i = 0; i < 12; i++) note(1 + i * 0.125, MI_TIMPANI, root - 24, 0.12, 0.2 + i * 0.06);
    note(2.5, MI_TIMPANI, root - 24, 1, 1);
    note(1, MI_CYMBAL, 0, 1.4 * beat, 0.7);
    for (int s : {0, 1, 6}) note(2.5, MI_STRINGS, root - 12 + s, 1.5 * beat, 0.7);
  } else if (name == "discovery") {   // a celesta and harp rising, a bell
    const int up[6] = {0, 4, 7, 11, 14, 19};
    for (int i = 0; i < 6; i++) { note(i * 0.25, MI_CELESTA, root + 12 + up[i], 1.5, 0.6); note(i * 0.25 + 0.06, MI_HARP, root + up[i], 1.5, 0.45); }
    note(1.75, MI_BELL, root + 24, 2, 0.7);
    for (int s : {0, 4, 7}) note(1.5, MI_PAD, root + s, 4 * beat, 0.5);
  } else if (name == "combat") {   // taiko hits, a minor brass stab, a cymbal
    for (double x : {0.0, 0.5, 1.0}) note(x, MI_TAIKO, 36, 0.3, x == 1.0 ? 1 : 0.7);
    for (int s : {0, 3, 7, 12}) note(1, MI_BRASS, root + s, 0.6 * beat, 0.9);
    note(1, MI_CYMBAL, 0, 1.2, 0.8);
    note(1, MI_TIMPANI, root - 24, 0.6, 0.9);
  }
  return o;
}

std::vector<MusicNote> composeMusic(const std::string& styleIn, u32 seed, double* beatOut, int* rootOut) {
  auto t = mtables();
  auto colon = styleIn.find(':');
  std::string k = styleIn.substr(0, colon);
  auto it = t->styles.find(k);
  if (it == t->styles.end()) it = t->styles.find("day");
  if (it == t->styles.end()) return {};
  Mood M = colon != std::string::npos ? night(it->second) : it->second;
  if (M.form == "battle") return composeBattleEx(k, seed, 48, beatOut, rootOut);
  Composer c(M, seed);
  if (M.ambient) c.piece4();
  else if (M.edm) c.piece3();
  else if (M.form == "song" || (M.form.empty() && M.lead.empty() && M.lh.empty() && M.perc.empty() && M.padIns.empty())) c.piece1();
  else c.piece2();
  std::stable_sort(c.notes.begin(), c.notes.end(), [](const MusicNote& a, const MusicNote& b) { return a.t < b.t; });
  if (beatOut) *beatOut = c.beat;
  if (rootOut) *rootOut = c.root;
  return c.notes;
}
bool musicStyleExists(const std::string& s) { return mtables()->styles.count(s.substr(0, s.find(':'))) > 0; }
bool musicStyleHall(const std::string& s, float& wet, float& width) {
  auto t = mtables();
  auto it = t->styles.find(s.substr(0, s.find(':')));
  if (it == t->styles.end()) return false;
  wet = it->second.wet;
  width = it->second.width;
  return true;
}
std::vector<std::string> musicStyleNames() {
  std::vector<std::string> v;
  for (auto& [k, M] : mtables()->styles) v.push_back(k);
  return v;
}
std::vector<std::string> musicMoodNames() {
  std::vector<std::string> v;
  for (auto& [k, x] : mtables()->moods.items()) v.push_back(k);
  return v;
}
std::string musicPickStyle(const std::string& moodIn, float r) {
  auto t = mtables();
  const json& M = t->moods;
  auto split = [](const std::string& s) { std::vector<std::string> v; size_t a = 0; for (;;) { size_t b = s.find(':', a); v.push_back(s.substr(a, b - a)); if (b == std::string::npos) break; a = b + 1; } return v; };
  auto join = [](const std::vector<std::string>& v, size_t n) { std::string s; for (size_t i = 0; i < n; i++) s += (i ? ":" : "") + v[i]; return s; };
  auto pickFrom = [&](const json& e) -> std::string {
    if (e.is_string()) return e.get<std::string>();
    if (!e.is_object() || e.empty()) return "";
    float sum = 0;
    for (auto& [k, w] : e.items()) sum += w.is_number() ? w.get<float>() : 1.f;
    float x = r * sum;
    std::string last;
    for (auto& [k, w] : e.items()) { last = k; x -= w.is_number() ? w.get<float>() : 1.f; if (x < 0) return k; }
    return last;
  };
  // the most specific key there is: exact, the second segment as "*", then shorter; a ":night" with no key darkens it
  std::string mood = moodIn;
  bool night = false;
  auto lookup = [&](const std::vector<std::string>& segs, size_t n) -> std::string {
    std::vector<std::string> cands = {join(segs, n)};
    if (n >= 3) { auto w = segs; w[1] = "*"; cands.push_back(join(w, n)); }
    for (auto& c : cands)
      if (M.contains(c))
        if (std::string s = pickFrom(M[c]); !s.empty()) return s;
    return "";
  };
  if (mood.size() > 6 && mood.compare(mood.size() - 6, 6, ":night") == 0) {   // a night key of its own, else darkened
    std::vector<std::string> segs = split(mood);
    if (std::string s = lookup(segs, segs.size()); !s.empty()) return s;
    mood = mood.substr(0, mood.size() - 6);
    night = true;
  }
  std::vector<std::string> segs = split(mood);
  for (size_t n = segs.size(); n >= 1; n--)
    if (std::string s = lookup(segs, n); !s.empty()) return night && s.find(':') == std::string::npos ? s + ":night" : s;
  if (t->styles.count(moodIn.substr(0, moodIn.find(':')))) return moodIn;   // a style by its name ("forest", "forest:night")
  return "";
}

// ==== the director (game thread) ======================================================================================
struct MusicDirector::Impl {
  Send send;
  std::function<double()> clock;
  std::string moodAsked, styleNow;
  u32 seedBase = 0, seedNow = 0;
  int pieceN = 0;
  bool active = false, playing = false;
  std::vector<MusicNote> notes;
  size_t ni = 0;
  double start = 0, end = 0, wait = 0, lastNote = 0;
  double beat = 0.5;   // the piece's beat (s); a bar is 4
  int root = 53;
  int deck = 0;
  // the piece going out: still played until `until` (no notes from there on), its deck cleared at `clearAt`
  struct Out { std::vector<MusicNote> notes; size_t ni = 0; double start = 0, until = -1, clearAt = -1; int deck = 3; } out;
  struct Pending { bool on = false; std::string mood; u32 seed = 0; float fade = 0; } pending;   // at the piece's end
  float layerT[NLAYER] = {1, 1, 0, 0};
  float intensity = 0;
  Rng rng{(u32)(nowSeconds() * 1000) | 1};

  void deckTo(int d, float target, float ramp, double at = 0) { MusicCmd c; c.t = MusicCmd::Deck; c.deck = (u8)d; c.a = target; c.b = ramp; c.at = at; send(c); }
  void clearDeck(int d) { MusicCmd c; c.t = MusicCmd::Clear; c.deck = (u8)d; send(c); }
  void note(double at, const MusicNote& n, int d) {
    MusicCmd c; c.t = MusicCmd::Note; c.at = at; c.ins = n.ins; c.a = n.m; c.b = n.d; c.c = n.v; c.deck = (u8)d; c.layer = n.layer; send(c);
  }
  void schedule() {
    const double now = clock(), horizon = now + 2.5;
    while (ni < notes.size() && start + notes[ni].t < horizon) { auto& n = notes[ni++]; note(std::max(now + 0.02, start + n.t), n, deck); }
  }
  void finishOut() {
    if (out.until < 0) return;
    clearDeck(out.deck);
    out.notes.clear(); out.ni = 0; out.until = -1; out.clearAt = -1;
  }
  void scheduleOut() {
    if (out.until < 0) return;
    const double now = clock();
    if (now > out.clearAt + 0.1) { finishOut(); return; }
    while (out.ni < out.notes.size() && out.start + out.notes[out.ni].t < std::min(now + 2.5, out.until)) {
      auto& n = out.notes[out.ni++];
      note(std::max(now + 0.02, out.start + n.t), n, out.deck);
    }
  }
  // the piece playing goes out: from `at` (0 now) over `secs` on its deck; notes from `at` on are dropped; the other
  // deck is free. Never a cut mid-note: what sounds at `at` rings out under the fade.
  void fadeOut(double secs, double at = 0) {
    if (!playing) return;
    finishOut();
    const double from = at > 0 ? at : clock();
    out.notes.swap(notes); out.ni = ni; out.start = start; out.deck = deck;
    out.until = at > 0 ? at : from + secs;
    out.clearAt = from + std::max(0.05, secs);
    if (at > 0) { MusicCmd c; c.t = MusicCmd::ClearAfter; c.deck = (u8)deck; c.at = at; send(c); }
    deckTo(deck, 0, (float)std::max(0.05, secs), at);
    deck = deck == 0 ? 3 : 0;
    notes.clear(); ni = 0; playing = false;
  }
  void startPiece(float fadeIn, double at = 0) {
    Rng pr(hashCombine(seedBase, (u64)pieceN) & 0xffffffffu);
    styleNow = musicPickStyle(moodAsked, pr());
    if (styleNow.empty()) { KWARN("music: no mood or style '%s' (audio.list moods)", moodAsked.c_str()); active = false; return; }
    seedNow = (u32)(hashCombine(seedBase, (u64)pieceN * 7919 + 1) & 0xffffffffu) | 1;
    notes = composeMusic(styleNow, seedNow, &beat, &root);
    float wet = 0.5f, width = 0.4f;
    musicStyleHall(styleNow, wet, width);
    MusicCmd h; h.t = MusicCmd::Hall; h.a = wet; h.b = width; send(h);
    if (at > 0) deckTo(deck, 1, 0);   // a cut on the beat: in at once (nothing sounds on this deck before `at`)
    else if (fadeIn > 0) { deckTo(deck, 0, 0); deckTo(deck, 1, fadeIn); }
    else deckTo(deck, 1, 0);
    ni = 0;
    start = at > 0 ? at : clock() + 0.3;
    lastNote = notes.empty() ? 0 : notes.back().t;
    end = start + (notes.empty() ? 1 : lastNote + 6);
    playing = true;
    KLOG("music: %s -> %s (seed %u, %d notes, %.0f s, %.0f bpm%s)", moodAsked.c_str(), styleNow.c_str(), seedNow, (int)notes.size(), end - start,
         60 / beat, at > 0 ? ", on the bar" : "");
    schedule();
  }
  void layers() {
    auto sm = [](float a, float b, float x) { float t = std::clamp((x - a) / (b - a), 0.f, 1.f); return t * t * (3 - 2 * t); };
    const float want[NLAYER] = {1, 1 - 0.85f * sm(0.55f, 0.85f, intensity), sm(0.2f, 0.5f, intensity), sm(0.55f, 0.85f, intensity)};
    for (int l = 0; l < NLAYER; l++)
      if (std::abs(want[l] - layerT[l]) > 0.01f) {
        layerT[l] = want[l];
        MusicCmd c; c.t = MusicCmd::Layer; c.layer = (u8)l; c.a = want[l]; c.b = 1.2f; send(c);
      }
  }
};

MusicDirector::MusicDirector(Send send, std::function<double()> clock) : m(std::make_unique<Impl>()) {
  m->send = std::move(send);
  m->clock = std::move(clock);
}
MusicDirector::~MusicDirector() = default;
double MusicDirector::nextBoundary(int kind, double after) const {
  const Impl& d = *m;
  if (!d.playing) return 0;
  if (kind >= 3) return std::max(after, d.start + d.lastNote);
  const double len = kind == 1 ? d.beat : 4 * d.beat;
  return d.start + std::max(0.0, std::ceil((after - d.start) / len - 1e-9)) * len;
}
void MusicDirector::play(const std::string& mood, u32 seed, float fade, int sync) {
  if (mood.empty() || mood == "off") { stop(fade); return; }
  Impl& d = *m;
  d.pending.on = false;
  if (sync >= 3 && d.playing) {   // when the piece ends (the next starts without the usual breath)
    d.pending = {true, mood, seed, fade};
    return;
  }
  const double at = sync >= 1 && d.playing ? nextBoundary(sync, d.clock() + 0.15) : 0;
  d.moodAsked = mood;
  d.seedBase = seed ? seed : (u32)(d.rng() * 4e9f) | 1;
  d.pieceN = 0;
  d.active = true;
  bool was = d.playing;
  if (at > 0) {
    d.fadeOut(std::min<double>(fade, 2 * d.beat), at);   // the old piece rings out over about two beats
    d.startPiece(0, at);
  } else {
    d.fadeOut(fade);
    d.startPiece(was ? fade : std::min(fade, 1.5f));
  }
}
void MusicDirector::stop(float fade, double at) {
  m->active = false;
  m->pending.on = false;
  m->fadeOut(fade, at);
}
void MusicDirector::stinger(const std::string& name, int sync) {
  Impl& d = *m;
  auto notes = composeStinger(name, d.playing ? d.root + (d.root < 48 ? 12 : 0) : 53, d.playing ? d.beat : 0.5);
  if (notes.empty()) { KWARN("music: no stinger '%s' (fanfare victory defeat danger discovery combat)", name.c_str()); return; }
  const double now = d.clock() + 0.15;
  const double at = sync >= 1 && d.playing ? nextBoundary(std::min(sync, 2), now) : now;
  d.deckTo(2, 1, 0);
  for (auto& n : notes) d.note(at + n.t, n, 2);
}
void MusicDirector::setIntensity(float x) {
  m->intensity = std::clamp(x, 0.f, 1.f);
  m->layers();
}
json MusicDirector::info() const {
  const Impl& d = *m;
  const double now = d.clock();
  json j = {{"mood", d.active ? d.moodAsked : ""}, {"style", d.playing ? d.styleNow : ""}, {"playing", d.playing}, {"intensity", d.intensity},
            {"layers", std::vector<float>(d.layerT, d.layerT + NLAYER)}};
  if (d.playing) {
    j["bpm"] = 60 / d.beat;
    j["beat"] = d.beat;
    j["bar"] = 4 * d.beat;
    j["position"] = now - d.start;
    j["barIndex"] = (int)std::floor((now - d.start) / (4 * d.beat));
    j["nextBar"] = nextBoundary(2, now);
    j["nextBeat"] = nextBoundary(1, now);
    j["start"] = d.start;
    j["root"] = d.root;
  }
  if (d.pending.on) j["pending"] = d.pending.mood;
  return j;
}
void MusicDirector::update(double dt) {
  Impl& d = *m;
  d.scheduleOut();
  if (d.playing) {
    d.schedule();
    if (d.pending.on && d.clock() > d.start + d.lastNote - 0.2) {   // the piece's last chord: the next mood starts on it
      Impl::Pending p = d.pending;
      d.pending.on = false;
      d.moodAsked = p.mood;
      d.seedBase = p.seed ? p.seed : (u32)(d.rng() * 4e9f) | 1;
      d.pieceN = 0;
      const double at = d.start + d.lastNote;
      d.fadeOut(std::max(1.0f, p.fade), at);
      d.startPiece(0, std::max(at, d.clock() + 0.05));
    } else if (d.clock() > d.end) {   // a piece over: the next for the mood after a breath
      d.playing = false;
      d.pieceN++;
      d.wait = gapMin + d.rng() * std::max(0.f, gapMax - gapMin);
    }
  } else if (d.active) {
    d.wait -= dt;
    if (d.wait <= 0) d.startPiece(0);
  }
}
std::string MusicDirector::mood() const { return m->active ? m->moodAsked : std::string(); }
std::string MusicDirector::style() const { return m->playing ? m->styleNow : std::string(); }
u32 MusicDirector::seed() const { return m->seedNow; }
bool MusicDirector::playing() const { return m->playing; }
double MusicDirector::pieceTime() const { return m->playing ? std::max(0.0, m->clock() - m->start) : 0; }
double MusicDirector::pieceLength() const { return m->playing ? m->end - m->start : 0; }

}  // namespace kosmos::snd
