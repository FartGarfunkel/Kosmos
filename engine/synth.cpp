// synth.cpp: see synth.h. Ported from DokuQuest's audio/dsp.cpp, babble.cpp, sfxlib.cpp and bed.cpp (the owner's own
// synth): the DSP and the recipes are kept sample for sample; what tied them to the block world (materials of blocks,
// resource-pack profiles, the world's scene) is gone.
#include "synth.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace kosmos::snd {

static constexpr double DPI = 3.14159265358979323846;
static constexpr float TAUF = 6.28318530717958647692f;

u32 seedFromString(const std::string& str) {
  std::string s = str;
  while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
  size_t b = 0;
  while (b < s.size() && isspace((unsigned char)s[b])) b++;
  s = s.substr(b);
  bool num = !s.empty() && (isdigit((unsigned char)s[0]) || (s[0] == '-' && s.size() > 1));
  for (size_t i = 1; num && i < s.size(); i++) num = isdigit((unsigned char)s[i]);
  if (num && s.size() < 11) {
    long long v = std::stoll(s);
    if (std::llabs(v) < (1ll << 31)) return (u32)(i32)v;
  }
  u32 h = 2166136261u;
  for (unsigned char c : s) { h ^= c; h *= 16777619u; }
  return h;
}

// ---- biquads ----------------------------------------------------------------------------------------------------------
char bqType(const std::string& t) {
  if (t == "lp" || t == "lowpass") return 'l';
  if (t == "hp" || t == "highpass") return 'h';
  return 'b';
}
void Biquad::set(char type, double f, double Q, double sr) {
  double w0 = 2 * DPI * std::min(f, sr * 0.45) / sr, cs = std::cos(w0), sn = std::sin(w0), al = sn / (2 * Q);
  double B0, B1, B2, A0, A1, A2;
  if (type == 'l') { B0 = (1 - cs) / 2; B1 = 1 - cs; B2 = (1 - cs) / 2; A0 = 1 + al; A1 = -2 * cs; A2 = 1 - al; }
  else if (type == 'h') { B0 = (1 + cs) / 2; B1 = -(1 + cs); B2 = (1 + cs) / 2; A0 = 1 + al; A1 = -2 * cs; A2 = 1 - al; }
  else { B0 = al; B1 = 0; B2 = -al; A0 = 1 + al; A1 = -2 * cs; A2 = 1 - al; }
  b0 = B0 / A0; b1 = B1 / A0; b2 = B2 / A0; a1 = A1 / A0; a2 = A2 / A0;
}
void Biquad::setWA(const std::string& type, double f, double Q, double sr) {
  char t = bqType(type);
  set(t, std::max(10.0, f), t == 'b' ? std::max(1e-4, Q) : std::pow(10.0, Q / 20.0), sr);
}

// ---- parameter automation -------------------------------------------------------------------------------------------
float Param::at(double t) {
  while (cur < ev.size() && ev[cur].t <= t) cur++;
  float v0 = init;
  double t0 = 0;
  if (cur > 0) { v0 = ev[cur - 1].v; t0 = ev[cur - 1].t; }
  if (cur < ev.size()) {
    const Ev& e = ev[cur];
    if (e.kind == 1) { double u = (t - t0) / std::max(1e-9, e.t - t0); return (float)(v0 + (e.v - v0) * u); }
    if (e.kind == 2 && v0 * e.v > 0) { double u = (t - t0) / std::max(1e-9, e.t - t0); return (float)(v0 * std::pow((double)e.v / v0, u)); }
  }
  return v0;
}

// ---- oscillators ------------------------------------------------------------------------------------------------------
int Osc::typeOf(const std::string& s) { return s == "square" ? 1 : s == "sawtooth" ? 2 : s == "triangle" ? 3 : 0; }
static inline float blep(double t, double dt) {
  if (t < dt) { t /= dt; return (float)(t + t - t * t - 1); }
  if (t > 1 - dt) { t = (t - 1) / dt; return (float)(t * t + t + t + 1); }
  return 0;
}
float Osc::next(double freq) {
  double dt = std::min(0.5, std::abs(freq) / SR);
  float y;
  switch (type) {
    case 1: y = (ph < 0.5 ? 1.f : -1.f) + blep(ph, dt) - blep(std::fmod(ph + 0.5, 1.0), dt); break;
    case 2: y = (float)(2 * ph - 1) - blep(ph, dt); break;
    case 3: y = (float)(ph < 0.5 ? 4 * ph - 1 : 3 - 4 * ph); break;
    case 4: {
      double u = std::fmod(freq, 1.0);
      if (u < 0) u += 1;
      y = (float)(std::sin(2 * DPI * ph) + u * std::sin(2 * DPI * (ph + freq / SR)));
      break;
    }
    case 5: {
      double df = std::abs(freq) / SR * 4294967296.0;
      ibph += (unsigned long long)(df > 1 ? df : 1);
      y = (float)((ibph & 0x80000000ull) ? -0.95 : 0.95);
      break;
    }
    case 6: {
      double P = SR / std::max(1e-3, std::abs(freq));
      ibph += (unsigned long long)std::llround(4294967296.0 / P);
      integ += ((ibph & 0x80000000ull) ? -1.0 : 1.0);
      double saw = integ * (P > 1 ? 1.0 / P : 1.0) * 2.0 - 1.0;
      if (saw != saw || saw > 4 || saw < -4) { integ = 0; saw = 0; }
      y = (float)(2 * saw - 1 + blep(0.0, 1.0 / P));
      break;
    }
    default: y = (float)std::sin(2 * DPI * ph);
  }
  ph += freq / SR;
  ph -= std::floor(ph);
  return y;
}

// ---- SndBuf -----------------------------------------------------------------------------------------------------------
void SndBuf::noise(double t0, double dur, char type, double f, double Q, double gain, const NoiseOpt& o) {
  int i0 = (int)std::floor(t0 * sr), n = (int)std::floor(dur * sr), len = (int)d.size();
  if (i0 < 0) i0 = 0;
  Biquad c, c2;
  c.set(type, f, Q, sr);
  if (o.two) c2.set(type, f, Q, sr);
  int att = std::max(1, (int)std::floor(o.att * sr));
  double k = std::log(1000.0) / std::max(1, n - att);
  double brown = 0;
  for (int i = 0; i < n && i0 + i < len; i++) {
    float x = r->pm();
    if (o.brown) { brown = (brown + x * 0.08) * 0.995; x = (float)(brown * 6); }
    float y = c.run(x);
    if (o.two) y = c2.run(y);
    double env = i < att ? (double)i / att : std::exp(-(i - att) * k * o.curve);
    if (o.sweep != 0 && (i & 63) == 0) {
      double sw = o.sweep > 0 ? o.sweep : std::max(0.05, 1.0 + o.sweep), nf = f * std::pow(sw, (double)i / n);
      Biquad nc;
      nc.set(type, nf, Q, sr);
      c.b0 = nc.b0; c.b1 = nc.b1; c.b2 = nc.b2; c.a1 = nc.a1; c.a2 = nc.a2;
    }
    d[i0 + i] += (float)(y * env * gain);
  }
}
void SndBuf::grains(double t0, double span, int count, double fLo, double fHi, double Q, double gain, const GrainOpt& o) {
  for (int k = 0; k < count; k++) {
    double t = t0 + std::pow((double)(*r)(), o.front) * span, f = fLo * std::pow(fHi / fLo, (double)(*r)());
    double g = gain * (0.35 + (*r)() * 0.65) * (o.fade ? 1 - (t - t0) / span * 0.7 : 1);
    double du = o.dMin + (*r)() * (o.dMax - o.dMin), q = Q * (0.7 + (*r)() * 0.6);
    NoiseOpt no;
    no.att = 0.0006f;
    noise(t, du, o.type, f, q, g, no);
  }
}
void SndBuf::modes(double t0, const std::vector<Mode>& list, double gain, double droop) {
  int i0 = (int)std::floor(t0 * sr), len = (int)d.size();
  if (i0 >= len) return;
  for (const Mode& m : list) {
    double ph = (*r)() * DPI * 2, w = 2 * DPI * m.f / sr;
    int n = std::min(len - i0, (int)std::floor(m.dec * 7 * sr)), att = (int)std::floor(0.0015 * sr);
    double dk = std::exp(-1.0 / (m.dec * sr)), e = 1;
    for (int i = 0; i < n; i++) {
      d[i0 + i] += (float)(std::sin(ph + w * i * (1 + droop * i / n)) * e * (i < att ? (double)i / att : 1) * m.a * gain);
      e *= dk;
    }
  }
}
void SndBuf::thump(double t0, double f0, double f1, double dur, double gain) {
  int i0 = (int)std::floor(t0 * sr), n = (int)std::floor(dur * sr), len = (int)d.size();
  double ph = 0;
  for (int i = 0; i < n && i0 + i < len; i++) {
    double f = f0 * std::pow(f1 / f0, (double)i / n);
    ph += 2 * DPI * f / sr;
    d[i0 + i] += (float)(std::sin(ph) * std::exp(-i / (n * 0.28)) * std::min(1.0, i / (0.002 * sr)) * gain);
  }
}
void SndBuf::pluck(double t0, double f, double dur, double gain, double damp) {
  int L = std::max(2, (int)std::lround(sr / f)), i0 = (int)std::floor(t0 * sr), n = (int)std::floor(dur * sr), len = (int)d.size();
  std::vector<float> line(L);
  float lp = 0;
  for (int i = 0; i < L; i++) { lp += (r->pm() - lp) * 0.5f; line[i] = lp; }
  int p = 0;
  for (int i = 0; i < n && i0 + i < len; i++) {
    float a = line[p], b = line[(p + 1) % L];
    line[p] = (float)((a + b) * 0.5 * damp);
    d[i0 + i] += (float)(a * gain * std::min(1.0, (n - i) / (0.02 * sr)));
    p = (p + 1) % L;
  }
}

// vowel resonances: 3 formants (vox, voice) and 4 (throat) with their bandwidths
static const float* vowel3(char c) {
  static const float V[][3] = {{730, 1090, 2440}, {570, 840, 2410}, {300, 870, 2240}, {530, 1840, 2480},
                               {270, 2290, 3010}, {250, 1100, 2400}, {490, 1350, 1690}, {400, 1600, 2600}};
  const char* k = "aoueimry";
  const char* p = c ? strchr(k, c) : nullptr;
  return V[p ? p - k : 0];
}
static const float* vowel4(char c) {
  static const float V[][4] = {{730, 1090, 2440, 3400}, {570, 840, 2410, 3300}, {320, 870, 2240, 3200}, {530, 1840, 2480, 3500},
                               {280, 2250, 2900, 3600}, {500, 1400, 2450, 3400}, {480, 1300, 1650, 3200}, {260, 1000, 2300, 3200},
                               {280, 1600, 2500, 3300}, {660, 1700, 2400, 3400}};
  const char* k = "aouei" "xrmny";
  const char* p = c ? strchr(k, c) : nullptr;
  return V[p ? p - k : 5];
}
static const float VOX_BW[4] = {80, 110, 170, 260};

