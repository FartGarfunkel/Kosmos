// audio_gen.cpp: sounds made live on the audio thread from the owner's synth DSP pieces (snd::Osc, snd::Biquad, snd::Rng):
//   * EngineGen: a combustion engine as firing pulses (rpm/60 x cylinders/2 a second, each a little different) ringing
//     an exhaust's two resonances, a band-limited saw at the firing rate for the body, intake hiss with throttle,
//     saturation with load, pops and burble off the throttle; diesel knock; an electric motor's whine; a turbine's
//     spool whine and roar (ships, jets).
//   * TyreGen: rolling (hard: a low rumble; gravel: crunching grains; soft: a swish; snow: squeaky crunch) and sliding
//     (hard: a squeal; loose: a spray of grit) by the surface's sound tag, speed, slip and load.
//   * WindGen: air rushing past (falling, flying, a fast car) or the weather's wind: a band of noise rising with speed,
//     buffeting gusts, and a howl (a wandering resonance) in strong wind.
//   * RainGen: drops on the ground (thousands of tiny clicks and a hiss) and, under a roof, its drumming.
//   * ThrusterGen: a rocket or jet: brown roar, crackle at full power.
// The game thread sets their controls (atomics) every frame through audio::engineSound / tyreSound / windSound /
// rainSound / thrusterSound (held like audio::hold: they fade out a moment after the last call).
#include <algorithm>
#include <cmath>

#include "app.h"
#include "audio_internal.h"

