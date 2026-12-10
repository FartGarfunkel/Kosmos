// audio_test.cpp: offline scenario renders through a private mixer (not the device's), with measurements, and the
// mixer benchmark. `audio.test <scenario|all> [outdir]` writes a WAV per scenario and answers with the numbers:
//   reverb     an impulse in the outdoors / forest / room / cave acoustics: RT60 (T20), the tail's level, early taps
//   occlusion  pink-ish noise 12 m away, clear / behind a thin wall / thick rock / with an opening: dB and cutoff
//   steps      eight footsteps on grass and on ice through the feel path: level, brightness, takes (no repeats)
//   car        the engine revving 900 -> 6500 rpm and off the throttle: the firing frequency tracked, levels
//   rain       light and heavy rain, in the open and under a roof: level and brightness
//   music      a change of mood asked mid-bar with MusicSync::Bar: where the new piece starts vs the bar line
//   bench      64 voices (3D gains, filters, sends, 8 with their own effects), the reverb and bus effects: CPU
#include <algorithm>
#include <cmath>

#include "app.h"
#include "audio_internal.h"

namespace kosmos {
namespace aud {
namespace {

struct Offline {
  Mixer m;
  std::vector<std::shared_ptr<Buffer>> keep;
  std::vector<std::shared_ptr<Gen>> gens;
  int handle = 1;
  Offline() { mixerDefaults(m); }
  const Buffer* buf(std::vector<float> d, int ch = 1) {
    auto b = std::make_shared<Buffer>();
    b->d = std::move(d);
    b->ch = ch;
    keep.push_back(b);
    return b.get();
  }
  int play(const Buffer* b, float gL, float gR, float send, float lp = 0, bool loop = false, AudioBus bus = AudioBus::Sfx, float delay = 0) {
    Cmd c;
    c.t = Cmd::Play;
    c.handle = handle++;
    c.buf = b;
    c.bus = (u8)bus;
    c.gL = gL;
    c.gR = gR;
    c.send = send;
    c.lp = lp;
    c.loop = loop;
    c.spatial = true;
    c.delay = delay;
    m.command(c);
    return c.handle;
  }
  int playGen(std::shared_ptr<Gen> g, float gain, float send, AudioBus bus = AudioBus::Sfx) {
    gens.push_back(g);
    Cmd c;
    c.t = Cmd::Play;
    c.handle = handle++;
    c.gen = g.get();
    c.bus = (u8)bus;
    c.gL = c.gR = gain;
    c.send = send;
    c.loop = true;
    c.spatial = true;
    m.command(c);
    return c.handle;
  }
  void env(const EnvParams& p) { m.env->set(p); m.env->cur = p; m.talkDuck = p.talkDuck; }
  std::vector<float> render(double seconds, const std::function<void(double)>& tick = nullptr) {
    std::vector<float> out((size_t)(seconds * SR) * 2, 0.f);
    const int step = 480;   // 10 ms
    for (size_t i = 0; i < out.size() / 2; i += step) {
      if (tick) tick((double)i / SR);
      Cmd c;
      while (m.q.pop(c)) m.command(c);
      m.mixBlock(out.data() + 2 * i, (int)std::min<size_t>(step, out.size() / 2 - i));
    }
    return out;
  }
};

std::vector<float> mono(const std::vector<float>& st) {
  std::vector<float> m(st.size() / 2);
  for (size_t i = 0; i < m.size(); i++) m[i] = 0.5f * (st[2 * i] + st[2 * i + 1]);
  return m;
}
double rmsDb(const std::vector<float>& x, size_t a = 0, size_t b = SIZE_MAX) {
  b = std::min(b, x.size());
  double e = 0;
  for (size_t i = a; i < b; i++) e += (double)x[i] * x[i];
  return b > a ? 10 * std::log10(std::max(1e-20, e / (b - a))) : -200;
}
double peakDb(const std::vector<float>& x) {
  float p = 0;
  for (float v : x) p = std::max(p, std::abs(v));
  return 20 * std::log10(std::max(1e-10f, p));
}
// the power spectrum, averaged over 4096-point Hann windows
std::vector<double> spectrum(const std::vector<float>& x, size_t a = 0, size_t b = SIZE_MAX) {
  const int N = 4096;
  b = std::min(b, x.size());
  std::vector<double> P(N / 2, 0.0);
  int frames = 0;
  for (size_t s = a; s + N <= b; s += N / 2, frames++) {
    std::vector<float> re(N), im(N, 0.f);
    for (int i = 0; i < N; i++) re[i] = x[s + i] * (0.5f - 0.5f * std::cos(2 * (float)PI * i / (N - 1)));
    snd::fft(re, im, false);
    for (int i = 0; i < N / 2; i++) P[i] += (double)re[i] * re[i] + (double)im[i] * im[i];
  }
  if (frames) for (double& v : P) v /= frames;
  return P;
}
double centroid(const std::vector<double>& P) {
  double num = 0, den = 0;
  for (size_t i = 1; i < P.size(); i++) { double f = i * (double)SR / 4096; num += f * P[i]; den += P[i]; }
  return den > 0 ? num / den : 0;
}
// the frequency where `b` has fallen 3 dB more below `a` than it is at 200-400 Hz (a's spectrum the reference)
double cutoff3dB(const std::vector<double>& a, const std::vector<double>& b) {
  auto band = [&](const std::vector<double>& P, double f0, double f1) {
    double e = 0;
    for (size_t i = (size_t)(f0 * 4096 / SR); i < (size_t)(f1 * 4096 / SR) && i < P.size(); i++) e += P[i];
    return e;
  };
  const double ref = 10 * std::log10(std::max(1e-30, band(b, 200, 400)) / std::max(1e-30, band(a, 200, 400)));
  for (double f = 300; f < 20000; f *= 1.06) {
    const double r = 10 * std::log10(std::max(1e-30, band(b, f, f * 1.06)) / std::max(1e-30, band(a, f, f * 1.06)));
    if (r < ref - 3) return f;
  }
  return 20000;
}
// RT60 from the Schroeder backward integral, fitted between -5 and -25 dB (T20 x 3); 0 if it never falls that far
double rt60(const std::vector<float>& x, size_t from) {
  std::vector<double> edc(x.size() - from, 0.0);
  double acc = 0;
  for (size_t i = x.size(); i-- > from;) { acc += (double)x[i] * x[i]; edc[i - from] = acc; }
  if (edc.empty() || edc[0] <= 0) return 0;
  double t5 = -1, t25 = -1;
  for (size_t i = 0; i < edc.size(); i++) {
    double db = 10 * std::log10(std::max(1e-30, edc[i] / edc[0]));
    if (t5 < 0 && db <= -5) t5 = (double)i / SR;
    if (t25 < 0 && db <= -25) { t25 = (double)i / SR; break; }
  }
  return t5 >= 0 && t25 > t5 ? (t25 - t5) * 3 : 0;
}
std::vector<float> noise(double seconds, u32 seed, float pinkish = 0.5f) {
  snd::Rng r(seed);
  std::vector<float> d((size_t)(seconds * SR));
  float lp = 0;
  for (float& v : d) { float w = r.pm(); lp += (w - lp) * 0.3f; v = (w * (1 - pinkish) + lp * pinkish * 2.5f) * 0.3f; }
  return d;
}
EnvParams presetEnv(const std::string& name) {   // the engine's presets (audio_env.cpp) with taps from a typical space
  EnvParams p;
  const float walls = name == "forest" ? 12.f : name == "room" ? 3.f : name == "cave" ? 14.f : name == "hall" ? 10.f : 0.f;
  envPreset(name, p, walls);
  return p;
}

json testReverb(const std::string& dir) {
  json out = json::object();
  for (const char* name : {"outdoors", "forest", "room", "hall", "cave"}) {
    Offline o;
    o.env(presetEnv(name));
    std::vector<float> click(480, 0.f);
    snd::Rng r(7);
    for (int i = 0; i < 240; i++) click[i] = r.pm() * (1 - i / 240.f);   // a 5 ms burst
    o.play(o.buf(click), 0.7f, 0.7f, 0.5f);
    auto st = o.render(4.0);
    auto m = mono(st);
    audio::writeWav(dir + "/reverb_" + name + ".wav", st, 2, SR);
    const size_t d = (size_t)(0.01 * SR);
    out[name] = {{"rt60_s", rt60(m, d)}, {"tail_100ms_to_1s_db", rmsDb(m, SR / 10, SR) - rmsDb(m, 0, d)}, {"tail_at_1s_db", rmsDb(m, SR, SR + SR / 10) - rmsDb(m, 0, d)},
                 {"early_taps", presetEnv(name).taps}};
  }
  return out;
}

json testOcclusion(const std::string& dir) {
  // the voice's gain and cutoff as place() sets them for an occlusion value (audio_env.cpp: occ -> -15 dB, 20 kHz * 0.035^occ)
  auto run = [&](float occ, const char* tag, std::vector<float>* monoOut) {
    Offline o;
    o.env(presetEnv("outdoors"));
    PlayParams p;
    p.minDistance = 2;
    const float att = distanceGain(12, p), g = att * std::pow(10.f, -occ * 15.f / 20.f);
    const float lp = std::max(900.f, std::min(20000.f * std::exp(-12.f / 600.f), 20000.f * std::pow(0.035f, occ)));
    o.play(o.buf(noise(3, 11)), g, g, 0.15f, occ > 0 ? lp : std::max(900.f, 20000.f * std::exp(-12.f / 600.f)), true);
    auto st = o.render(3);
    audio::writeWav(dir + "/occlusion_" + tag + ".wav", st, 2, SR);
    *monoOut = mono(st);
    return lp;
  };
  std::vector<float> clear, thin, thick, open;
  run(0, "clear", &clear);
  float lpThin = run(0.62f, "thin_wall", &thin), lpThick = run(1.0f, "thick_rock", &thick), lpOpen = run(0.32f, "opening", &open);
  auto Pc = spectrum(clear, SR / 2), Pt = spectrum(thin, SR / 2), Pk = spectrum(thick, SR / 2), Po = spectrum(open, SR / 2);
  const double c0 = rmsDb(clear, SR / 2);
  return json{{"clear", {{"rms_db", c0}, {"centroid_hz", centroid(Pc)}}},
              {"thin_wall", {{"occ", 0.62}, {"drop_db", c0 - rmsDb(thin, SR / 2)}, {"lp_hz", lpThin}, {"measured_cutoff_hz", cutoff3dB(Pc, Pt)}, {"centroid_hz", centroid(Pt)}}},
              {"thick_rock", {{"occ", 1.0}, {"drop_db", c0 - rmsDb(thick, SR / 2)}, {"lp_hz", lpThick}, {"measured_cutoff_hz", cutoff3dB(Pc, Pk)}, {"centroid_hz", centroid(Pk)}}},
              {"opening", {{"occ", 0.32}, {"drop_db", c0 - rmsDb(open, SR / 2)}, {"lp_hz", lpOpen}, {"measured_cutoff_hz", cutoff3dB(Pc, Po)}, {"centroid_hz", centroid(Po)}}}};
}

json testSteps(const std::string& dir) {
  json out = json::object();
  for (const char* surf : {"grass", "ice"}) {
    const std::string name = std::string(surf) + ".step";
    snd::SynthInfo si;
    snd::synthInfo(name, si);
    Offline o;
    o.env(presetEnv("outdoors"));
    Rng rng(3);
    int last = -1, repeats = 0;
    std::vector<int> takes;
    std::vector<float> pitches;
    for (int k = 0; k < 8; k++) {   // the take rule of resolve(): random, never the last one
      int t = (int)(rng.next() % (u64)std::max(1, si.takes - 1));
      if (si.takes > 1) t = t >= last ? t + 1 : t;
      repeats += t == last;
      last = t;
      takes.push_back(t);
      const float pitch = 1.f + (float)rng.range(-0.05, 0.05), vol = (float)rng.range(0.84, 1.0) * 0.42f * si.gain;
      pitches.push_back(pitch);
      auto d = snd::synthRender(name, t, (u32)t * 7919u + 1);
      if (pitch != 1.f) {   // as the voice's rate would
        std::vector<float> r((size_t)(d.size() / pitch));
        for (size_t i = 0; i < r.size(); i++) { double x = i * pitch; size_t a = (size_t)x; r[i] = a + 1 < d.size() ? d[a] + (d[a + 1] - d[a]) * (float)(x - a) : 0.f; }
        d.swap(r);
      }
      o.play(o.buf(d), vol, vol, 0.2f, 0, false, AudioBus::Sfx, 0.05f + k * 0.42f);   // a walk: 0.42 s a stride
    }
    auto st = o.render(4);
    audio::writeWav(dir + "/steps_" + surf + ".wav", st, 2, SR);
    auto m = mono(st);
    auto one = snd::synthRender(name, 0, 1);
    size_t len = 0;
    for (size_t i = 0; i < one.size(); i++) if (std::abs(one[i]) > 0.01f) len = i;
    auto P = spectrum(m);
    auto band = [&](double f0, double f1) { double e = 0; for (size_t i = (size_t)(f0 * 4096 / SR); i < (size_t)(f1 * 4096 / SR) && i < P.size(); i++) e += P[i]; return e; };
    size_t pk = 0;   // the attack: the first step's time to its peak
    for (size_t i = 0; i < one.size(); i++) if (std::abs(one[i]) > std::abs(one[pk])) pk = i;
    out[surf] = {{"recipe", name}, {"takes_available", si.takes}, {"takes_played", takes}, {"repeats", repeats}, {"pitches", pitches},
                 {"peak_db", peakDb(m)}, {"rms_db", rmsDb(m)}, {"centroid_hz", centroid(P)}, {"step_length_ms", len * 1000.0 / SR},
                 {"high_4k_12k_vs_low_60_500_db", 10 * std::log10(std::max(1e-30, band(4000, 12000)) / std::max(1e-30, band(60, 500)))},
                 {"attack_ms", pk * 1000.0 / SR}};
  }
  return out;
}

json testCar(const std::string& dir) {
  EngineSound es;
  auto d = renderGen("engine", 6, [&](Gen& g, double t) {
    if (t < 0.5) { es.rpm = 900; es.throttle = 0; }
    else if (t < 3.5) { es.throttle = 1; es.rpm = 900 + (float)(t - 0.5) / 3.f * 5600; }
    else { es.throttle = 0; es.rpm = std::max(900.f, 6500 - (float)(t - 3.5) * 2400); }
    es.load = es.throttle * (1.1f - 0.4f * es.rpm / 6500);
    genSetEngine(g, es);
  });
  audio::writeWav(dir + "/car_rev.wav", d, 1, SR);
  // the firing frequency: autocorrelation of 80 ms windows (rpm/60 x 2 for four cylinders)
  json track = json::array();
  for (double t : {0.3, 1.0, 2.0, 3.0, 3.4, 4.5}) {
    const size_t a = (size_t)(t * SR), N = (size_t)(0.08 * SR);
    if (a + N + SR / 20 > d.size()) continue;
    double best = -1;
    int lag = 0;
    for (int L = SR / 450; L < SR / 20; L++) {
      double s = 0, e1 = 0, e2 = 0;
      for (size_t i = 0; i < N; i++) { s += (double)d[a + i] * d[a + i + L]; e1 += (double)d[a + i] * d[a + i]; e2 += (double)d[a + i + L] * d[a + i + L]; }
      double c = s / std::sqrt(std::max(1e-12, e1 * e2));
      if (c > best) { best = c; lag = L; }
    }
    const double rpm = t < 0.5 ? 900 : t < 3.5 ? 900 + (t - 0.5) / 3 * 5600 : std::max(900.0, 6500 - (t - 3.5) * 2400);
    track.push_back({{"t", t}, {"rpm", rpm}, {"expected_hz", rpm / 60 * 2}, {"measured_hz", lag ? (double)SR / lag : 0}, {"correlation", best},
                     {"rms_db", rmsDb(d, a, a + N)}});
  }
  return json{{"track", track}, {"idle_rms_db", rmsDb(d, SR / 10, SR / 2)}, {"full_rms_db", rmsDb(d, (size_t)(3.0 * SR), (size_t)(3.5 * SR))},
              {"overrun_rms_db", rmsDb(d, (size_t)(4.0 * SR), (size_t)(5.0 * SR))}};
}

json testRain(const std::string& dir) {
  json out = json::object();
  struct C { const char* tag; float in, roof; } cs[] = {{"light_open", 0.25f, 0}, {"heavy_open", 0.9f, 0}, {"heavy_roof", 0.9f, 1}};
  for (auto& c : cs) {
    auto d = renderGen("rain", 4, [&](Gen& g, double) { genSetRain(g, c.in, c.roof); });
    audio::writeWav(dir + "/rain_" + c.tag + ".wav", d, 1, SR);
    auto P = spectrum(d, SR);
    out[c.tag] = {{"rms_db", rmsDb(d, SR)}, {"peak_db", peakDb(d)}, {"centroid_hz", centroid(P)}};
  }
  auto w = renderGen("wind", 4, [&](Gen& g, double t) { genSetWind(g, t < 2 ? 6.f : 24.f); });
  audio::writeWav(dir + "/wind_6_then_24.wav", w, 1, SR);
  out["wind"] = {{"rms_6ms_db", rmsDb(w, SR / 2, 2 * SR)}, {"rms_24ms_db", rmsDb(w, (size_t)(2.5 * SR), 4 * SR)}};
  return out;
}

json testMusic(const std::string& dir) {
  Offline o;
  snd::MusicDirector md([&](const snd::MusicCmd& c) { Cmd x; x.t = Cmd::Music; x.mus = c; o.m.command(x); },
                        [&] { return o.m.frames.load() / (double)SR; });
  md.play("forest", 1234, 0.5f, 0);
  json asked, after;
  bool askedDone = false;
  double askT = 0;
  auto st = o.render(16, [&](double t) {
    md.update(0.01);
    if (!askedDone && t >= 6.37) {   // mid-bar on purpose
      askedDone = true;
      askT = o.m.frames.load() / (double)SR;
      asked = md.info();
      md.play("battle", 99, 2, 2);
      after = md.info();
    }
  });
  audio::writeWav(dir + "/music_bar_transition.wav", st, 2, SR);
  const double oldStart = asked.value("start", 0.0), bar = asked.value("bar", 0.0), newStart = after.value("start", 0.0);
  const double bars = bar > 0 ? (newStart - oldStart) / bar : 0;
  auto m = mono(st);
  // the onset: the first 10 ms block after the boundary that is louder than the block before it by 3 dB
  double onset = 0;
  for (size_t i = (size_t)((newStart - 0.05) * SR); i + 960 < m.size() && i < (size_t)((newStart + 0.5) * SR); i += 480)
    if (rmsDb(m, i + 480, i + 960) > rmsDb(m, i, i + 480) + 3) { onset = (i + 480) / (double)SR; break; }
  return json{{"asked_at", askT}, {"old_piece_start", oldStart}, {"bar_s", bar}, {"bpm_before", asked.value("bpm", 0.0)}, {"new_piece_start", newStart},
              {"bars_from_old_start", bars}, {"off_the_bar_ms", (bars - std::round(bars)) * bar * 1000}, {"wait_s", newStart - askT},
              {"onset_after_boundary_ms", onset > 0 ? (onset - newStart) * 1000 : -1}, {"style_after", after.value("style", "")}};
}

json bench(int nv, double seconds) {
  std::vector<std::shared_ptr<afx::Chain>> chains;   // (outlives the mixer that points at them)
  Offline o;
  o.env(presetEnv("cave"));
  std::vector<const Buffer*> bufs;
  for (const char* n : {"stone.step", "fx.splash", "fx.fire_crackle", "fx.thud", "metal.place", "fx.gust"}) {
    auto d = snd::synthRender(n, 0, 1);
    if (d.size() > 100) bufs.push_back(o.buf(d));
  }
  bufs.push_back(o.buf(noise(2, 5)));
  for (int i = 0; i < nv; i++) {
    const float g = 0.02f + 0.01f * (i % 5);
    int h = o.play(bufs[i % bufs.size()], g, g * 0.7f, 0.3f, i % 3 ? 1500.f + i * 100 : 0.f, true);
    (void)h;
  }
  for (int i = 0; i < 8; i++) {   // eight with their own effects
    auto ch = afx::parseChain("lowpass cutoff=1200 | distortion drive=0.3");
    Cmd c;
    c.t = Cmd::Play;
    c.handle = o.handle++;
    c.buf = bufs[i % bufs.size()];
    c.chain = ch.get();
    c.gL = c.gR = 0.02f;
    c.send = 0.2f;
    c.loop = true;
    chains.push_back(ch);
    o.m.command(c);
  }
  o.m.busFx[2][0] = afx::make("compressor", json::object()).release();
  o.m.busFx[0][0] = afx::make("limiter", json::object()).release();
  std::vector<float> out((size_t)(SR / 100) * 2);
  const int blocks = (int)(seconds * 100);
  double worst = 0;
  const double t0 = nowSeconds();
  for (int b = 0; b < blocks; b++) {
    const double a = nowSeconds();
    o.m.mixBlock(out.data(), SR / 100);
    worst = std::max(worst, nowSeconds() - a);
  }
  const double took = nowSeconds() - t0;
  return json{{"voices", o.m.active.load()}, {"seconds_mixed", seconds}, {"cpu_ms", took * 1000}, {"percent_of_realtime", took / seconds * 100},
              {"per_10ms_block_us", took / blocks * 1e6}, {"worst_block_us", worst * 1e6}};
}

}  // namespace

void registerAudioTests() {
  registerCommand("audio.test", "audio.test <reverb|occlusion|steps|car|rain|music|bench|all> [outdir]: offline renders through a private mixer, WAVs + measurements",
                  [](const std::vector<std::string>& a) -> json {
    const std::string what = a.size() >= 2 ? a[1] : "all";
    const std::string dir = a.size() >= 3 ? a[2] : paths::userFile("audio_test");
    json out = json::object();
    const double t0 = nowSeconds();
    if (what == "reverb" || what == "all") out["reverb"] = testReverb(dir);
    if (what == "occlusion" || what == "all") out["occlusion"] = testOcclusion(dir);
    if (what == "steps" || what == "all") out["steps"] = testSteps(dir);
    if (what == "car" || what == "all") out["car"] = testCar(dir);
    if (what == "rain" || what == "all") out["rain"] = testRain(dir);
    if (what == "music" || what == "all") out["music"] = testMusic(dir);
    if (what == "bench" || what == "all") out["bench64"] = bench(64, 10);
    out["dir"] = dir;
    out["ms"] = (nowSeconds() - t0) * 1000;
    return out;
  });
  registerCommand("audio.bench", "audio.bench [voices=64] [seconds=10]: the mixer's CPU cost offline", [](const std::vector<std::string>& a) -> json {
    return bench(a.size() >= 2 ? std::atoi(a[1].c_str()) : 64, a.size() >= 3 ? std::strtod(a[2].c_str(), nullptr) : 10);
  });
}

}  // namespace aud
}  // namespace kosmos