void SndBuf::vox(double t0, double dur, double f0, double f1, const std::string& vowel, double gain, double breath) {
  int i0 = (int)std::floor(t0 * sr), n = (int)std::floor(dur * sr), len = (int)d.size();
  const float* V = vowel.size() == 1 ? vowel3(vowel[0]) : vowel3('a');
  Biquad fs[3];
  const float Qs[3] = {5, 7, 9}, lv[3] = {1, 0.5f, 0.22f};
  for (int k = 0; k < 3; k++) fs[k].set('b', V[k], Qs[k], sr);
  double ph = 0;
  for (int i = 0; i < n && i0 + i < len; i++) {
    double f = f0 * std::pow(f1 / f0, (double)i / n);
    ph += f / sr;
    if (ph > 1) ph -= 1;
    float src = (float)((ph * 2 - 1) * 0.7 + r->pm() * breath);
    float y = 0;
    for (int k = 0; k < 3; k++) y += fs[k].run(src) * lv[k];
    double env = std::min(1.0, i / (0.012 * sr)) * std::pow(1.0 - (double)i / n, 1.6);
    d[i0 + i] += (float)(y * env * gain * 2.4);
  }
}

static double jnum(const json& o, const char* k, double def) {
  if (!o.is_object()) return def;
  auto it = o.find(k);
  return it != o.end() && it->is_number() ? it->get<double>() : def;
}

void SndBuf::throat(double t0, double dur, const json& o) {
  int i0 = (int)std::floor(t0 * sr), n = std::min((int)std::floor(dur * sr), (int)d.size() - i0);
  if (n <= 0) return;
  std::vector<std::pair<double, double>> pts;
  if (o.contains("f")) for (auto& p : o["f"]) pts.push_back({p[0].get<double>(), p[1].get<double>()});
  if (pts.empty()) pts = {{0, 120}, {1, 100}};
  std::string vs = o.value("v", std::string("x"));
  if (vs.empty()) vs = "x";
  double k = jnum(o, "k", 1), bwk = jnum(o, "bw", 1), breath = jnum(o, "breath", 0);
  auto fAt = [&](double t) {
    for (size_t j = 1; j < pts.size(); j++)
      if (t <= pts[j].first) {
        auto [ta, fa] = pts[j - 1];
        auto [tb, fb] = pts[j];
        double u = (t - ta) / std::max(1e-6, tb - ta);
        return fa + (fb - fa) * (u * u * (3 - 2 * u));
      }
    return pts.back().second;
  };
  auto vAt = [&](double t, int q) {
    if (vs.size() == 1) return (double)vowel4(vs[0])[q];
    double x = t * (vs.size() - 1);
    int j = std::min((int)vs.size() - 2, (int)std::floor(x));
    double u = x - j, s = u * u * (3 - 2 * u);
    double a = vowel4(vs[j])[q], b = vowel4(vs[j + 1])[q];
    return a + (b - a) * s;
  };
  struct Res { double a1 = 0, a2 = 0, b0 = 1, y1 = 0, y2 = 0; } R[4];
  auto setR = [&](double t) {
    for (int q = 0; q < 4; q++) {
      double F = std::min(sr * 0.45, vAt(t, q) * k), B = VOX_BW[q] * bwk * (1 + breath * 0.6), rr = std::exp(-DPI * B / sr);
      R[q].a1 = 2 * rr * std::cos(2 * DPI * F / sr);
      R[q].a2 = -rr * rr;
      R[q].b0 = 1 - R[q].a1 - R[q].a2;
    }
  };
  double open = jnum(o, "open", 0.5);
  if (open == 0) open = 0.5;
  double Tp = open * 0.72, Tn = open * 0.28;
  int att = std::max(1, (int)std::floor(jnum(o, "att", 0.04) * sr)), rel = (int)std::floor(n * jnum(o, "rel", 0.45));
  double ph = (*r)(), prev = 0, jf = 1, amp = 1, lp = 0, vibPh = (*r)() * 6;
  int odd = 0;
  double jit = jnum(o, "jit", 0.015), shim = jnum(o, "shim", 0.08), sub = jnum(o, "sub", 0), rough = jnum(o, "rough", 0), drive = jnum(o, "drive", 0);
  double pitch = jnum(o, "pitch", 1);
  if (pitch == 0) pitch = 1;
  bool vib = o.contains("vib") && o["vib"].is_array();
  double vr = vib ? o["vib"][0].get<double>() : 0, vd = vib ? o["vib"][1].get<double>() : 0;
  std::vector<std::pair<double, double>> am;
  std::vector<double> amPh;
  if (o.contains("am") && o["am"].is_array())
    for (auto& a : o["am"]) { am.push_back({a[0].get<double>(), a[1].get<double>()}); amPh.push_back((*r)() * 6.28); }
  auto gauss = [&]() { return ((*r)() + (*r)() + (*r)() + (*r)() - 2) * 0.87; };
  double nz = 0, peak = 1e-9;
  std::vector<float> tmp(n), envs(n);
  for (int i = 0; i < n; i++) {
    double t = (double)i / n;
    if ((i & 31) == 0) setR(t);
    double f = fAt(t) * pitch;
    if (vib) { vibPh += 2 * DPI * vr / sr; f += std::sin(vibPh) * vd; }
    ph += f * jf / sr;
    if (ph >= 1) {
      ph -= 1;
      odd ^= 1;
      jf = 1 + jit * gauss();
      amp = std::max(0.0, 1 + shim * gauss()) * (sub != 0 && odd ? 1 - sub : 1) * (rough != 0 ? 1 - rough * (*r)() : 1);
    }
    double g = ph < Tp ? 0.5 * (1 - std::cos(DPI * ph / Tp)) : ph < Tp + Tn ? std::cos(DPI / 2 * (ph - Tp) / Tn) : 0;
    double dg = (g - prev) * sr / std::max(40.0, f) * 0.12;
    prev = g;
    nz = nz * 0.3 + r->pm() * 0.7;
    double x = dg * amp * (1 - breath * 0.55) + nz * breath * (0.25 + 0.75 * g) * 0.9;
    for (int q = 0; q < 4; q++) {
      double y = R[q].b0 * x + R[q].a1 * R[q].y1 + R[q].a2 * R[q].y2;
      R[q].y2 = R[q].y1; R[q].y1 = y; x = y;
    }
    lp += (x - lp) * 0.6;
    tmp[i] = (float)lp;
    peak = std::max(peak, std::abs(lp));
    double env = i < att ? std::sin(DPI / 2 * i / att) : 1;
    if (i > n - rel && rel > 0) env *= std::pow((double)(n - i) / rel, 1.4);
    for (size_t j = 0; j < am.size(); j++) env *= 1 - am[j].second * (0.5 + 0.5 * std::sin(amPh[j] + 2 * DPI * am[j].first * i / sr));
    envs[i] = (float)env;
  }
  double g = jnum(o, "gain", 1) / peak, dn = drive != 0 ? std::tanh(1 + drive) : 1;
  for (int i = 0; i < n; i++) {
    double y = tmp[i] * g;
    if (drive != 0) y = std::tanh(y * (1 + drive)) / dn;
    d[i0 + i] += (float)(y * envs[i]);
  }
}

void SndBuf::hiss(double t0, double dur, const json& o) {
  int i0 = (int)std::floor(t0 * sr), n = std::min((int)std::floor(dur * sr), (int)d.size() - i0);
  if (n <= 0) return;
  struct B { Biquad c; double lv; };
  std::vector<B> bs;
  if (o.contains("bands"))
    for (auto& b : o["bands"]) { B x; x.c.set('b', b[0].get<double>(), b[1].get<double>(), sr); x.lv = b[2].get<double>(); bs.push_back(x); }
  else {
    B x;
    double f = jnum(o, "f", 4000), q = jnum(o, "q", 1.2);
    x.c.set('b', f ? f : 4000, q ? q : 1.2, sr);
    x.lv = 1;
    bs.push_back(x);
  }
  int att = std::max(1, (int)std::floor(jnum(o, "att", 0.05) * sr)), rel = (int)std::floor(n * jnum(o, "rel", 0.5));
  std::vector<std::pair<double, double>> am;
  if (o.contains("am")) for (auto& a : o["am"]) am.push_back({a[0].get<double>(), a[1].get<double>()});
  double gate = jnum(o, "gate", 0), gain = jnum(o, "gain", 1);
  for (int i = 0; i < n; i++) {
    float x = r->pm();
    double y = 0;
    for (auto& b : bs) y += b.c.run(x) * b.lv;
    double env = i < att ? (double)i / att : 1;
    if (i > n - rel && rel > 0) env *= (double)(n - i) / rel;
    for (auto& [rate, dep] : am) env *= 1 - dep * (0.5 + 0.5 * std::sin(2 * DPI * rate * i / sr));
    if (gate != 0) env *= std::sin(2 * DPI * gate * i / sr) > 0 ? 1 : 0.15;
    d[i0 + i] += (float)(y * env * gain);
  }
}
void SndBuf::clack(double t0, double f, double gain, double ring) {
  modes(t0, {{f, ring, 1}, {f * 2.37, ring * 0.6, 0.5}, {f * 4.1, ring * 0.35, 0.25}}, gain);
  NoiseOpt o;
  o.att = 0.0004f;
  noise(t0, 0.004, 'b', f * 1.6, 1.5, gain * 0.6, o);
}
void SndBuf::room(double mix, double size) {
  std::vector<float> out(d.size());
  struct C { std::vector<float> buf; size_t p = 0; double lp = 0; };
  C cs[4];
  const double dl[4] = {0.0297, 0.0371, 0.0411, 0.0437};
  for (int i = 0; i < 4; i++) cs[i].buf.assign(std::max(1, (int)std::floor(dl[i] * size * sr)), 0.f);
  double fb = 0.72 + std::min(0.2, (size - 1) * 0.1);
  for (size_t i = 0; i < d.size(); i++) {
    double s = 0;
    for (auto& c : cs) {
      double y = c.buf[c.p];
      c.lp = y * 0.6 + c.lp * 0.4;
      c.buf[c.p] = (float)(d[i] + c.lp * fb);
      c.p = (c.p + 1) % c.buf.size();
      s += y;
    }
    out[i] = (float)(s * 0.25);
  }
  for (size_t i = 0; i < d.size(); i++) d[i] = (float)(d[i] * (1 - mix * 0.5) + out[i] * mix);
}
void SndBuf::shape(char type, double f, double q) {
  Biquad c;
  c.set(type, f, q, sr);
  for (auto& x : d) x = c.run(x);
}
// a hinge creaking: the wood sticks and slips, faster in the middle of the swing
void SndBuf::creak(double t0, double dur, double f0, double gain) {
  int i0 = (int)std::floor(t0 * sr), n = (int)std::floor(dur * sr), len = (int)d.size();
  Biquad c1, c2;
  c1.set('b', f0, 2.2, sr);
  c2.set('b', f0 * 2.3, 3, sr);
  double ph = 0;
  for (int i = 0; i < n && i0 + i < len; i++) {
    double t = (double)i / n, rate = 26 + 34 * std::sin(t * DPI) + (*r)() * 14;
    ph += rate / sr;
    double slip = std::fmod(ph, 1.0) < 0.18 ? ((*r)() * 0.6 + 0.4) : (*r)() * 0.08;
    double y = c1.run((float)slip) * 0.8 + c2.run((float)slip) * 0.35;
    d[i0 + i] += (float)(y * gain * std::sin(DPI * std::min(1.0, t * 1.15)));
  }
}
void SndBuf::bowDraw() {
  int n = std::min((int)d.size(), (int)std::floor(0.6 * sr));
  Biquad c;
  c.set('b', 700, 4, sr);
  double ph = 0;
  for (int i = 0; i < n; i++) {
    double f = 18 + 30 * ((double)i / n) + (*r)() * 6;
    ph += f / sr;
    double stick = std::fmod(ph, 1.0) < 0.06 ? 1 : 0;
    d[i] += (float)(c.run((float)(stick * (0.5 + (*r)() * 0.5))) * 0.7 * std::min(1.0, i / (0.05 * sr)));
  }
}
void SndBuf::popSweep(double f0) {
  int n = std::min((int)d.size(), (int)std::floor(0.07 * sr));
  double ph = 0;
  for (int i = 0; i < n; i++) {
    ph += (f0 * (1 + 1.6 * i / n)) / sr;
    d[i] += (float)(std::sin(ph * 2 * DPI) * std::exp(-i / (n * 0.35)) * 0.8);
  }
}
void SndBuf::finish(float peak) {
  float m = 0;
  for (auto& x : d) { if (!std::isfinite(x)) x = 0; m = std::max(m, std::abs(x)); }
  float k = m > 0 ? peak / m : 1, th = std::tanh(1.1f);
  int fade = (int)std::floor(sr * 0.01), L = (int)d.size();
  for (int i = 0; i < L; i++) {
    float v = std::tanh(d[i] * k * 1.1f) / th;
    if (i > L - fade) v *= (float)(L - i) / fade;
    d[i] = v;
  }
}