namespace kosmos {
namespace aud {
namespace {

constexpr float TAU = 6.28318530718f;
inline float ease(float& v, float target, float k) { return v += (target - v) * k; }

struct EngineGen : Gen {
  std::atomic<float> rpm{900}, load{0}, throttle{0}, size{1};
  std::atomic<int> cylinders{4}, kind{0};
  float r = 900, ld = 0, th = 0, sz = 1;
  double ph = 0, ph2 = 0;
  float pulseEnv = 0, pulseAmp = 1, knock = 0, popEnv = 0;
  float nextJitter = 1;
  snd::Osc saw, whine, whine2;
  snd::Biquad ex1, ex2, body, intake, popF, knockF, dc;
  snd::Rng rng{0x51ed};
  int ctr = 0;
  float lastF1 = -1;
  void render(float* out, int n) override {
    const float kr = 1 - std::exp(-1.f / (0.04f * SR)), kl = 1 - std::exp(-1.f / (0.08f * SR));
    const int cyl = std::clamp(cylinders.load(std::memory_order_relaxed), 1, 16), kd = kind.load(std::memory_order_relaxed);
    const float rpmT = std::clamp(rpm.load(std::memory_order_relaxed), 0.f, 20000.f), loadT = std::clamp(load.load(std::memory_order_relaxed), 0.f, 1.f);
    const float thT = std::clamp(throttle.load(std::memory_order_relaxed), 0.f, 1.f);
    sz = std::clamp(size.load(std::memory_order_relaxed), 0.3f, 4.f);
    for (int i = 0; i < n; i++) {
      ease(r, rpmT, kr);
      ease(ld, loadT, kl);
      ease(th, thT, kl);
      if ((ctr++ & 63) == 0) {   // the resonances follow size and rpm a little
        const float f1 = 95.f / sz * (1 + r / 12000.f), f2 = 240.f / sz * (1 + r / 9000.f);
        if (std::abs(f1 - lastF1) > 0.5f) {
          ex1.set('b', f1, 2.5);
          ex2.set('b', f2, 3.5);
          body.set('l', 180 + 2600 * ld * std::min(1.f, r / 6000.f) + r * 0.08f, 0.8);
          intake.set('b', 900 + r * 0.25f, 1.2);
          popF.set('b', 420.f / std::sqrt(sz), 1.5);
          knockF.set('h', 1800, 0.7);
          dc.set('h', 25, 0.7);
          lastF1 = f1;
        }
      }
      float y = 0;
      if (kd == 2) {   // electric: a motor's whine (8 pole pairs) and its second harmonic, a little hum
        const float f = std::max(1.f, r / 60.f * 8);
        y = whine.next(f) * (0.10f + 0.10f * ld) + whine2.next(f * 2.02f) * 0.04f * (0.3f + th);
        y += saw.next(50) * 0.01f;
        y += intake.run(rng.pm()) * 0.03f * th;
      } else if (kd == 3) {   // turbine: spool whine over a roar
        const float f = std::max(1.f, r / 60.f * 23);
        y = whine.next(f) * 0.05f + whine2.next(f * 1.5f) * 0.02f;
        y += body.run(rng.pm()) * (0.25f + 0.45f * ld);
        y += ex1.run(rng.pm()) * 0.4f * ld;
      } else {   // petrol / diesel: firing pulses
        const float fire = std::max(0.5f, r / 60.f * cyl / 2.f);
        ph += fire * nextJitter / SR;
        if (ph >= 1) {   // a cylinder fires: each one a little different
          ph -= 1;
          nextJitter = 1 + rng.pm() * (kd == 1 ? 0.035f : 0.02f);
          pulseAmp = (0.55f + 0.45f * std::max(ld, th * 0.6f)) * (1 + rng.pm() * 0.12f);
          pulseEnv = 1;
          if (kd == 1) knock = 0.5f + 0.5f * ld;
          if (th < 0.08f && r > 2600 && rng() < 0.05f) popEnv = 0.6f + rng() * 0.4f;   // off the throttle: a pop
        }
        const float pulse = pulseEnv * pulseAmp;
        pulseEnv *= std::exp(-fire * 6.f / SR) * 0.9995f;
        float ex = ex1.run(pulse) * 3.0f + ex2.run(pulse) * 1.6f;
        float tone = body.run(saw.next(fire)) * (0.18f + 0.3f * ld);
        y = ex * 0.55f + tone + pulse * 0.08f;
        y += intake.run(rng.pm()) * (0.015f + 0.07f * th) * std::min(1.f, r / 3000.f);
        if (kd == 1) { y += knockF.run(rng.pm()) * knock * 0.18f; knock *= 0.9985f; }
        if (popEnv > 0.001f) { y += popF.run(rng.pm()) * popEnv * 0.9f; popEnv *= 0.9975f; }
        const float drive = 1.2f + 2.5f * ld;
        y = std::tanh(y * drive) / std::tanh(drive) * 0.6f;
      }
      out[i] = dc.run(y);
    }
  }
};

enum SurfKind { HARD, GRAVEL, SOFT, SNOW, METAL };
int surfKind(const std::string& s) {
  if (s == "gravel" || s == "sand" || s == "dirt") return GRAVEL;
  if (s == "grass" || s == "mud" || s == "wool" || s == "leaves" || s == "slime") return SOFT;
  if (s == "snow") return SNOW;
  if (s == "metal") return METAL;
  return HARD;   // stone, wood, glass (ice), concrete, asphalt
}

struct TyreGen : Gen {
  std::atomic<float> speed{0}, slip{0}, load{1};
  std::atomic<int> kind{HARD};
  float sp = 0, sl = 0, ld = 1, grain = 0, sqPh = 0, wob = 0;
  snd::Biquad roll, roll2, grit, squeal, squeal2, swish, hiss;
  snd::Rng rng{0x7e1e};
  int ctr = 0, lastKind = -1;
  float lastSp = -1;
  void render(float* out, int n) override {
    const float k = 1 - std::exp(-1.f / (0.05f * SR));
    const int kd = kind.load(std::memory_order_relaxed);
    const float spT = std::max(0.f, speed.load(std::memory_order_relaxed)), slT = std::clamp(slip.load(std::memory_order_relaxed), 0.f, 1.f);
    const float ldT = std::clamp(load.load(std::memory_order_relaxed), 0.f, 2.f);
    for (int i = 0; i < n; i++) {
      ease(sp, spT, k);
      ease(sl, slT, k);
      ease(ld, ldT, k);
      if ((ctr++ & 127) == 0 && (std::abs(sp - lastSp) > 0.2f || kd != lastKind)) {
        lastSp = sp;
        lastKind = kd;
        roll.set('l', 70 + sp * (kd == HARD ? 9 : 14), 0.9);
        roll2.set('b', 300 + sp * 10, 1.2);
        grit.set('b', kd == SNOW ? 2600 : 1700, kd == SNOW ? 3 : 1.4);
        swish.set('b', 500 + sp * 12, 0.9);
        squeal.set('b', 1100 + sp * 4, 18);
        squeal2.set('b', 2250 + sp * 8, 14);
        hiss.set('h', 900, 0.7);
      }
      const float roll01 = std::min(1.f, sp / 25.f), lvl = std::sqrt(std::min(1.f, sp / 30.f)) * (0.6f + 0.4f * ld);
      float y = 0;
      // rolling
      if (kd == HARD || kd == METAL) y += roll.run(rng.pm()) * lvl * 0.9f + roll2.run(rng.pm()) * lvl * 0.12f * roll01;
      else if (kd == SOFT) y += swish.run(rng.pm()) * lvl * 0.35f + roll.run(rng.pm()) * lvl * 0.4f;
      else {   // gravel / snow: grains popping under the tread
        const float rate = sp * (kd == SNOW ? 18.f : 45.f) * (0.5f + ld);
        if (rng() < rate / SR) grain = 0.4f + rng() * 0.6f;
        y += grit.run(rng.pm() * grain) * 1.6f * lvl + roll.run(rng.pm()) * lvl * 0.35f;
        grain *= kd == SNOW ? 0.996f : 0.992f;
      }
      // sliding
      if (sl > 0.01f && sp > 0.5f) {
        const float s = sl * std::min(1.f, sp / 8.f);
        if (kd == HARD) {   // a squeal: a resonant band that wobbles, and a tone in it
          wob += (rng.pm() * 0.5f - wob * 0.001f) * 0.002f;
          sqPh += (1150 + sp * 4) * (1 + wob * 0.05f) / SR;
          sqPh -= std::floor(sqPh);
          y += (squeal.run(rng.pm()) * 2.2f + squeal2.run(rng.pm()) * 1.2f + std::sin(TAU * sqPh) * 0.12f) * s;
        } else if (kd == METAL) y += squeal2.run(rng.pm()) * 2.0f * s;
        else y += hiss.run(rng.pm()) * 0.45f * s + grit.run(rng.pm()) * 0.8f * s;   // loose: a spray of grit
      }
      out[i] = y;
    }
  }
};

struct WindGen : Gen {
  std::atomic<float> speed{0};
  float sp = 0, gust = 0, gustT = 0, howlF = 600, howlT = 600, lastSp = -1;
  snd::Biquad band, low, howl, howl2;
  snd::Rng rng{0x3141};
  int ctr = 0;
  void render(float* out, int n) override {
    const float k = 1 - std::exp(-1.f / (0.15f * SR));
    const float spT = std::max(0.f, speed.load(std::memory_order_relaxed));
    for (int i = 0; i < n; i++) {
      ease(sp, spT, k);
      if ((ctr++ & 255) == 0) {
        if (rng() < 0.01f) gustT = rng() * std::min(1.f, sp / 15.f);
        if (rng() < 0.004f) howlT = 380 + rng() * 700 + sp * 6;
        if (std::abs(sp - lastSp) > 0.1f || std::abs(howlF - howlT) > 1) {
          lastSp = sp;
          band.set('b', 180 + sp * 14, 0.6);
          low.set('l', 90 + sp * 3, 0.7);
          howl.set('b', howlF, 22);
          howl2.set('b', howlF * 1.51f, 16);
        }
      }
      gust += (gustT - gust) * 0.00004f;
      howlF += (howlT - howlF) * 0.00002f;
      const float lvl = std::min(1.2f, (sp / 30.f) * (sp / 30.f) * 1.6f + sp / 60.f) * (1 + gust * 0.8f);
      float y = band.run(rng.pm()) * lvl * 0.5f + low.run(rng.pm()) * lvl * (0.6f + gust);
      const float howlAmt = std::clamp((sp - 12.f) / 18.f, 0.f, 1.f);
      if (howlAmt > 0) y += (howl.run(rng.pm()) * 3.f + howl2.run(rng.pm()) * 1.5f) * howlAmt * (0.4f + gust) * 0.5f;
      out[i] = y;
    }
  }
};

struct RainGen : Gen {
  std::atomic<float> intensity{0}, roof{0};
  float in = 0, rf = 0, drop = 0, roofDrop = 0;
  snd::Biquad hissF, dropF, roofF, roofF2, wash;
  snd::Rng rng{0x2a17};
  bool init = false;
  void render(float* out, int n) override {
    if (!init) { hissF.set('h', 2800, 0.7); dropF.set('b', 4200, 1.5); roofF.set('b', 420, 3); roofF2.set('b', 900, 4); wash.set('l', 600, 0.7); init = true; }
    const float k = 1 - std::exp(-1.f / (0.5f * SR));
    const float inT = std::clamp(intensity.load(std::memory_order_relaxed), 0.f, 1.f), rfT = std::clamp(roof.load(std::memory_order_relaxed), 0.f, 1.f);
    for (int i = 0; i < n; i++) {
      ease(in, inT, k);
      ease(rf, rfT, k);
      const float open = 1 - rf;
      const float rate = 300 + in * 3200;   // drops a second near enough to tell apart
      if (rng() < rate / SR) drop = (0.2f + rng() * 0.8f) * (rng() < 0.05f ? 1.6f : 1.f);
      if (rng() < rate * 0.35f / SR) roofDrop = 0.3f + rng() * 0.7f;
      float y = hissF.run(rng.pm()) * in * 0.22f * (0.35f + 0.65f * open);
      y += dropF.run(rng.pm() * drop) * 0.45f * in * open;
      y += wash.run(rng.pm()) * in * in * 0.25f;
      y += (roofF.run(rng.pm() * roofDrop) * 2.2f + roofF2.run(rng.pm() * roofDrop) * 1.2f) * in * rf;
      drop *= 0.985f;
      roofDrop *= 0.993f;
      out[i] = y;
    }
  }
};

struct ThrusterGen : Gen {
  std::atomic<float> power{0}, size{1};
  float pw = 0, brown = 0, crack = 0, lastPw = -1;
  snd::Biquad roar, rumble, hissF;
  snd::Rng rng{0x7a57};
  int ctr = 0;
  void render(float* out, int n) override {
    const float k = 1 - std::exp(-1.f / (0.06f * SR));
    const float pT = std::clamp(power.load(std::memory_order_relaxed), 0.f, 1.5f), sz = std::clamp(size.load(std::memory_order_relaxed), 0.2f, 5.f);
    for (int i = 0; i < n; i++) {
      ease(pw, pT, k);
      if ((ctr++ & 127) == 0 && std::abs(pw - lastPw) > 0.005f) {
        lastPw = pw;
        roar.set('l', (250 + pw * 1600) / std::sqrt(sz), 0.8);
        rumble.set('l', 70 / std::sqrt(sz), 0.9);
        hissF.set('h', 2500, 0.7);
      }
      brown = brown * 0.995f + rng.pm() * 0.1f;
      if (pw > 0.6f && rng() < (pw - 0.6f) * 120.f / SR) crack = 0.5f + rng() * 0.5f;
      float y = roar.run(rng.pm()) * pw * 0.7f + rumble.run(brown) * pw * 2.5f + hissF.run(rng.pm()) * pw * pw * 0.08f;
      y += rng.pm() * crack * 0.5f;
      crack *= 0.97f;
      out[i] = std::tanh(y * 1.5f) * 0.7f;
    }
  }
};

PlayParams genParams(const PlayParams& pIn, AudioBus bus) {
  PlayParams p = pIn;
  if (p.bus == AudioBus::Sfx && bus != AudioBus::Sfx) p.bus = bus;
  return p;
}

}  // namespace
}  // namespace aud

using namespace aud;

namespace audio {

void engineSound(const std::string& key, const EngineSound& e, const PlayParams& p) {
  auto* g = static_cast<EngineGen*>(holdGen("engine:" + key, [] { return std::make_shared<EngineGen>(); }, p));
  if (!g) return;
  g->rpm.store(e.rpm, std::memory_order_relaxed);
  g->load.store(e.load, std::memory_order_relaxed);
  g->throttle.store(e.throttle, std::memory_order_relaxed);
  g->size.store(e.size, std::memory_order_relaxed);
  g->cylinders.store(e.cylinders, std::memory_order_relaxed);
  g->kind.store(e.kind, std::memory_order_relaxed);
}
void tyreSound(const std::string& key, const TyreSound& t, const PlayParams& p) {
  auto* g = static_cast<TyreGen*>(holdGen("tyre:" + key, [] { return std::make_shared<TyreGen>(); }, p));
  if (!g) return;
  g->speed.store(t.speed, std::memory_order_relaxed);
  g->slip.store(t.slip, std::memory_order_relaxed);
  g->load.store(t.load, std::memory_order_relaxed);
  g->kind.store(surfKind(t.surface), std::memory_order_relaxed);
}
void thrusterSound(const std::string& key, float power, float size, const PlayParams& p) {
  auto* g = static_cast<ThrusterGen*>(holdGen("thruster:" + key, [] { return std::make_shared<ThrusterGen>(); }, p));
  if (!g) return;
  g->power.store(power, std::memory_order_relaxed);
  g->size.store(size, std::memory_order_relaxed);
}
void windSound(const std::string& key, float speed, const PlayParams& p) {
  auto* g = static_cast<WindGen*>(holdGen("wind:" + key, [] { return std::make_shared<WindGen>(); }, genParams(p, AudioBus::Ambience)));
  if (g) g->speed.store(speed, std::memory_order_relaxed);
}
void rainSound(const std::string& key, float intensity, float roof, const PlayParams& p) {
  auto* g = static_cast<RainGen*>(holdGen("rain:" + key, [] { return std::make_shared<RainGen>(); }, genParams(p, AudioBus::Ambience)));
  if (!g) return;
  g->intensity.store(intensity, std::memory_order_relaxed);
  g->roof.store(roof, std::memory_order_relaxed);
}

}  // namespace audio

namespace aud {
// offline renders of the generators (audio_test.cpp): n seconds with the controls given by `set` each 10 ms
std::vector<float> renderGen(const std::string& kind, double seconds, const std::function<void(Gen&, double)>& set) {
  std::shared_ptr<Gen> g;
  if (kind == "engine") g = std::make_shared<EngineGen>();
  else if (kind == "tyre") g = std::make_shared<TyreGen>();
  else if (kind == "wind") g = std::make_shared<WindGen>();
  else if (kind == "rain") g = std::make_shared<RainGen>();
  else if (kind == "thruster") g = std::make_shared<ThrusterGen>();
  if (!g) return {};
  std::vector<float> out((size_t)(seconds * SR), 0.f);
  const int step = SR / 100;
  for (size_t i = 0; i < out.size(); i += step) {
    set(*g, (double)i / SR);
    g->render(out.data() + i, (int)std::min<size_t>(step, out.size() - i));
  }
  return out;
}
void genSetEngine(Gen& g, const EngineSound& e) {
  auto& x = static_cast<EngineGen&>(g);
  x.rpm = e.rpm; x.load = e.load; x.throttle = e.throttle; x.size = e.size; x.cylinders = e.cylinders; x.kind = e.kind;
}
void genSetTyre(Gen& g, const TyreSound& t) {
  auto& x = static_cast<TyreGen&>(g);
  x.speed = t.speed; x.slip = t.slip; x.load = t.load; x.kind = surfKind(t.surface);
}
void genSetWind(Gen& g, float speed) { static_cast<WindGen&>(g).speed = speed; }
void genSetRain(Gen& g, float intensity, float roof) { auto& x = static_cast<RainGen&>(g); x.intensity = intensity; x.roof = roof; }
}  // namespace aud
}  // namespace kosmos