// ---- recipe ops -------------------------------------------------------------------------------------------------------
static NoiseOpt noiseOpt(const json& o) {
  NoiseOpt n;
  if (!o.is_object()) return n;
  n.att = (float)jnum(o, "att", 0.002);
  n.curve = (float)jnum(o, "curve", 1);
  n.sweep = (float)jnum(o, "sweep", 0);
  if (n.curve == 0) n.curve = 1;
  n.brown = o.value("brown", false);
  n.two = o.value("two", false);
  return n;
}
void runOp(SndBuf& b, const json& op, const std::string& key) {
  const std::string& m = op[0].get_ref<const std::string&>();
  auto N = [&](size_t i, double def = 0) { return i < op.size() && op[i].is_number() ? op[i].get<double>() : def; };
  static const json nul;
  auto O = [&](size_t i) -> const json& { return i < op.size() ? op[i] : nul; };
  if (m == "noise") b.noise(N(1), N(2), bqType(op[3].get<std::string>()), N(4), N(5), N(6), noiseOpt(O(7)));
  else if (m == "grains") {
    GrainOpt g;
    const json& o = O(8);
    if (o.is_object()) {
      g.front = (float)jnum(o, "front", 1); g.dMin = (float)jnum(o, "dMin", 0.004); g.dMax = (float)jnum(o, "dMax", 0.014);
      g.fade = o.value("fade", false);
      if (o.contains("type")) g.type = bqType(o["type"].get<std::string>());
    }
    b.grains(N(1), N(2), (int)N(3), N(4), N(5), N(6), N(7), g);
  } else if (m == "modes") {
    std::vector<SndBuf::Mode> l;
    for (auto& x : op[2]) l.push_back({x[0].get<double>(), x[1].get<double>(), x[2].get<double>()});
    b.modes(N(1), l, N(3), jnum(O(4), "droop", 0));
  } else if (m == "thump") b.thump(N(1), N(2), N(3), N(4), N(5));
  else if (m == "pluck") b.pluck(N(1), N(2), N(3), N(4), N(5, 0.996));
  else if (m == "vox") b.vox(N(1), N(2), N(3), N(4), op[5].is_string() ? op[5].get<std::string>() : "a", N(6), N(7, 0.3));
  else if (m == "throat") b.throat(N(1), N(2), O(3).is_object() ? O(3) : json::object());
  else if (m == "hiss") b.hiss(N(1), N(2), O(3).is_object() ? O(3) : json::object());
  else if (m == "clack") b.clack(N(1), N(2), N(3), N(4, 0.012));
  else if (m == "room") b.room(N(1, 0.15), N(2, 1));
  else if (m == "shape") b.shape(bqType(op[1].get<std::string>()), N(2), N(3, 0.7));
  else if (m == "_pop") b.popSweep(N(1));
  else if (m == "_raw") {
    if (key == "fx.bow_draw") { b.bowDraw(); return; }
    double f0 = op[1][1].get<double>(), dur = 0.3, g = 0.45;   // a hinge's creak: each door its own length and level
    if (key == "fx.door_open") { dur = 0.36; g = 0.55; }
    else if (key == "fx.door_close") { dur = 0.12; g = 0.25; }
    else if (key == "fx.trapdoor_open") { dur = 0.2; g = 0.4; }
    else if (key == "fx.gate_open") { dur = 0.3; g = 0.45; }
    else if (key == "fx.chest") { dur = 0.45; g = 0.5; }
    b.creak(0, dur, f0, g);
  }
}

// ---- live sounds ------------------------------------------------------------------------------------------------------
static double opsLength(const json& ops) {
  double L = 0.05;
  for (auto& o : ops) {
    const std::string& k = o[0].get_ref<const std::string&>();
    if (k == "tone") L = std::max(L, o[1].get<double>() + o[3].get<double>() + 0.05);
    else if (k == "nh") L = std::max(L, o[1].get<double>() + o[2].get<double>() + 0.05);
    else if (k == "voice" || k == "swell" || k == "pad" || k == "air" || k == "crackle" || k == "creak" || k == "clank")
      L = std::max(L, jnum(o[1], "delay", 0) + std::max(0.05, jnum(o[1], "dur", k == "voice" ? 0.5 : 1)) + 0.05);
  }
  return L;
}
static void tone(std::vector<float>& d, double t, double freq, double dur, const std::string& type, double gain, double slideTo) {
  Osc o;
  o.type = Osc::typeOf(type);
  Param f;
  f.init = (float)freq;
  f.set((float)freq, t);
  if (slideTo > 0) f.exp((float)slideTo, t + dur);
  Param g;
  g.set(0.0001f, t); g.exp((float)gain, t + 0.01); g.exp(0.0001f, t + dur);
  int i0 = (int)(t * SR), i1 = std::min((int)d.size(), (int)((t + dur + 0.05) * SR));
  for (int i = std::max(0, i0); i < i1; i++) { double tt = (double)i / SR; d[i] += o.next(f.at(tt)) * g.at(tt); }
}
static void noiseHit(std::vector<float>& d, Rng& r, double t, double dur, double freq, double q, double gain, const std::string& type) {
  Biquad c;
  c.setWA(type, freq, q);
  Param g;
  g.set((float)gain, t); g.exp(0.001f, t + dur);
  int i0 = (int)(t * SR), i1 = std::min((int)d.size(), (int)((t + dur + 0.05) * SR));
  for (int i = std::max(0, i0); i < i1; i++) d[i] += c.run(r.pm()) * g.at((double)i / SR);
}
// a buzzy source through three vowel resonances with a pitch curve, vibrato, tremble and breath
static void voice(std::vector<float>& d, Rng& r, const json& o) {
  double t0 = jnum(o, "delay", 0), dur = std::max(0.05, jnum(o, "dur", 0.5)), pm = jnum(o, "pitch", 1);
  if (pm == 0) pm = 1;
  Osc osc;
  osc.type = Osc::typeOf(o.value("wave", std::string("sawtooth")));
  Param fr;
  std::vector<std::pair<double, double>> pts;
  if (o.contains("f")) for (auto& p : o["f"]) pts.push_back({p[0].get<double>(), p[1].get<double>()});
  if (pts.empty()) pts = {{0, 200}, {1, 200}};
  fr.set((float)std::max(20.0, pts[0].second * pm), t0);
  for (size_t i = 1; i < pts.size(); i++) fr.lin((float)std::max(20.0, pts[i].second * pm), t0 + pts[i].first * dur);
  bool vib = o.contains("vib");
  double vr = vib ? o["vib"][0].get<double>() : 0, vd = vib ? o["vib"][1].get<double>() * pm : 0;
  double nzl = jnum(o, "noise", 0) * 2.2;
  std::string vs = o.value("v", std::string("a"));
  if (vs.empty()) vs = "a";
  double k = jnum(o, "k", 1);
  if (k == 0) k = 1;
  double qo = jnum(o, "q", 0);
  Biquad bp[3];
  Param bf[3];
  const double Qd[3] = {4, 6, 8}, lv[3] = {1, 0.55, 0.22};
  for (int i = 0; i < 3; i++) {
    bf[i].set((float)(vowel3(vs[0])[i] * k), t0);
    for (size_t j = 1; j < vs.size(); j++) bf[i].lin((float)(vowel3(vs[j])[i] * k), t0 + dur * j / (vs.size() - 1));
  }
  double g = jnum(o, "gain", 0.3), att = jnum(o, "att", 0.03), hold = jnum(o, "hold", 0.55);
  Param env;
  env.set(0.0001f, t0); env.exp((float)g, t0 + att); env.set((float)g, t0 + std::max(att + 0.01, dur * hold)); env.exp(0.0001f, t0 + dur);
  bool am = o.contains("am");
  double ar = am ? o["am"][0].get<double>() : 0, ad = am ? o["am"][1].get<double>() : 0;
  double lpf = jnum(o, "lp", 0);
  Biquad lp;
  if (lpf > 0) lp.setWA("lowpass", lpf, 1);
  int i0 = (int)(t0 * SR), i1 = std::min((int)d.size(), (int)((t0 + dur + 0.05) * SR));
  double vph = 0, aph = 0;
  for (int i = std::max(0, i0); i < i1; i++) {
    double t = (double)i / SR;
    if ((i & 15) == 0) for (int q = 0; q < 3; q++) bp[q].setWA("bandpass", bf[q].at(t), qo > 0 ? qo : Qd[q]);
    double f = fr.at(t);
    if (vib) { f += std::sin(vph) * vd; vph += 2 * DPI * vr / SR; }
    float x = osc.next(f) + (nzl > 0 ? (float)(r.pm() * nzl) : 0.f);
    double y = 0;
    for (int q = 0; q < 3; q++) y += bp[q].run(x) * lv[q] * 3.2;
    y *= env.at(t);
    if (am) { y *= 1 - ad / 2 + ad / 2 * std::sin(aph); aph += 2 * DPI * ar / SR; }
    if (lpf > 0) y = lp.run((float)y);
    d[i] += (float)y;
  }
}
// a noise swell through a moving filter
static void swell(std::vector<float>& d, Rng& r, const json& o) {
  double t0 = jnum(o, "delay", 0), dur = jnum(o, "dur", 1);
  if (dur == 0) dur = 1;
  std::string type = o.value("type", std::string("bandpass"));
  double q = jnum(o, "q", 3);
  if (q == 0) q = 3;
  Param fr;
  std::vector<std::pair<double, double>> pts;
  if (o.contains("fr")) for (auto& p : o["fr"]) pts.push_back({p[0].get<double>(), p[1].get<double>()});
  if (pts.empty()) pts = {{0, 600}, {1, 600}};
  fr.set((float)pts[0].second, t0);
  for (size_t i = 1; i < pts.size(); i++) fr.lin((float)pts[i].second, t0 + pts[i].first * dur);
  double peak = jnum(o, "gain", 0.2), rise = jnum(o, "rise", 0.4);
  Param g;
  g.set(0.0001f, t0); g.exp((float)peak, t0 + dur * rise); g.exp(0.0001f, t0 + dur);
  Biquad c;
  int i0 = (int)(t0 * SR), i1 = std::min((int)d.size(), (int)((t0 + dur + 0.05) * SR));
  for (int i = std::max(0, i0); i < i1; i++) {
    double t = (double)i / SR;
    if (((i - i0) & 15) == 0) c.setWA(type, fr.at(t), q);
    d[i] += (float)(c.run(r.pm()) * g.at(t));
  }
}
// held sounds: an envelope that rises over att, holds, and falls away over rel to the end of dur (att/rel 0: flat, a loop)
static double heldEnv(double t, double dur, double att, double rel) {
  if (t < 0 || t > dur) return 0;
  const double a = att > 0 ? std::min(1.0, t / att) : 1, r = rel > 0 ? std::clamp((dur - t) / rel, 0.0, 1.0) : 1;
  return a * a * (3 - 2 * a) * r * r;
}
static Param curveOf(const json& o, const char* key, double t0, double dur, double def) {
  Param p;
  std::vector<std::pair<double, double>> pts;
  if (o.contains(key)) for (auto& q : o[key]) pts.push_back({q[0].get<double>(), q[1].get<double>()});
  if (pts.empty()) pts = {{0, def}, {1, def}};
  p.init = (float)pts[0].second;
  p.set((float)pts[0].second, t0);
  for (size_t i = 1; i < pts.size(); i++) p.lin((float)pts[i].second, t0 + pts[i].first * dur);
  return p;
}
// "pad": a held tone: pitch curve "f", partials "harm", vibrato "vib", tremble "am", filters "lp"/"hp", "drive"
static void pad(std::vector<float>& d, Rng& r, const json& o) {
  const double t0 = jnum(o, "delay", 0), dur = std::max(0.02, jnum(o, "dur", 1));
  Param fr = curveOf(o, "f", t0, dur, 220);
  std::vector<std::pair<double, double>> harm;
  if (o.contains("harm")) for (auto& h : o["harm"]) harm.push_back({h[0].get<double>(), h[1].get<double>()});
  if (harm.empty()) harm = {{1, 1}};
  std::vector<Osc> osc(harm.size());
  for (auto& x : osc) { x.type = Osc::typeOf(o.value("wave", std::string("sine"))); x.ph = r(); }
  const bool vib = o.contains("vib"), am = o.contains("am");
  const double vr = vib ? o["vib"][0].get<double>() : 0, vd = vib ? o["vib"][1].get<double>() : 0;
  const double ar = am ? o["am"][0].get<double>() : 0, ad = am ? o["am"][1].get<double>() : 0;
  const double g = jnum(o, "gain", 0.2), att = jnum(o, "att", 0.02), rel = jnum(o, "rel", 0.1), drive = jnum(o, "drive", 0);
  const double lpf = jnum(o, "lp", 0), hpf = jnum(o, "hp", 0);
  Biquad lp, hp;
  if (lpf > 0) lp.setWA("lowpass", lpf, 0.7);
  if (hpf > 0) hp.setWA("highpass", hpf, 0.7);
  const double dn = drive > 0 ? std::tanh(1 + drive) : 1;
  const int i0 = std::max(0, (int)(t0 * SR)), i1 = std::min((int)d.size(), (int)((t0 + dur) * SR) + 1);
  double vph = r() * 6.28, aph = 0;
  for (int i = i0; i < i1; i++) {
    const double t = (double)i / SR;
    double f = fr.at(t);
    if (vib) { f += std::sin(vph) * vd; vph += 2 * DPI * vr / SR; }
    double y = 0;
    for (size_t k = 0; k < harm.size(); k++) y += osc[k].next(f * harm[k].first) * harm[k].second;
    if (drive > 0) y = std::tanh(y * (1 + drive)) / dn;
    if (lpf > 0) y = lp.run((float)y);
    if (hpf > 0) y = hp.run((float)y);
    double e = heldEnv(t - t0, dur, att, rel);
    if (am) { e *= 1 - ad * (0.5 + 0.5 * std::sin(aph)); aph += 2 * DPI * ar / SR; }
    d[i] += (float)(y * e * g);
  }
}
// "air": held noise through a filter whose centre follows a curve "fr"; "brown" makes it a deep rumble
static void air(std::vector<float>& d, Rng& r, const json& o) {
  const double t0 = jnum(o, "delay", 0), dur = std::max(0.02, jnum(o, "dur", 1));
  Param fr = curveOf(o, "fr", t0, dur, 1000);
  const std::string type = o.value("type", std::string("bandpass"));
  const double q = jnum(o, "q", 1), g = jnum(o, "gain", 0.2), att = jnum(o, "att", 0.05), rel = jnum(o, "rel", 0.2);
  const bool am = o.contains("am"), brown = o.value("brown", false);
  const double ar = am ? o["am"][0].get<double>() : 0, ad = am ? o["am"][1].get<double>() : 0;
  Biquad c;
  double br = 0, aph = r() * 6.28;
  const int i0 = std::max(0, (int)(t0 * SR)), i1 = std::min((int)d.size(), (int)((t0 + dur) * SR) + 1);
  for (int i = i0; i < i1; i++) {
    const double t = (double)i / SR;
    if (((i - i0) & 15) == 0) c.setWA(type, fr.at(t), q);
    double x = r.pm();
    if (brown) { br = (br + x * 0.08) * 0.995; x = br * 6; }
    double e = heldEnv(t - t0, dur, att, rel);
    if (am) { e *= 1 - ad * (0.5 + 0.5 * std::sin(aph)); aph += 2 * DPI * ar / SR; }
    d[i] += (float)(c.run((float)x) * e * g);
  }
}
// "crackle": an electrical arc spitting: random clicks ("rate" a second), each a ringing burst in a band
static void crackle(std::vector<float>& d, Rng& r, const json& o) {
  const double t0 = jnum(o, "delay", 0), dur = std::max(0.02, jnum(o, "dur", 0.5)), rate = jnum(o, "rate", 40), f = jnum(o, "f", 3000),
               q = jnum(o, "q", 1.5), g = jnum(o, "gain", 0.3);
  Biquad c;
  c.setWA("bandpass", f, q);
  const int i0 = std::max(0, (int)(t0 * SR)), i1 = std::min((int)d.size(), (int)((t0 + dur) * SR) + 1);
  double hit = 0;
  for (int i = i0; i < i1; i++) {
    if (r() < rate / SR) hit = 0.4 + 0.6 * r();
    const double x = hit * r.pm();
    hit *= 0.993;
    d[i] += (float)(c.run((float)x) * g * heldEnv((double)i / SR - t0, dur, 0.005, dur * 0.3));
  }
}
static void creakOp(std::vector<float>& d, Rng& r, const json& o) {
  const double t0 = jnum(o, "delay", 0), dur = std::max(0.05, jnum(o, "dur", 0.6));
  SndBuf b(dur + 0.01, &r);
  b.creak(0, dur, jnum(o, "f", 600), jnum(o, "gain", 0.3));
  const size_t i0 = (size_t)std::max(0, (int)(t0 * SR));
  for (size_t i = 0; i < b.d.size() && i0 + i < d.size(); i++) d[i0 + i] += b.d[i];
}
// "clank": heavy metal shutting or landing: a low knock and the plate's ringing modes over a click
static void clank(std::vector<float>& d, Rng& r, const json& o) {
  const double t0 = jnum(o, "delay", 0), dur = std::max(0.05, jnum(o, "dur", 0.6)), g = jnum(o, "gain", 0.3), knock = jnum(o, "knock", 90);
  SndBuf b(dur + 0.01, &r);
  std::vector<SndBuf::Mode> m;
  if (o.contains("modes")) for (auto& x : o["modes"]) m.push_back({x[0].get<double>(), x[1].get<double>(), x[2].get<double>()});
  if (m.empty()) m = {{180, 0.12, 1}, {410, 0.08, 0.5}, {1130, 0.05, 0.3}};
  b.modes(0, m, g);
  b.thump(0, knock, knock * 0.6, std::min(dur, 0.25), g * jnum(o, "weight", 1.2));
  NoiseOpt no;
  no.att = 0.0005f;
  b.noise(0, 0.03, 'b', jnum(o, "click", 2500), 1.2, g * 0.5, no);
  const size_t i0 = (size_t)std::max(0, (int)(t0 * SR));
  for (size_t i = 0; i < b.d.size() && i0 + i < d.size(); i++) d[i0 + i] += b.d[i];
}

std::vector<float> renderLive(const json& ops, u32 seed) {
  Rng r(seed);
  std::vector<float> d((size_t)(opsLength(ops) * SR) + 1, 0.f);
  for (auto& o : ops) {
    const std::string& k = o[0].get_ref<const std::string&>();
    if (k == "tone") tone(d, o[1].get<double>(), o[2].get<double>(), o[3].get<double>(), o[4].get<std::string>(), o[5].get<double>(), o[6].get<double>());
    else if (k == "nh") noiseHit(d, r, o[1].get<double>(), o[2].get<double>(), o[3].get<double>(), o[4].get<double>(), o[5].get<double>(), o[6].get<std::string>());
    else if (k == "voice") voice(d, r, o[1]);
    else if (k == "swell") swell(d, r, o[1]);
    else if (k == "pad") pad(d, r, o[1]);
    else if (k == "air") air(d, r, o[1]);
    else if (k == "crackle") crackle(d, r, o[1]);
    else if (k == "creak") creakOp(d, r, o[1]);
    else if (k == "clank") clank(d, r, o[1]);
  }
  return d;
}
std::vector<float> renderSpecial(const std::string& name, u32 seed) {
  Rng r(seed);
  if (name == "cave_scrape") {   // metal dragged somewhere far: a saw sliding down with a fast wobble
    std::vector<float> d((size_t)(3.15 * SR), 0.f);
    Osc o;
    o.type = 2;
    Param f; f.set(330, 0); f.exp(190, 3);
    Param g; g.set(0.0001f, 0); g.exp(0.05f, 1.2); g.exp(0.0001f, 3);
    Biquad bp;
    bp.setWA("bandpass", 1400, 6);
    for (size_t i = 0; i < d.size(); i++) {
      double t = (double)i / SR;
      d[i] = (float)(bp.run(o.next(f.at(t) + 60 * std::sin(2 * DPI * 47 * t))) * g.at(t));
    }
    return d;
  }
  std::vector<float> d((size_t)(4.6 * SR), 0.f);   // "cave": a low, distant swell
  Biquad lp;
  lp.setWA("lowpass", 160, 6);
  Param g; g.set(0.0001f, 0); g.exp(0.16f, 1.6); g.exp(0.0001f, 4.5);
  for (size_t i = 0; i < d.size(); i++) d[i] = lp.run(r.pm()) * g.at((double)i / SR);
  tone(d, 0, 55, 4, "sine", 0.05, 52);
  return d;
}
std::vector<float> renderNote(int n, const std::string& mat, u32 seed) {
  Rng r(seed);
  double f = 185 * std::pow(2.0, n / 12.0);
  std::vector<float> d((size_t)(1.0 * SR), 0.f);
  if (mat == "stone") { tone(d, 0, f / 2, 0.25, "triangle", 0.16, f / 2.05); noiseHit(d, r, 0, 0.05, 200, 1, 0.2, "lowpass"); }
  else if (mat == "sand" || mat == "gravel") noiseHit(d, r, 0, 0.08, 4000, 2, 0.2, "highpass");
  else if (mat == "glass") tone(d, 0, f * 2, 0.12, "square", 0.04, f * 2);
  else if (mat == "metal" || mat == "gold") { tone(d, 0, f * 2, 0.9, "sine", 0.08, f * 2); tone(d, 0, f * 4.02, 0.6, "sine", 0.03, f * 4); }
  else if (mat == "wool") tone(d, 0, f / 2, 0.5, "sine", 0.12, f / 2);
  else { tone(d, 0, f, 0.45, "triangle", 0.12, f); tone(d, 0, f * 2, 0.15, "sine", 0.04, f * 2); }
  return d;
}

// ---- FFT and reverb ---------------------------------------------------------------------------------------------------
void fft(std::vector<float>& re, std::vector<float>& im, bool inverse) {
  size_t n = re.size();
  for (size_t i = 1, j = 0; i < n; i++) {
    size_t bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) { std::swap(re[i], re[j]); std::swap(im[i], im[j]); }
  }
  for (size_t len = 2; len <= n; len <<= 1) {
    double ang = 2 * DPI / len * (inverse ? 1 : -1), wr = std::cos(ang), wi = std::sin(ang);
    for (size_t i = 0; i < n; i += len) {
      double cr = 1, ci = 0;
      for (size_t k = 0; k < len / 2; k++) {
        size_t a = i + k, b = a + len / 2;
        double xr = re[b] * cr - im[b] * ci, xi = re[b] * ci + im[b] * cr;
        re[b] = (float)(re[a] - xr); im[b] = (float)(im[a] - xi); re[a] += (float)xr; im[a] += (float)xi;
        double t = cr * wr - ci * wi;
        ci = cr * wi + ci * wr;
        cr = t;
      }
    }
  }
}
void Reverb::init(float t60, float dmp, int sr) {
  static const int CT[8] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617}, AT[4] = {556, 441, 341, 225};
  double sc = sr / 44100.0;
  for (int s = 0; s < 2; s++) {
    for (int i = 0; i < 8; i++) { c[s][i].b.assign((size_t)((CT[i] + s * 23) * sc), 0.f); c[s][i].p = 0; c[s][i].lp = 0; }
    for (int i = 0; i < 4; i++) { a[s][i].b.assign((size_t)((AT[i] + s * 23) * sc), 0.f); a[s][i].p = 0; }
  }
  fb = (float)std::pow(10.0, -3.0 * (1356 * sc / sr) / std::max(0.1f, t60));
  damp = dmp;
  outGain = (float)(std::sqrt(1.0 - (double)fb * fb) / (0.12 * std::sqrt(8.0)));
}
void Reverb::clear() {
  for (int s = 0; s < 2; s++) {
    for (auto& cb : c[s]) { std::fill(cb.b.begin(), cb.b.end(), 0.f); cb.p = 0; cb.lp = 0; }
    for (auto& ap : a[s]) { std::fill(ap.b.begin(), ap.b.end(), 0.f); ap.p = 0; }
  }
  lowL = lowR = 0;
}
void Reverb::process(float inL, float inR, float& outL, float& outR) {
  float in[2] = {inL, inR}, out[2] = {0, 0};
  for (int s = 0; s < 2; s++) {
    float x = in[s] * 0.12f, acc = 0;
    for (auto& cb : c[s]) {
      float y = cb.b[cb.p];
      cb.lp = y * (1 - damp) + cb.lp * damp;
      cb.b[cb.p] = x + cb.lp * fb;
      if (++cb.p >= (int)cb.b.size()) cb.p = 0;
      acc += y;
    }
    for (auto& ap : a[s]) {
      float bo = ap.b[ap.p], y = -acc + bo;
      ap.b[ap.p] = acc + bo * 0.5f;
      if (++ap.p >= (int)ap.b.size()) ap.p = 0;
      acc = y;
    }
    out[s] = acc * outGain;
  }
  // the two halls are different lengths: their low band is summed to one signal (no low interference between speakers)
  const float k = 0.0182f;
  lowL += k * (out[0] - lowL);
  lowR += k * (out[1] - lowR);
  if (lowL > -1e-20f && lowL < 1e-20f) lowL = 0;
  if (lowR > -1e-20f && lowR < 1e-20f) lowR = 0;
  const float low = 0.5f * (lowL + lowR);
  float l = out[0] - lowL + low, r = out[1] - lowR + low;
  const float mid = 0.5f * (l + r), w = width;
  outL = mid + (l - mid) * w;
  outR = mid + (r - mid) * w;
}

// ---- babble -----------------------------------------------------------------------------------------------------------
std::vector<float> renderBabble(const std::string& text, const BabbleVoice& v, float rate, int mx, double* seconds) {
  static const char* VOWELS = "aeiouy";
  static const float F1[6] = {800, 520, 320, 520, 360, 380}, F2[6] = {1200, 1850, 2300, 900, 720, 2100};
  auto vowelIndex = [](char c) { const char* p = c ? strchr(VOWELS, c) : nullptr; return p ? (int)(p - VOWELS) : -1; };
  struct Blip { double t; float pitch; int vowel, cons; };   // cons: 0 none, 1 stop, 2 hiss
  if (seconds) *seconds = 0;
  rate = std::max(2.f, rate);
  const double t0 = 0.02, len = 0.07;
  double t = t0;
  int k = 0, n = 0, chars = 0;
  for (unsigned char c : text) if ((c & 0xC0) != 0x80) chars++;
  size_t last = text.find_last_not_of(" \t\r\n\f\v");
  const bool ques = last != std::string::npos && text[last] == '?';
  std::vector<Blip> blips;
  int ci = -1;
  for (size_t b = 0; b < text.size() && n < mx; b++) {
    unsigned char uc = (unsigned char)text[b];
    if ((uc & 0xC0) == 0x80) continue;
    ci++;
    char c = (char)uc;
    if (uc >= 0x80) continue;
    if (c == ' ') { t += 0.6 / rate; continue; }
    if (c && strchr(".,!?;:", c)) { t += (c == ',' ? 2 : 3.2) / rate; continue; }
    char lo = (char)std::tolower(uc);
    int vi = vowelIndex(lo), cons = 0;
    bool real = vi >= 0;
    if (!real) {
      if (lo < 'a' || lo > 'z') continue;
      vi = vowelIndex("aeiou"[lo % 5]);
      cons = strchr("bdgkpt", lo) ? 1 : strchr("szfhxc", lo) ? 2 : 0;
    }
    if ((k++ % 2) && !real) { t += 0.25 / rate; continue; }   // half the consonants fold into the vowels
    n++;
    double prog = (double)ci / std::max(1, chars);
    double pitch = v.pitch * (1 + std::sin(ci * 1.7 + v.seed) * 0.07 + (ques && prog > 0.75 ? (prog - 0.75) * 1.4 : 0) - prog * 0.06);
    blips.push_back({t, (float)pitch, vi, cons});
    t += 1 / rate;
  }
  if (seconds) *seconds = t - t0;
  Rng r(seedFromString(text) ^ (u32)v.seed);
  std::vector<float> d((size_t)((t + len + 0.1) * SR) + 1, 0.f);
  for (const Blip& b : blips) {
    Osc osc;
    osc.type = v.triangle ? 3 : 2;
    Param fr; fr.init = b.pitch * 1.06f; fr.set(b.pitch * 1.06f, b.t); fr.exp(b.pitch, b.t + len * 0.6);
    Param env; env.init = 0; env.set(0, b.t); env.lin(0.9f, b.t + 0.008); env.set(0.9f, b.t + len * 0.55); env.exp(0.001f, b.t + len);
    Biquad b1, b2;
    b1.setWA("bandpass", F1[b.vowel] * v.formant, 5);
    b2.setWA("bandpass", F2[b.vowel] * v.formant, 7);
    int i0 = std::max(0, (int)(b.t * SR)), i1 = std::min((int)d.size(), (int)((b.t + len + 0.02) * SR));
    for (int i = i0; i < i1; i++) {
      double tt = (double)i / SR;
      float x = osc.next(fr.at(tt));
      d[i] += (b1.run(x) + 0.55f * b2.run(x)) * env.at(tt);
    }
    if (b.cons) {   // the puff of a hard consonant: high-passed noise, 15 ms (stops) or 40 ms (hisses)
      bool hs = b.cons == 2;
      Biquad hp;
      hp.setWA("highpass", hs ? 3500 : 1800, 1);
      Param ne; ne.init = hs ? 0.25f : 0.4f; ne.set(ne.init, b.t); ne.exp(0.001f, b.t + (hs ? 0.04 : 0.015));
      int j1 = std::min((int)d.size(), (int)((b.t + 0.05) * SR));
      for (int i = i0; i < j1; i++) d[i] += hp.run(r.pm()) * ne.at((double)i / SR);
    }
  }
  return d;
}

// ---- creature calls and birdsong (Kosmos, original) ---------------------------------------------------------------------
// creature:<kind>:<pitch>:<formant>:<rough>:<breath>:<seed>, kind idle|call|angry|hurt|death: a glottal saw with a pitch
// contour through three vowel formants (scaled by the tract size), growl as a subharmonic flutter, breath noise
std::vector<float> renderCreature(const std::string& spec, int take, u32 seed) {
  std::vector<std::string> f;
  for (size_t a = 0;;) { size_t b = spec.find(':', a); f.push_back(spec.substr(a, b == std::string::npos ? b : b - a)); if (b == std::string::npos) break; a = b + 1; }
  auto num = [&](size_t i, float d) { return i < f.size() && !f[i].empty() ? std::strtof(f[i].c_str(), nullptr) : d; };
  const std::string kind = f.empty() ? "idle" : f[0];
  const float f0 = std::clamp(num(1, 200), 30.f, 3000.f), fk = std::clamp(num(2, 1), 0.3f, 4.f), rough = std::clamp(num(3, 0), 0.f, 1.f),
              breath = std::clamp(num(4, 0.2f), 0.f, 1.f);
  Rng r(seedFromString(spec) + (u32)take * 7919u + seed * 0x9E3779B9u);
  struct K { float dur; std::vector<std::pair<float, float>> pc; char v0, v1; float vibR, vibD, att, rel, rough; };
  K k = kind == "call" ? K{0.9f, {{0, 0.9f}, {0.25f, 1.25f}, {0.7f, 1.15f}, {1, 0.8f}}, 'o', 'u', 5, 0.02f, 0.05f, 0.25f, 0}
      : kind == "angry" ? K{0.6f, {{0, 0.85f}, {0.2f, 1.0f}, {1, 0.8f}}, 'a', 'o', 0, 0, 0.02f, 0.12f, 0.6f}
      : kind == "hurt" ? K{0.28f, {{0, 1.6f}, {0.15f, 1.8f}, {1, 1.0f}}, 'e', 'a', 0, 0, 0.005f, 0.08f, 0.1f}
      : kind == "death" ? K{1.1f, {{0, 1.2f}, {0.3f, 1.0f}, {1, 0.55f}}, 'o', 'u', 3, 0.03f, 0.03f, 0.5f, 0.2f}
                        : K{0.35f, {{0, 1.0f}, {0.3f, 1.08f}, {1, 0.92f}}, 'a', 'o', 0, 0, 0.02f, 0.1f, 0};
  k.dur *= 0.85f + 0.3f * r();
  const float pj = 0.94f + 0.12f * r();
  auto fmt = [](char c, int i) {
    static const float F[5][3] = {{800, 1200, 2500}, {500, 1850, 2600}, {320, 2300, 3000}, {500, 900, 2400}, {360, 720, 2300}};
    const char* vs = "aeiou";
    const char* p = std::strchr(vs, c);
    return F[p ? p - vs : 0][i];
  };
  std::vector<float> d((size_t)((k.dur + 0.1) * SR), 0.f);
  Osc src;
  src.type = 2;
  Biquad bp[3];
  double sub = 0;
  const float gr = std::min(1.f, rough + k.rough);
  for (size_t i = 0; i < d.size(); i++) {
    const float t = (float)i / SR, u = std::min(1.f, t / k.dur);
    float pm = k.pc.back().second;
    for (size_t j = 1; j < k.pc.size(); j++)
      if (u <= k.pc[j].first) { float a = (u - k.pc[j - 1].first) / std::max(1e-4f, k.pc[j].first - k.pc[j - 1].first); pm = k.pc[j - 1].second + (k.pc[j].second - k.pc[j - 1].second) * a; break; }
    float fr = f0 * pm * pj * (1 + k.vibD * std::sin(TAUF * k.vibR * t)) * (1 + 0.004f * r.pm());
    if ((i & 31) == 0)
      for (int b = 0; b < 3; b++) {
        float F = (fmt(k.v0, b) + (fmt(k.v1, b) - fmt(k.v0, b)) * u) * fk;
        bp[b].setWA("bandpass", std::min(F, 16000.f), F / (70.f + 50.f * b));
      }
    float x = src.next(fr);
    sub += fr * 0.5 / SR;
    x *= 1 - gr * 0.65f * (0.5f + 0.5f * (float)std::sin(TAUF * sub));   // growl: a flutter at half the pitch
    x += r.pm() * (breath * 0.5f + gr * 0.25f);
    float y = bp[0].run(x) + 0.6f * bp[1].run(x) + 0.25f * bp[2].run(x);
    const float env = std::min(1.f, t / k.att) * (t > k.dur - k.rel ? std::max(0.f, (k.dur - t) / k.rel) : 1.f);
    d[i] = y * env;
  }
  float m = 0;
  for (float x : d) m = std::max(m, std::abs(x));
  if (m > 1e-6f) for (float& x : d) x *= 0.85f / m;
  return d;
}
// bird:<species>: a species' song (its notes, range and trill from the species number), each take a variation
std::vector<float> renderBird(int species, int take, u32 seed) {
  Rng sp((u32)species * 2654435761u + 17), r((u32)species * 7919u + (u32)take * 104729u + seed);
  const float base = 2200 + sp() * 3800, span = 0.15f + sp() * 0.6f;
  const int notes = 2 + (int)(sp() * 6);
  const float noteDur = 0.04f + sp() * 0.1f, gap = 0.02f + sp() * 0.07f, trillR = 25 + sp() * 60, trillD = sp() < 0.5f ? 0.f : 0.04f + sp() * 0.1f;
  const int shape = (int)(sp() * 3);   // 0 falling, 1 rising, 2 up-down
  const int n = std::max(1, notes + (int)(r.pm() * 1.5f));
  std::vector<float> d((size_t)((n * (noteDur + gap) + 0.15) * SR), 0.f);
  double ph = 0, t0 = 0.01;
  for (int k = 0; k < n; k++) {
    const float dur = noteDur * (0.8f + 0.4f * r()), f0 = base * (1 + r.pm() * 0.08f) * (1 + span * (shape == 1 ? 0 : 1) * 0.5f);
    const float f1 = shape == 0 ? f0 * (1 - span * 0.5f) : shape == 1 ? f0 * (1 + span * 0.6f) : f0;
    const size_t a = (size_t)(t0 * SR), b = std::min(d.size(), (size_t)((t0 + dur) * SR));
    for (size_t i = a; i < b; i++) {
      const float u = (float)(i - a) / std::max<size_t>(1, b - a);
      float f = shape == 2 ? f0 * (1 + span * 0.5f * std::sin((float)DPI * u)) : f0 + (f1 - f0) * u;
      f *= 1 + trillD * std::sin(TAUF * trillR * (float)(i - a) / SR);
      ph += f / SR;
      d[i] += std::sin(TAUF * (float)ph) * std::sin((float)DPI * u) * 0.6f;
    }
    t0 += dur + gap * (0.7f + 0.6f * r());
  }
  return d;
}

// ---- the sound library ------------------------------------------------------------------------------------------------
namespace {
struct Tables {
  json recipes = json::object(), names = json::object();
};
std::mutex g_tabMx;
std::shared_ptr<const Tables> g_tab;

std::shared_ptr<const Tables> tables() {
  {
    std::lock_guard<std::mutex> l(g_tabMx);
    if (g_tab) return g_tab;
  }
  synthLoad();
  std::lock_guard<std::mutex> l(g_tabMx);
  return g_tab ? g_tab : std::make_shared<const Tables>();
}
const json* findName(const Tables& t, const std::string& n) {
  auto it = t.names.find(n);
  return it != t.names.end() ? &*it : nullptr;
}
const json* findRecipe(const Tables& t, const std::string& k) {
  auto it = t.recipes.find(k);
  return it != t.recipes.end() ? &*it : nullptr;
}
// a recipe key, with the material fallback ("ice.step" -> "stone.step")
std::string recipeKey(const Tables& t, const std::string& name) {
  if (findRecipe(t, name)) return name;
  for (const char* p : {"fx.", "vx."}) if (findRecipe(t, p + name)) return p + name;
  size_t dot = name.rfind('.');
  if (dot != std::string::npos && dot > 0) {
    std::string kind = name.substr(dot + 1);
    if (kind == "step" || kind == "dig" || kind == "break" || kind == "place") {
      std::string k = "stone." + kind;
      if (findRecipe(t, k)) return k;
    }
  }
  return "";
}
std::vector<float> renderRecipe(const json& rc, const std::string& key, int take, u32 seed) {
  const json& takes = rc["takes"];
  int v = take % std::max<int>(1, (int)takes.size());
  Rng rng(seedFromString(key) + (u32)v * 7919u + seed * 0x9E3779B9u);
  SndBuf b(rc.value("len", 0.3), &rng);
  if (takes.size())
    for (auto& op : takes[v]) {
      try { runOp(b, op, key); } catch (const std::exception& ex) { KWARN("synth: %s: %s", key.c_str(), ex.what()); }
    }
  b.finish(0.9f);
  return std::move(b.d);
}
}  // namespace

bool synthLoad() {
  auto t = std::make_shared<Tables>();
  bool any = false;
  for (const char* f : {"audio/sfx.json", "audio/sfx_kosmos.json"}) {
    json j;
    if (!loadJson(paths::data(f), j)) continue;
    any = true;
    if (j.contains("recipes") && j["recipes"].is_object()) for (auto& [k, v] : j["recipes"].items()) t->recipes[k] = v;
    if (j.contains("names") && j["names"].is_object()) for (auto& [k, v] : j["names"].items()) t->names[k] = v;
  }
  if (!any) KWARN("synth: data/audio/sfx.json missing: no synth sounds");
  std::lock_guard<std::mutex> l(g_tabMx);
  g_tab = t;
  return any;
}
i64 synthTablesMTime() {
  return std::max(fileMTime(paths::data("audio/sfx.json")), fileMTime(paths::data("audio/sfx_kosmos.json")));
}

bool synthInfo(const std::string& name, SynthInfo& o) {
  o = SynthInfo();
  if (name.rfind("babble:", 0) == 0 || name.rfind("note:", 0) == 0) { o.jitter = false; o.gap = 0; return true; }
  if (name.rfind("creature:", 0) == 0) { o.takes = 4; o.jitter = false; o.gap = 0.05f; o.pv = 0.04f; o.creature = true; return true; }
  if (name.rfind("bird:", 0) == 0) { o.takes = 8; o.jitter = false; o.gap = 0; o.pv = 0.03f; o.gain = 0.5f; return true; }
  auto t = tables();
  if (const json* e = findName(*t, name)) {
    o.gap = e->value("gap", 0.04f);
    o.creature = e->value("mob", 0) != 0;
    if (e->contains("r")) {
      const json* rc = findRecipe(*t, (*e)["r"].get<std::string>());
      if (!rc) return false;
      o.takes = std::max(1, (int)(*rc)["takes"].size());
      o.gain = e->value("gain", 0.8f);
      o.pv = (*e)["pv"].is_number() ? (*e)["pv"].get<float>() : 0.07f;
      return true;
    }
    if (e->contains("live")) {
      o.takes = std::max(1, (int)(*e)["live"].size());
      o.jitter = false;
      o.alert = e->value("alert", 0) != 0;
      o.gain = e->value("gain", 1.0f);
      return true;
    }
    if (e->contains("special")) { o.takes = 2; o.jitter = false; return true; }
    return false;
  }
  std::string k = recipeKey(*t, name);
  if (k.empty()) return false;
  const json& rc = *findRecipe(*t, k);
  o.takes = std::max(1, (int)rc["takes"].size());
  o.gain = rc["gain"].is_number() ? rc["gain"].get<float>() : 0.8f;
  o.pv = rc["pv"].is_number() ? rc["pv"].get<float>() : 0.07f;
  o.creature = k.rfind("vx.", 0) == 0;
  size_t dot = k.rfind('.');
  if (dot != std::string::npos) o.gap = k.compare(dot, std::string::npos, ".step") == 0 ? 0.16f : 0.045f;
  return true;
}

std::vector<float> synthRender(const std::string& name, int take, u32 seed) {
  if (name.rfind("creature:", 0) == 0) return renderCreature(name.substr(9), take, seed);
  if (name.rfind("bird:", 0) == 0) return renderBird(std::atoi(name.c_str() + 5), take, seed);
  if (name.rfind("babble:", 0) == 0) {   // babble:[pitch:]text or babble:v<pitch>,<formant>,<triangle>,<seed>:text
    std::string rest = name.substr(7);
    BabbleVoice v;
    v.seed = (int)(seed % 1000);
    size_t c = rest.find(':');
    if (c != std::string::npos && rest[0] == 'v' && c < 40) {
      float a[4] = {220, 1, 0, 0};
      std::sscanf(rest.c_str() + 1, "%f,%f,%f,%f", &a[0], &a[1], &a[2], &a[3]);
      v.pitch = std::clamp(a[0], 40.f, 2000.f);
      v.formant = std::clamp(a[1], 0.3f, 4.f);
      v.triangle = a[2] > 0.5f;
      v.seed = (int)a[3];
      return renderBabble(rest.substr(c + 1), v);
    }
    if (c != std::string::npos && c > 0 && c < 8) {
      char* end = nullptr;
      float p = std::strtof(rest.c_str(), &end);
      if (end == rest.c_str() + c && p > 20) { v.pitch = p; rest = rest.substr(c + 1); }
    }
    return renderBabble(rest, v);
  }
  if (name.rfind("note:", 0) == 0) {   // note:<n>[:<mat>]
    int n = std::atoi(name.c_str() + 5);
    size_t c = name.find(':', 5);
    return renderNote(std::clamp(n, 0, 24), c != std::string::npos ? name.substr(c + 1) : "wood", seed);
  }
  auto t = tables();
  if (const json* e = findName(*t, name)) {
    if (e->contains("r")) {
      std::string k = (*e)["r"].get<std::string>();
      const json* rc = findRecipe(*t, k);
      return rc ? renderRecipe(*rc, k, take, seed) : std::vector<float>{};
    }
    if (e->contains("live")) {
      const json& l = (*e)["live"];
      if (!l.is_array() || l.empty()) return {};
      std::vector<float> out;
      try { out = renderLive(l[take % l.size()], seed); } catch (const std::exception& ex) { KWARN("synth: %s: %s", name.c_str(), ex.what()); }
      // a sound made to a level of its own ("peak"): brought to it, its very top softly rounded, its ends faded
      float m = 0;
      for (float& x : out) { if (!std::isfinite(x)) x = 0; m = std::max(m, std::fabs(x)); }
      const float want = e->contains("peak") && (*e)["peak"].is_number() ? (*e)["peak"].get<float>() : (m > 0.95f ? 0.9f : 0.f);
      if (want > 0 && m > 1e-6f) {
        const float k = want / m, th = std::tanh(1.2f);
        for (float& x : out) x = std::tanh(x * k / want * 1.2f) / th * want;
      }
      const size_t f = std::min(out.size() / 4, (size_t)(0.004 * SR));
      for (size_t i = 0; i < f; i++) { const float g = (float)i / f; out[i] *= g; out[out.size() - 1 - i] *= g; }
      return out;
    }
    if (e->contains("special")) return renderSpecial(name == "cave_scrape" ? "cave_scrape" : "cave", seed);
    return {};
  }
  std::string k = recipeKey(*t, name);
  if (k.empty()) return {};
  return renderRecipe(*findRecipe(*t, k), k, take, seed);
}

std::vector<std::string> synthNames() {
  auto t = tables();
  std::vector<std::string> v;
  for (auto& [k, x] : t->names.items()) v.push_back(k);
  for (auto& [k, x] : t->recipes.items())
    if (!t->names.contains(k)) v.push_back(k);
  std::sort(v.begin(), v.end());
  return v;
}

void makeSeamless(std::vector<float>& d, float fadeSec) {
  size_t f = std::min(d.size() / 3, (size_t)(fadeSec * SR));
  if (f < 16) return;
  // the last f samples cross into the first f (equal power), then the tail is cut: the end flows into the start
  const size_t L = d.size();
  for (size_t i = 0; i < f; i++) {
    double u = (double)i / f, a = std::sin(u * DPI / 2), b = std::cos(u * DPI / 2);
    d[i] = (float)(d[i] * a + d[L - f + i] * b);
  }
  d.resize(L - f);
}

// ---- ambience beds ----------------------------------------------------------------------------------------------------
static const char* kBedNames[B_COUNT] = {"air", "fan", "hum", "buzz", "engine", "engine_pitch", "engine_l", "engine_r", "roar", "hyper",
                                         "wind", "wind_f", "gust", "hiss", "hiss_f", "rumble", "rumble_f", "drone", "drone_f",
                                         "crackle", "crackle_rate", "breath", "breath_rate", "murmur", "machine", "star", "muffle"};
const char* bedParamName(int p) { return p >= 0 && p < B_COUNT ? kBedNames[p] : ""; }
bool bedParamIsLevel(int p) {
  switch (p) {
    case B_ENGINE_PITCH: case B_ENGINE_L: case B_ENGINE_R: case B_WIND_F: case B_HISS_F: case B_RUMBLE_F: case B_DRONE_F:
    case B_CRACKLE_RATE: case B_BREATH_RATE: case B_GUST: case B_MUFFLE: return false;
    default: return true;
  }
}
BedTargets::BedTargets() {
  v[B_ENGINE_PITCH] = 1; v[B_ENGINE_L] = v[B_ENGINE_R] = 1; v[B_WIND_F] = 400; v[B_HISS_F] = 4000; v[B_RUMBLE_F] = 200;
  v[B_DRONE_F] = 55; v[B_CRACKLE_RATE] = 20; v[B_BREATH_RATE] = 14;
}
const std::vector<std::string>& bedPresetNames() {
  static const std::vector<std::string> n = {"ship", "ship_cruise", "ship_jump", "station", "hull", "space", "airless", "dusty", "stormy",
                                             "volcanic", "frozen", "toxic", "lush", "wind", "cave", "helmet", "helmet_low"};
  return n;
}
bool bedPreset(const std::string& name, BedTargets& t) {
  t = BedTargets();
  float* v = t.v;
  auto ship = [&] { v[B_AIR] = 1; v[B_FAN] = v[B_HUM] = v[B_BUZZ] = 1; v[B_ENGINE] = 0.3f; };
  if (name == "ship") ship();
  else if (name == "ship_cruise") { ship(); v[B_ENGINE] = 0.8f; v[B_ENGINE_PITCH] = 1.35f; v[B_ROAR] = 0.6f; }
  else if (name == "ship_jump") { ship(); v[B_ENGINE] = 0.6f; v[B_ENGINE_PITCH] = 1.5f; v[B_ROAR] = 0.4f; v[B_HYPER] = 1; }
  else if (name == "station") { v[B_AIR] = 0.8f; v[B_FAN] = 0.6f; v[B_HUM] = 0.5f; v[B_BUZZ] = 0.4f; v[B_MURMUR] = 1; v[B_MACHINE] = 0.5f; }
  else if (name == "hull") { v[B_HUM] = 0.5f; v[B_ENGINE] = 0.3f; v[B_MUFFLE] = 1; v[B_DRONE] = 0.5f; v[B_DRONE_F] = 36; v[B_STAR] = 0.3f; v[B_CRACKLE] = 0.12f; v[B_CRACKLE_RATE] = 5; }
  else if (name == "space") { v[B_MUFFLE] = 1; v[B_DRONE] = 0.5f; v[B_DRONE_F] = 36; v[B_STAR] = 0.4f; v[B_CRACKLE] = 0.08f; v[B_CRACKLE_RATE] = 4; }
  else if (name == "airless") { v[B_CRACKLE] = 0.12f; v[B_CRACKLE_RATE] = 4; v[B_DRONE] = 0.15f; v[B_DRONE_F] = 41; v[B_MUFFLE] = 1; }
  else if (name == "dusty") { v[B_WIND] = 0.6f; v[B_WIND_F] = 700; v[B_GUST] = 0.6f; v[B_HISS] = 0.5f; v[B_HISS_F] = 5000; v[B_DRONE] = 0.3f; v[B_DRONE_F] = 49; }
  else if (name == "stormy") { v[B_WIND] = 1; v[B_WIND_F] = 300; v[B_GUST] = 1; v[B_RUMBLE] = 0.6f; v[B_RUMBLE_F] = 140; v[B_DRONE] = 0.15f; v[B_DRONE_F] = 44; }
  else if (name == "volcanic") { v[B_RUMBLE] = 1; v[B_RUMBLE_F] = 90; v[B_CRACKLE] = 0.6f; v[B_CRACKLE_RATE] = 25; v[B_DRONE] = 0.2f; v[B_DRONE_F] = 41; }
  else if (name == "frozen") { v[B_WIND] = 0.7f; v[B_WIND_F] = 900; v[B_GUST] = 0.8f; v[B_HISS] = 0.3f; v[B_HISS_F] = 6000; v[B_DRONE] = 0.15f; v[B_DRONE_F] = 62; }
  else if (name == "toxic") { v[B_WIND] = 0.3f; v[B_WIND_F] = 350; v[B_GUST] = 0.4f; v[B_HISS] = 0.15f; v[B_HISS_F] = 3000; v[B_DRONE] = 0.3f; v[B_DRONE_F] = 52; }
  else if (name == "lush") { v[B_WIND] = 0.35f; v[B_WIND_F] = 500; v[B_GUST] = 0.5f; v[B_DRONE] = 0.1f; v[B_DRONE_F] = 58; }
  else if (name == "wind") { v[B_WIND] = 0.8f; v[B_WIND_F] = 450; v[B_GUST] = 0.7f; }
  else if (name == "cave") { v[B_DRONE] = 0.25f; v[B_DRONE_F] = 45; v[B_RUMBLE] = 0.15f; v[B_RUMBLE_F] = 80; }
  else if (name == "helmet") { v[B_BREATH] = 1; v[B_BREATH_RATE] = 14; }
  else if (name == "helmet_low") { v[B_BREATH] = 1; v[B_BREATH_RATE] = 24; }
  else return false;
  return true;
}

void BedSynth::render(float* out, int n, float gain) {
  constexpr double TAU2 = 6.283185307179586;
  float w[B_COUNT];
  for (int i = 0; i < B_COUNT; i++) w[i] = want[i].load(std::memory_order_relaxed);
  if (!init) {
    for (int i = 0; i < B_COUNT; i++) cur[i] = bedParamIsLevel(i) ? 0.f : w[i];
    init = true;
  }
  bool any = false;
  for (int i = 0; i < B_COUNT; i++) if (bedParamIsLevel(i)) any |= cur[i] > 1e-4f || w[i] > 1e-4f;
  if (!any) return;
  const float dt = (float)n / SR;
  auto ease = [&](int i, float tau) { cur[i] += (w[i] - cur[i]) * std::min(1.f, dt / tau); };
  for (int i = 0; i < B_COUNT; i++) if (bedParamIsLevel(i) || i == B_GUST) ease(i, 2.0f);   // (a crossfade)
  for (int i : {B_WIND_F, B_HISS_F, B_RUMBLE_F, B_DRONE_F, B_CRACKLE_RATE, B_BREATH_RATE}) ease(i, 3.0f);
  ease(B_ENGINE_PITCH, 1.2f); ease(B_ENGINE_L, 0.1f); ease(B_ENGINE_R, 0.1f); ease(B_MUFFLE, 0.3f);
  if (ctr++ % 4 == 0 || !fan.b0) {
    fan.setWA("bandpass", 1100, 1.4);
    wind.setWA("bandpass", cur[B_WIND_F], 0.8);
    hiss.setWA("highpass", cur[B_HISS_F], 0.7);
    roarLp.setWA("lowpass", 250, 0.7);
    static const float MF[3] = {520, 1150, 2450};
    for (int k = 0; k < 3; k++) murB[k].setWA("bandpass", MF[k], 3);
  }
  const float kRum = 1 - std::exp(-(float)TAU2 * cur[B_RUMBLE_F] / SR);
  const float muffleF = 12000.f * std::pow(220.f / 12000.f, cur[B_MUFFLE]), kMuf = 1 - std::exp(-(float)TAU2 * muffleF / SR);
  const float muffleG = 1 - 0.45f * cur[B_MUFFLE];
  const double f0 = 67.5 * cur[B_ENGINE_PITCH], fd = cur[B_DRONE_F];
  const float breathHz = cur[B_BREATH_RATE] / 60.f;
  for (int i = 0; i < n; i++) {
    const double tt = t;
    t += 1.0 / SR;
    const float wn = r.pm();
    float c = 0, eng = 0;
    // a room: low air, a fan's band, the mains' hum, the lights' buzz
    if (cur[B_AIR] > 1e-4f) { lpAir += 0.05f * (wn - lpAir); c += lpAir * 0.10f * cur[B_AIR]; }
    if (cur[B_FAN] > 1e-4f) c += fan.run(r.pm()) * 0.012f * cur[B_FAN];
    if (cur[B_HUM] > 1e-4f) c += (float)(std::sin(TAU2 * 55 * tt) + 0.5 * std::sin(TAU2 * 110 * tt) + 0.25 * std::sin(TAU2 * 165 * tt)) * 0.0035f * cur[B_HUM];
    if (cur[B_BUZZ] > 1e-4f) c += (float)((std::sin(TAU2 * 120 * tt) + 0.6 * std::sin(TAU2 * 240 * tt)) * (0.6 + 0.4 * std::sin(TAU2 * 10 * tt))) * 0.0010f * cur[B_BUZZ];
    // a drive: partials over 67.5 Hz with a slow wobble; under way a 20 Hz grain and the roar
    if (cur[B_ENGINE] > 1e-4f) {
      ph[0] += f0 / SR;
      if (ph[0] > 1e6) ph[0] -= 1e6;
      const double p = TAU2 * ph[0];
      const double wob = 1 + 0.12 * std::sin(TAU2 * 0.65 * tt), grain = 1 - 0.35 * cur[B_ROAR] * (0.5 + 0.5 * std::sin(TAU2 * 20 * tt));
      eng += (float)((0.55 * std::sin(p) + std::sin(2 * p) + 0.35 * std::sin(3 * p) + 0.05 * cur[B_ROAR] * std::sin(12 * p)) * wob * grain) * 0.012f * cur[B_ENGINE];
    }
    if (cur[B_ROAR] > 1e-4f) { brownRoar = (brownRoar + r.pm() * 0.08f) * 0.995f; eng += roarLp.run(brownRoar * 6) * 0.03f * cur[B_ROAR]; }
    if (cur[B_HYPER] > 1e-4f) c += (float)((std::sin(TAU2 * 64 * tt) + 0.25 * std::sin(TAU2 * 785 * tt)) * (0.6 + 0.4 * std::sin(TAU2 * 16.7 * tt))) * 0.02f * cur[B_HYPER];
    // places: wind with gusts, hiss, a rumble, a drone, crackle, a crowd, machines, a star
    if (cur[B_WIND] > 1e-4f) {
      if ((gustT -= 1.f / SR) <= 0) { gustT = 0.8f + r() * 2.5f; gustTarget = 1 - cur[B_GUST] * r(); }
      gust += (gustTarget - gust) * 0.00004f;
      c += wind.run(r.pm()) * 0.08f * cur[B_WIND] * (0.35f + 0.65f * gust);
    }
    if (cur[B_HISS] > 1e-4f) c += hiss.run(r.pm()) * 0.012f * cur[B_HISS] * (float)(0.75 + 0.25 * std::sin(TAU2 * 0.13 * tt));
    if (cur[B_RUMBLE] > 1e-4f) {
      brownRum = (brownRum + r.pm() * 0.08f) * 0.995f;
      lpRum += kRum * (brownRum * 6 - lpRum);
      c += lpRum * 0.06f * cur[B_RUMBLE] * (float)(0.7 + 0.3 * std::sin(TAU2 * 0.08 * tt));
    }
    if (cur[B_DRONE] > 1e-4f)
      c += (float)((std::sin(TAU2 * fd * tt) + 0.8 * std::sin(TAU2 * fd * 1.007 * tt) + 0.3 * std::sin(TAU2 * fd * 1.5 * tt) + 0.15 * std::sin(TAU2 * fd * 2.003 * tt)) *
                   (0.6 + 0.4 * std::sin(TAU2 * 0.11 * tt))) * 0.006f * cur[B_DRONE];
    if (cur[B_CRACKLE] > 1e-4f) {
      if (r() < cur[B_CRACKLE_RATE] / SR) crack = 0.4f + 0.6f * r();
      c += crack * r.pm() * 0.05f * cur[B_CRACKLE];
      crack *= 0.992f;
    }
    if (cur[B_MURMUR] > 1e-4f)
      for (int k = 0; k < 3; k++) {
        if ((murmT[k] -= 1.f / SR) <= 0) murmT[k] = 0.12f + r() * 0.22f;
        const float target = murmT[k] > 0.1f ? 1.f : 0.2f;
        murm[k] += (target - murm[k]) * 0.0015f;
        c += murB[k].run(r.pm()) * murm[k] * (k == 0 ? 0.02f : k == 1 ? 0.014f : 0.006f) * cur[B_MURMUR];
      }
    if (cur[B_MACHINE] > 1e-4f) c += (float)(std::sin(TAU2 * 48 * tt) + 0.6 * std::sin(TAU2 * 96 * tt) + 0.3 * std::sin(TAU2 * 144 * tt)) * 0.004f * cur[B_MACHINE];
    if (cur[B_STAR] > 1e-4f) c += (float)((std::sin(TAU2 * 33 * tt) + 0.4 * std::sin(TAU2 * 99.2 * tt)) * (0.7 + 0.3 * std::sin(TAU2 * 0.05 * tt))) * 0.008f * cur[B_STAR];
    float L = c + eng * cur[B_ENGINE_L], R = c + eng * cur[B_ENGINE_R];
    if (cur[B_MUFFLE] > 1e-3f) {   // through the suit: low-passed and quieter
      muffL += kMuf * (L - muffL);
      muffR += kMuf * (R - muffR);
      L = muffL * muffleG;
      R = muffR * muffleG;
    }
    if (cur[B_BREATH] > 1e-4f) {   // your own breath in the helmet (never muffled)
      const double cyc = std::fmod(tt * breathHz, 1.0);
      const float e = cyc < 0.4 ? (float)std::pow(std::sin(TAU2 * 0.5 * cyc / 0.4), 2) : cyc < 0.45 ? 0.f : (float)std::pow(std::sin(TAU2 * 0.5 * (cyc - 0.45) / 0.55), 2) * 0.7f;
      const float b = wn * e * 0.006f * cur[B_BREATH];
      L += b;
      R += b;
    }
    // (the layers were voiced to sit quietly under a game's other sounds; the ambience bus fader brings them up)
    out[2 * i] += L * gain * 2;
    out[2 * i + 1] += R * gain * 2;
  }
  if (t > 1e6) t -= 1e6;
}

}  // namespace kosmos::snd
