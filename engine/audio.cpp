// audio.cpp: see audio.h. The device, the mixer (audio thread), the voices, decoding and caching, streaming, 3D and
// the API (game thread). The shared types: audio_internal.h. Components, commands and the editor panel:
// audio_scene.cpp; effects audio_fx.cpp; acoustics audio_env.cpp; live synthesis audio_gen.cpp; game sound
// audio_game.cpp.
//   Audio thread: pops commands (lock-free SPSC), mixes voices (buffers, streams, generators; each with its own
//   effects if any) into buses, the music synth into the music bus, the bed into the ambience bus, the bus effect
//   chains, the environment's reverb (early reflections + Freeverb) from the send, the world filter (underwater), ducks
//   under alerts and under speech, bus faders, the master chain, a soft-knee limiter; reports finished voices back
//   through a second SPSC queue. It never allocates for voices, never locks, never touches a file.
//   Game thread: owns every buffer, stream, generator and effect until the audio thread says it is done with it.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "app.h"
#include "audio_internal.h"

namespace kosmos {

using namespace aud;

static const char* kBus[NB] = {"master", "music", "sfx", "ambience", "voice", "ui"};
static const float kBusDefault[NB] = {0.8f, 0.55f, 1.0f, 0.8f, 1.0f, 0.8f};

const char* audioBusName(AudioBus b) { return (int)b < NB ? kBus[(int)b] : "sfx"; }
AudioBus audioBusOf(const std::string& n) {
  for (int i = 0; i < NB; i++) if (n == kBus[i]) return (AudioBus)i;
  return AudioBus::Sfx;
}

namespace aud {

Audio* A = nullptr;

void Stream::fill(u64 most) {   // streamer thread (the first stretch: the game thread, before the streamer sees it)
  if (failed.load() || eof.load()) return;
  if (!open) {
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 2, SR);
    if (ma_decoder_init_file(path.c_str(), &cfg, &dec) != MA_SUCCESS) { failed = true; return; }
    open = true;
  }
  int empties = 0;
  for (;;) {
    u64 wr = w.load(std::memory_order_relaxed), used = wr - r.load(std::memory_order_acquire), freeF = CAP - used;
    if (freeF < 2048 || used >= most) break;
    u64 wi = wr % CAP, n = std::min<u64>({freeF, CAP - wi, 16384});
    ma_uint64 got = 0;
    ma_decoder_read_pcm_frames(&dec, &ring[wi * 2], n, &got);
    w.store(wr + got, std::memory_order_release);
    if (got < n) {
      if (!loop || (got == 0 && ++empties > 2)) { eof = true; break; }
      ma_decoder_seek_to_pcm_frame(&dec, 0);
    }
  }
}
int Stream::read(float* out, int n) {   // audio thread: up to n stereo frames
  u64 rd = r.load(std::memory_order_relaxed), avail = w.load(std::memory_order_acquire) - rd;
  int k = (int)std::min<u64>(avail, (u64)n);
  for (int i = 0; i < k; i++) { u64 j = (rd + i) % CAP; out[2 * i] = ring[j * 2]; out[2 * i + 1] = ring[j * 2 + 1]; }
  r.store(rd + k, std::memory_order_release);
  return k;
}

Mixer::Mixer() {
  for (int b = 0; b < NB; b++) { busVol[b] = kBusDefault[b]; busMute[b] = false; peak[b] = 0; busG[b] = kBusDefault[b]; bus[b].assign(BLOCK * 2, 0.f); }
  for (auto* v : {&alertBuf, &sendBuf, &wetBuf, &tmp, &vbuf, &gbuf}) v->assign(BLOCK * 2, 0.f);
  env = std::make_unique<EnvDsp>();
}
Mixer::~Mixer() {
  for (auto& b : busFx) for (afx::Fx*& f : b) { delete f; f = nullptr; }
}
void mixerDefaults(Mixer& m) {
  for (int b = 0; b < NB; b++) { m.busVol[b] = kBusDefault[b]; m.busG[b] = kBusDefault[b]; m.busMute[b] = false; }
}

void Mixer::startVoice(const Cmd& c) {
  if ((!c.buf || c.buf->frames() < 2) && !c.st && !c.gen) { done.push(c.handle); return; }
  auto takeable = [](const Voice& v) { return v.on && !v.loop && !v.alert && v.fadeT > 0; };
  auto score = [](const Voice& v) {   // the quietest, nearest its end
    const float rem = v.buf ? 1.f - (float)(v.pos / std::max<size_t>(1, v.buf->frames())) : 1.f;
    return (v.gL + v.gR) * v.fade * rem;
  };
  const float outStep = 1.f / (0.006f * SR);   // a voice taken over fades out over 6 ms: never a click
  if (c.buf) {   // one sound's copies at most MAX_SAME at once: past that the oldest fades out
    int same = 0, oldest = -1;
    double oldPos = -1;
    for (int i = 0; i < MAXV; i++) {
      const Voice& v = voices[i];
      if (!v.on || v.buf != c.buf || v.fadeT <= 0) continue;
      same++;
      if (!v.loop && v.pos > oldPos) { oldPos = v.pos; oldest = i; }
    }
    if (same >= MAX_SAME && oldest >= 0) { voices[oldest].fadeT = 0; voices[oldest].fadeStep = outStep; }
  }
  int slot = -1, freeN = 0;
  for (int i = 0; i < MAXV; i++) if (!voices[i].on) { if (slot < 0) slot = i; freeN++; }
  if (freeN <= FREE_KEEP) {   // running short: the quietest takeable one starts fading now
    int victim = -1;
    float best = 1e9f;
    for (int i = 0; i < MAXV; i++) if (takeable(voices[i])) { float s = score(voices[i]); if (s < best) { best = s; victim = i; } }
    if (victim >= 0) { voices[victim].fadeT = 0; voices[victim].fadeStep = outStep; steals++; }
  }
  if (slot < 0) {   // none free at all: the quietest takeable one is cut (reported as done)
    float best = 1e9f;
    for (int i = 0; i < MAXV; i++) if (takeable(voices[i]) || (voices[i].on && voices[i].fadeT <= 0)) {
      float s = voices[i].fadeT <= 0 ? -1.f : score(voices[i]);
      if (s < best) { best = s; slot = i; }
    }
    if (slot < 0) { done.push(c.handle); return; }
    done.push(voices[slot].handle);
  }
  Voice& v = voices[slot];
  v = Voice();
  v.on = true; v.handle = c.handle; v.buf = c.buf; v.st = c.st; v.gen = c.gen; v.chain = c.chain; v.loop = c.loop; v.alert = c.alert;
  v.mono = c.spatial || (c.buf && c.buf->ch == 1) || c.gen;
  v.rate = v.rateT = std::clamp(c.rate, 0.125f, 8.f);
  v.gL = v.tL = c.gL; v.gR = v.tR = c.gR;
  v.bus = std::min<u8>(c.bus, NB - 1);
  v.send = v.sendT = c.send;
  const double now = frames.load(std::memory_order_relaxed) / (double)SR;
  v.wait = (int)(std::max((double)c.delay, c.at > 0 ? c.at - now : 0.0) * SR);   // at: an absolute start on the clock
  v.lpHz = c.lp;
  if (c.fade > 0) { v.fade = 0; v.fadeT = 1; v.fadeStep = 1.f / (c.fade * SR); }
}

void Mixer::command(const Cmd& c) {
  const double now = frames.load(std::memory_order_relaxed) / (double)SR;
  switch (c.t) {
    case Cmd::Play: startVoice(c); break;
    case Cmd::Stop:
      for (auto& v : voices)
        if (v.on && v.handle == c.handle) {
          const float step = 1.f / (std::max(0.003f, c.fade) * SR);
          if (c.at > now) { v.stopWait = (int)((c.at - now) * SR); v.stopStep = step; }   // a stop asked ahead
          else { v.fadeT = 0; v.fadeStep = step; }
        }
      break;
    case Cmd::Set:
      for (auto& v : voices)
        if (v.on && v.handle == c.handle) { v.tL = c.gL; v.tR = c.gR; v.rateT = std::clamp(c.rate, 0.125f, 8.f); v.lpHz = c.lp; v.sendT = c.send; }
      break;
    case Cmd::StopAll:
      for (auto& v : voices)
        if (v.on && (c.bus == 255 || v.bus == c.bus)) { v.fadeT = 0; v.fadeStep = 1.f / (std::max(0.003f, c.fade) * SR); }
      break;
    case Cmd::Music: music.command(c.mus); break;
    case Cmd::FxSlot: {
      if (c.bus >= NB || c.slot >= MAX_BUS_FX) { if (c.fx) trash.push(c.fx); break; }
      afx::Fx** s = busFx[c.bus];
      if (c.param == 1) {   // remove, close the gap
        if (s[c.slot]) trash.push(s[c.slot]);
        for (int i = c.slot; i + 1 < MAX_BUS_FX; i++) s[i] = s[i + 1];
        s[MAX_BUS_FX - 1] = nullptr;
      } else {
        if (s[c.slot] && !trash.push(s[c.slot])) { /* (trash full: leaks rather than freeing on this thread) */ }
        s[c.slot] = c.fx;
      }
      break;
    }
    case Cmd::FxParam:
      if (c.bus < NB && c.slot < MAX_BUS_FX && busFx[c.bus][c.slot]) busFx[c.bus][c.slot]->setParam(c.param, c.value);
      break;
    case Cmd::FxBypass:
      if (c.bus < NB && c.slot < MAX_BUS_FX && busFx[c.bus][c.slot]) busFx[c.bus][c.slot]->bypass = c.value > 0.5f;
      break;
  }
}

void Mixer::mix(float* out, int n) {
  const double t0 = nowSeconds();
  Cmd c;
  while (q.pop(c)) command(c);
  for (int done0 = 0; done0 < n; done0 += BLOCK) mixBlock(out + 2 * done0, std::min(BLOCK, n - done0));
  callbacks.fetch_add(1, std::memory_order_relaxed);
  const double took = nowSeconds() - t0, budget = (double)n / SR;
  cpu.store(cpu.load(std::memory_order_relaxed) * 0.95f + 0.05f * (float)(took / budget), std::memory_order_relaxed);
}

void Mixer::mixBlock(float* out, int n) {
  for (int b = 0; b < NB; b++) std::fill(bus[b].begin(), bus[b].begin() + 2 * n, 0.f);
  std::fill(alertBuf.begin(), alertBuf.begin() + 2 * n, 0.f);
  std::fill(sendBuf.begin(), sendBuf.begin() + 2 * n, 0.f);
  if (envIn.read()) { env->set(envIn.get()); talkDuck = envIn.get().talkDuck; }
  float gTarget[NB];
  for (int b = 0; b < NB; b++) gTarget[b] = busMute[b].load(std::memory_order_relaxed) ? 0.f : busVol[b].load(std::memory_order_relaxed);
  int act = 0;
  const float inv = 1.f / n;
  for (auto& v : voices) {
    if (!v.on) continue;
    act++;
    float* bdst = v.alert ? alertBuf.data() : bus[v.bus].data();
    float* dst = v.chain ? vbuf.data() : bdst;
    if (v.chain) std::fill(vbuf.begin(), vbuf.begin() + 2 * n, 0.f);
    const float sL = (v.tL - v.gL) * inv, sR = (v.tR - v.gR) * inv;
    const float send0 = v.send, sendStep = (v.sendT - v.send) * inv;
    v.rate += (v.rateT - v.rate) * std::min(1.f, n / (0.03f * SR));
    if (v.lpHz > 0 && v.lpHz < 18000) {
      if (std::abs(v.lpHz - v.lpSet) > v.lpSet * 0.02f) { v.lpL.set('l', v.lpHz, 0.7071); v.lpR.b0 = v.lpL.b0; v.lpR.b1 = v.lpL.b1; v.lpR.b2 = v.lpL.b2; v.lpR.a1 = v.lpL.a1; v.lpR.a2 = v.lpL.a2; v.lpSet = v.lpHz; }
    } else v.lpSet = 0;
    const float busGain = busG[v.bus];
    int got = n;
    const int start = std::min(v.wait, n);
    if (v.st) {   // a stream: read this block's frames ahead (pitch is 1 for streams)
      got = start + v.st->read(tmp.data() + 2 * start, n - start);
      if (got < n && !v.st->done()) {   // the streamer fell behind: silence for now, keep the voice
        std::fill(tmp.begin() + 2 * got, tmp.begin() + 2 * n, 0.f);
        got = n;
      }
    } else if (v.gen && start < n) v.gen->render(gbuf.data() + start, n - start);
    bool ended = false;
    float sendG = send0;
    for (int i = 0; i < n; i++) {
      v.gL += sL;
      v.gR += sR;
      sendG += sendStep;
      if (v.wait > 0) { v.wait--; continue; }
      if (v.stopWait >= 0 && v.stopWait-- == 0) { v.fadeT = 0; v.fadeStep = v.stopStep; v.stopWait = -1; }
      float l, r;
      if (v.st) {
        if (i >= got) { ended = true; break; }
        l = tmp[2 * i]; r = tmp[2 * i + 1];
      } else if (v.gen) {
        l = r = gbuf[i];
      } else {
        const Buffer& b = *v.buf;
        const size_t L = b.frames();
        size_t k = (size_t)v.pos;
        if (k + 1 >= L) {
          if (v.loop && L > 2) { v.pos -= (double)(L - 1); k = (size_t)v.pos; }
          else { ended = true; break; }
        }
        const float fr = (float)(v.pos - k);
        if (b.ch == 1) l = r = b.d[k] + (b.d[k + 1] - b.d[k]) * fr;
        else {
          l = b.d[2 * k] + (b.d[2 * k + 2] - b.d[2 * k]) * fr;
          r = b.d[2 * k + 1] + (b.d[2 * k + 3] - b.d[2 * k + 1]) * fr;
        }
        v.pos += v.rate;
      }
      if (v.mono && !(v.buf && v.buf->ch == 1) && !v.gen) l = r = 0.5f * (l + r);   // a stereo sound placed in 3D: its mid
      if (v.lpSet > 0) { l = v.lpL.run(l); r = v.lpR.run(r); }
      if (v.fadeStep > 0) {
        v.fade += v.fadeT > v.fade ? v.fadeStep : -v.fadeStep;
        if (v.fadeT <= 0 && v.fade <= 0) { ended = true; break; }
        if (v.fadeT > 0 && v.fade >= v.fadeT) { v.fade = v.fadeT; v.fadeStep = 0; }
      }
      const float L = l * v.gL * v.fade, R = r * v.gR * v.fade;
      dst[2 * i] += L;
      dst[2 * i + 1] += R;
      if (!v.chain && sendG > 0) { const float s = sendG * busGain; sendBuf[2 * i] += L * s; sendBuf[2 * i + 1] += R * s; }
    }
    v.send = v.sendT;
    if (v.chain) {   // the voice's own effects, then into its bus and the send
      v.chain->process(vbuf.data(), n);
      const float s = v.send * busGain;
      for (int i = 0; i < 2 * n; i++) { bdst[i] += vbuf[i]; if (s > 0) sendBuf[i] += vbuf[i] * s; }
    }
    if (ended || (v.st && v.st->done() && got < n)) { v.on = false; done.push(v.handle); }
  }
  active.store(act, std::memory_order_relaxed);
  const double t0 = frames.load(std::memory_order_relaxed) / (double)SR;
  music.render(bus[(int)AudioBus::Music].data(), n, t0);
  bed.render(bus[(int)AudioBus::Ambience].data(), n, 1.f);
  // each bus's effects (before its fader)
  for (int b = 1; b < NB; b++)
    for (afx::Fx* f : busFx[b]) if (f && !f->bypass) f->process(bus[b].data(), n);
  // the environment: the send through early reflections and the late reverb
  env->process(sendBuf.data(), wetBuf.data(), n);
  // an alert sounding: everything but the ui ducks under it (about 6 dB at full, in quickly, out over half a second);
  // speech on the voice bus: the music and the ambience dip under it
  const float atk = 1 - std::exp(-1.f / (0.01f * SR)), rel = 1 - std::exp(-1.f / (0.45f * SR));
  const float tAtk = 1 - std::exp(-1.f / (0.04f * SR)), tRel = 1 - std::exp(-1.f / (0.6f * SR));
  float pk[NB] = {};
  float* world = tmp.data();   // sfx, ambience, voice, alerts and the reverb: what the world filter hears
  float duck = 1, talk = 1;
  for (int i = 0; i < n; i++) {
    const float u = (float)i / n;
    const float a = std::max(std::abs(alertBuf[2 * i]), std::abs(alertBuf[2 * i + 1]));
    duckEnv += (a > duckEnv ? atk : rel) * (a - duckEnv);
    duck = 1 - 0.5f * std::min(1.f, duckEnv / 0.05f);
    float g[NB];
    for (int b = 0; b < NB; b++) g[b] = busG[b] + (gTarget[b] - busG[b]) * u;
    const float vl = std::max(std::abs(bus[4][2 * i]), std::abs(bus[4][2 * i + 1])) * g[4];
    talkEnv += (vl > talkEnv ? tAtk : tRel) * (vl - talkEnv);
    talk = 1 - (1 - talkDuck) * std::min(1.f, talkEnv / 0.02f);
    float wl = wetBuf[2 * i] * duck, wr = wetBuf[2 * i + 1] * duck, ml = 0, mr = 0;
    for (int b = 1; b < NB; b++) {
      const float bl = bus[b][2 * i] * g[b], br = bus[b][2 * i + 1] * g[b];
      pk[b] = std::max(pk[b], std::max(std::abs(bl), std::abs(br)));
      if (b == (int)AudioBus::Ui) { ml += bl; mr += br; continue; }
      const float dk = duck * (b == (int)AudioBus::Music || b == (int)AudioBus::Ambience ? talk : 1.f);
      if (b == (int)AudioBus::Music) { ml += bl * dk; mr += br * dk; }
      else { wl += bl * dk; wr += br * dk; }
    }
    wl += alertBuf[2 * i] * g[2];
    wr += alertBuf[2 * i + 1] * g[2];
    world[2 * i] = wl;
    world[2 * i + 1] = wr;
    out[2 * i] = ml;
    out[2 * i + 1] = mr;
  }
  duckNow.store(duck, std::memory_order_relaxed);
  talkNow.store(talk, std::memory_order_relaxed);
  env->world(world, n);
  worldLpNow.store(env->wlHz >= 20000 ? 0.f : env->wlHz, std::memory_order_relaxed);
  for (int i = 0; i < 2 * n; i++) out[i] += world[i];
  for (afx::Fx* f : busFx[0]) if (f && !f->bypass) f->process(out, n);   // the master chain
  const float master0 = busG[0];
  for (int i = 0; i < n; i++) {
    const float mg = master0 + (gTarget[0] - master0) * ((float)i / n);
    for (int k = 0; k < 2; k++) {   // a soft knee above 0.8 instead of hard clipping
      float x = out[2 * i + k] * mg, ax = std::abs(x);
      if (!std::isfinite(x)) x = 0;
      else if (ax > 0.8f) x = std::copysign(0.8f + 0.2f * std::tanh((ax - 0.8f) / 0.2f), x);
      out[2 * i + k] = x;
      pk[0] = std::max(pk[0], std::abs(x));
    }
  }
  for (int b = 0; b < NB; b++) {
    busG[b] = gTarget[b];
    peak[b].store(std::max(peak[b].load(std::memory_order_relaxed), pk[b]), std::memory_order_relaxed);
  }
  if (float* cp = cap.load(std::memory_order_acquire)) {
    u64 pos = capPos.load(std::memory_order_relaxed), len = capLen.load(std::memory_order_relaxed);
    u64 k = std::min<u64>(len - pos, (u64)n);
    std::copy(out, out + 2 * k, cp + 2 * pos);
    capPos.store(pos + k, std::memory_order_release);
  }
  frames.fetch_add((u64)n, std::memory_order_relaxed);
}

namespace {

void callback(ma_device* d, void* out, const void*, ma_uint32 n) { static_cast<Mixer*>(d->pUserData)->mix((float*)out, (int)n); }

std::shared_ptr<Buffer> decodeFile(const std::string& path) {
  ma_decoder dec;
  ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 0, SR);
  if (ma_decoder_init_file(path.c_str(), &cfg, &dec) != MA_SUCCESS) return nullptr;
  if (dec.outputChannels > 2) {
    ma_decoder_uninit(&dec);
    cfg = ma_decoder_config_init(ma_format_f32, 2, SR);
    if (ma_decoder_init_file(path.c_str(), &cfg, &dec) != MA_SUCCESS) return nullptr;
  }
  auto b = std::make_shared<Buffer>();
  b->ch = (int)dec.outputChannels;
  std::vector<float> chunk(8192 * b->ch);
  for (;;) {
    ma_uint64 got = 0;
    if (ma_decoder_read_pcm_frames(&dec, chunk.data(), 8192, &got) != MA_SUCCESS && got == 0) break;
    b->d.insert(b->d.end(), chunk.begin(), chunk.begin() + got * b->ch);
    if (got < 8192) break;
  }
  ma_decoder_uninit(&dec);
  if (b->frames() < 2) return nullptr;
  return b;
}

// a clip -> its cache key. synth: "synth:<name>#<take>[#loop]"; files: "file:<resolved path>". "" if it can't play.
struct Resolved { std::string key, path; bool synth = false, stream = false; snd::SynthInfo info; int take = 0; std::string name; };
Resolved resolve(const std::string& clipIn, const PlayParams& p, Rng& rng) {
  Resolved r;
  std::string clip = clipIn;
  if (size_t at = clip.rfind('@'); at != std::string::npos && at > 0 && (clip.rfind("file:", 0) == 0 || isAudioExt(clip.substr(0, at))))
    clip = clip.substr(0, at);   // "music.ogg@120": the tempo is the music's business
  if (clip.rfind("synth:", 0) == 0 || clip.rfind("babble:", 0) == 0) {
    r.name = clip.rfind("synth:", 0) == 0 ? clip.substr(6) : clip;
    if (!snd::synthInfo(r.name, r.info)) return r;
    r.synth = true;
    if (p.take >= 0) r.take = p.take % std::max(1, r.info.takes);
    else if (r.info.takes > 1) {   // a random take, never the one played last (no machine-gun repeats)
      int& last = A->lastTake[r.name];
      int t = (int)(rng.next() % (u64)(r.info.takes - 1));
      r.take = t >= last ? t + 1 : t;
      last = r.take;
    }
    r.key = "synth:" + r.name + "#" + std::to_string(r.take) + (p.loop ? "#loop" : "");
    return r;
  }
  auto memo = A->paths.find(clip);
  if (memo == A->paths.end()) {   // looked up once (a missing file is looked for again next time: it may appear)
    std::string path = resolvePath(clip);
    if (path.empty()) return r;
    bool big = false;
    if (FILE* f = fopen(path.c_str(), "rb")) { fseek(f, 0, SEEK_END); big = ftell(f) > 8 * 1024 * 1024; fclose(f); }
    memo = A->paths.emplace(clip, std::make_pair(path, big)).first;
  }
  r.path = memo->second.first;
  r.stream = p.stream || p.bus == AudioBus::Music || memo->second.second;
  r.key = "file:" + r.path;
  return r;
}

void requestLoad(const Resolved& r) {
  if (A->cache.count(r.key) || A->inflight.count(r.key)) return;
  A->inflight.insert(r.key);
  std::weak_ptr<Loader> wl = A->loader;
  std::string key = r.key, name = r.name, path = r.path;
  bool synth = r.synth, loop = key.size() > 5 && key.compare(key.size() - 5, 5, "#loop") == 0;
  int take = r.take;
  jobs().submit([wl, key, name, path, synth, loop, take] {
    std::shared_ptr<Buffer> b;
    if (synth) {
      b = std::make_shared<Buffer>();
      b->d = snd::synthRender(name, take, (u32)take * 7919u + 1);
      if (loop) snd::makeSeamless(b->d, 0.25f);
      if (b->d.size() < 2) b = nullptr;
    } else b = decodeFile(path);
    if (auto l = wl.lock()) {
      std::lock_guard<std::mutex> g(l->mx);
      l->done.push_back({key, b});
    }
  }, 100);
}

void pollLoads() {
  std::vector<std::pair<std::string, std::shared_ptr<Buffer>>> got;
  {
    std::lock_guard<std::mutex> g(A->loader->mx);
    got.swap(A->loader->done);
  }
  for (auto& [k, b] : got) {
    A->inflight.erase(k);
    if (!b) { A->failed.insert(k); KWARN("audio: can't make %s", k.c_str()); continue; }
    A->cache[k] = {b, A->now};
    A->cacheBytes += b->d.size() * sizeof(float);
  }
}

void evictCache() {
  constexpr size_t BUDGET = 256u << 20;
  while (A->cacheBytes > BUDGET) {
    auto victim = A->cache.end();
    for (auto it = A->cache.begin(); it != A->cache.end(); ++it)
      if (it->second.buf.use_count() == 1 && (victim == A->cache.end() || it->second.lastUse < victim->second.lastUse)) victim = it;
    if (victim == A->cache.end()) break;
    A->cacheBytes -= victim->second.buf->d.size() * sizeof(float);
    A->cache.erase(victim);
  }
}

// a fixed position held in the frame of the body it is in (or the one asked for)
void anchor(Live& l) {
  const Scene& sc = engine().scene;
  l.frame = l.p.frame ? l.p.frame : sc.planetAt(l.p.pos);
  l.local = l.frame && sc.get(l.frame) ? sc.world(l.frame).toLocal(l.p.pos) : l.p.pos;
  if (!sc.get(l.frame)) l.frame = 0;
}

// gains, pitch, filter and reverb send of a live voice from where it is (game thread, every frame)
void place(Live& l, double dt, Cmd& c) {
  float vol = l.p.volume * l.baseGain, rate = l.p.pitch * l.baseRate, lp = 0, send = l.p.reverb;
  c.gL = c.gR = vol;
  if (l.p.spatial) {
    dvec3 src = l.p.pos;
    const Scene& sc = engine().scene;
    if (l.p.entity && sc.get(l.p.entity)) src = sc.world(l.p.entity).pos;
    else if (l.frame && sc.get(l.frame)) src = sc.world(l.frame).toWorld(l.local);
    l.p.pos = src;
    dvec3 rel = src - A->lpos;
    double d = glm::length(rel);
    l.distance = (float)d;
    vec3 loc = vec3(glm::inverse(A->lrot) * rel);
    float att = distanceGain(d, l.p);
    float pan = d > 1e-4 ? std::clamp(loc.x / (float)d, -1.f, 1.f) : 0.f;
    pan *= std::clamp((float)d / std::max(0.25f, l.p.minDistance * 0.5f), 0.f, 1.f);   // at the head: centred
    float behind = d > 1e-4 ? std::max(0.f, loc.z / (float)d) : 0.f;
    float ang = (pan * 0.85f + 1) * (float)PI * 0.25f;
    float g = vol * att * (1 - 0.25f * behind);
    lp = std::min(20000.f * std::exp(-(float)d / 600.f), 20000.f * (1 - 0.72f * behind));   // air absorption, muffled behind
    lp = std::max(lp, 900.f);
    // occlusion: a wall between: quieter and duller (the room's reverb still carries it)
    float occGain = 1;
    if (l.p.occlude && att > 0) {
      envOcclusion(l, dt);
      occGain = std::pow(10.f, -l.occ * 15.f / 20.f);
      g *= occGain;
      lp = std::min(lp, l.occLp);
    }
    c.gL = g * std::cos(ang) * 1.41421f;
    c.gR = g * std::sin(ang) * 1.41421f;
    // the reverb falls off slower than the direct sound, and keeps more of an occluded one
    if (att > 1e-4f) send *= std::min(4.f, 1.f / std::sqrt(att)) * std::min(2.5f, 1.f / std::sqrt(occGain));
    if (l.p.doppler > 0 && dt > 0) {   // relative radial speed: + receding
      if (l.dPrev >= 0) {
        double dd = d - l.dPrev;
        float vi = std::abs(dd) > 50 ? 0.f : (float)(dd / dt);
        l.vr += (vi - l.vr) * std::min(1.f, (float)dt * 8);
      }
      rate *= std::clamp(343.f / (343.f + l.vr * l.p.doppler), 0.5f, 2.f);
    }
    l.dPrev = d;
  }
  c.rate = rate;
  c.lp = lp;
  c.send = send;
}

void sendPlay(Live& l, double at = 0) {
  Cmd c;
  c.t = Cmd::Play;
  c.handle = l.handle;
  c.buf = l.buf.get();
  c.st = l.st.get();
  c.gen = l.gen.get();
  c.chain = l.chain.get();
  c.bus = (u8)l.p.bus;
  c.loop = l.p.loop;
  c.alert = l.alert;
  c.spatial = l.p.spatial;
  c.fade = l.p.fadeIn;
  c.delay = l.p.delay;
  place(l, 0, c);
  l.lastL = c.gL; l.lastR = c.gR; l.lastRate = c.rate; l.lastLp = c.lp; l.lastSend = c.send;
  c.at = at;   // an absolute start on the mixer clock (music in sync), 0 now
  l.sent = A->send(c);   // (the queue full: tried again next frame)
}

void addStream(const std::shared_ptr<Stream>& s) {
  s->fill(SR / 2);   // the first half second now, so it starts at once (before the streamer sees it: one thread per decoder)
  if (s->failed) return;
  {
    std::lock_guard<std::mutex> g(A->smx);
    A->streams.push_back(s);
  }
  A->scv.notify_one();
}

void streamerLoop() {
  std::unique_lock<std::mutex> lk(A->smx);
  while (!A->squit) {
    A->scv.wait_for(lk, std::chrono::milliseconds(40));
    std::erase_if(A->streams, [](auto& s) { return s.use_count() == 1 || s->eof.load() || s->failed.load(); });
    auto list = A->streams;
    lk.unlock();
    for (auto& s : list) s->fill();
    lk.lock();
  }
}

void loadSettings() {
  json& s = settings()["audio"];
  if (!s.is_object()) s = json::object();
  for (const char* k : {"volume", "mute"}) if (!s[k].is_object()) s[k] = json::object();
  for (int b = 0; b < NB; b++) {
    A->mx->busVol[b] = std::clamp(s["volume"].value(kBus[b], kBusDefault[b]), 0.f, 1.f);
    A->mx->busMute[b] = s["mute"].value(kBus[b], false);
  }
  A->preview = s.value("previewInEditor", false);
}
void saveAudioSettings() {
  json& s = settings()["audio"];
  for (int b = 0; b < NB; b++) {
    s["volume"][kBus[b]] = A->mx->busVol[b].load();
    s["mute"][kBus[b]] = A->mx->busMute[b].load();
  }
  s["previewInEditor"] = A->preview;
  A->settingsDirty = true;
  A->settingsAt = A->now;
}

void bedCombine() {
  std::vector<std::pair<std::string, float>> all = A->bedFrame;
  if (!A->bedPreset.empty() && A->bedLevel > 0) all.push_back({A->bedPreset, A->bedLevel});
  A->bedFrame.clear();
  snd::BedTargets out, t;
  static const int layerOf[snd::B_COUNT] = {
      -1, -1, -1, -1, -1, snd::B_ENGINE, snd::B_ENGINE, snd::B_ENGINE, -1, -1, -1, snd::B_WIND, snd::B_WIND, -1, snd::B_HISS,
      -1, snd::B_RUMBLE, -1, snd::B_DRONE, -1, snd::B_CRACKLE, -1, snd::B_BREATH, -1, -1, -1, -1};
  float best[snd::B_COUNT] = {};
  for (auto& [name, w] : all) {
    if (!snd::bedPreset(name, t)) continue;
    for (int p = 0; p < snd::B_COUNT; p++) {
      if (snd::bedParamIsLevel(p)) out.v[p] = std::max(out.v[p], t.v[p] * w);
      else if (p == snd::B_MUFFLE) out.v[p] = std::max(out.v[p], t.v[p] * std::min(1.f, w));
      else if (layerOf[p] >= 0 && t.v[layerOf[p]] * w > best[p]) { best[p] = t.v[layerOf[p]] * w; out.v[p] = t.v[p]; }
    }
  }
  A->mx->bed.set(out);
}

// a music file's tempo: "battle.ogg@120" (bpm) or "@120/3" (beats a bar); the bar length in seconds, 0 unknown
double fileBar(const std::string& what) {
  size_t at = what.rfind('@');
  if (at == std::string::npos) return 0;
  double bpm = std::strtod(what.c_str() + at + 1, nullptr);
  size_t sl = what.find('/', at);
  int beats = sl != std::string::npos ? std::max(1, std::atoi(what.c_str() + sl + 1)) : 4;
  return bpm > 20 ? 60.0 / bpm * beats : 0;
}
// when a change asked with `sync` happens on the mixer clock (now if nothing keeps time)
double syncTime(MusicSync sync) {
  const double now = A->clock() + 0.12;
  if (sync == MusicSync::Now) return 0;
  if (A->musicFile && A->musicFileBar > 0) {
    const double len = sync == MusicSync::Beat ? A->musicFileBar / 4 : A->musicFileBar;
    const double k = std::ceil((now - A->musicFileStart) / len);
    return A->musicFileStart + std::max(0.0, k) * len;
  }
  if (A->director->playing()) return A->director->nextBoundary(sync == MusicSync::Beat ? 1 : sync == MusicSync::Bar ? 2 : 3, now);
  return 0;
}

}  // namespace

float distanceGain(double d, const PlayParams& p) {
  const double mn = std::max(0.01f, p.minDistance), mxd = std::max(p.maxDistance, p.minDistance + 0.01f);
  if (d <= mn) return 1;
  if (d >= mxd) return 0;
  double g = mn / (mn + std::max(0.f, p.rolloff) * (d - mn));
  double edge = std::clamp((mxd - d) / (mxd * 0.1), 0.0, 1.0);   // fades to nothing over the last tenth
  return (float)(g * edge * edge * (3 - 2 * edge));
}
bool isAudioExt(const std::string& p) {
  size_t dot = p.rfind('.');
  if (dot == std::string::npos) return false;
  std::string e = p.substr(dot + 1);
  if (size_t at = e.find('@'); at != std::string::npos) e = e.substr(0, at);
  for (auto& ch : e) ch = (char)std::tolower((unsigned char)ch);
  return e == "wav" || e == "mp3" || e == "flac" || e == "ogg";
}
std::string resolvePath(const std::string& clip) {
  std::string c = clip.rfind("file:", 0) == 0 ? clip.substr(5) : clip;
  if (size_t at = c.rfind('@'); at != std::string::npos) c = c.substr(0, at);
  if (c.empty()) return "";
  if (c[0] == '/' || (c.size() > 1 && c[1] == ':')) return fileExists(c) ? c : "";
  std::vector<std::string> tries = {paths::data(c), paths::asset(c), paths::root() + "/" + c, paths::userFile(c)};
  if (!paths::project().empty()) tries.insert(tries.begin(), {paths::projectFile(c), paths::projectFile("assets/" + c)});
  for (const std::string& p : tries)
    if (fileExists(p)) return p;
  return "";
}

}  // namespace aud

// ---- the API ----------------------------------------------------------------------------------------------------------
namespace audio {

bool running() { return A != nullptr; }
std::string deviceName() { return A && A->mode == DevMode::Device ? A->devName : std::string(); }

int play(const std::string& clip, const PlayParams& pIn) { return playClock(clip, pIn, 0); }

// (parity1) sound variations: "a|b|c" or a *.sounds.json list -> one clip, never the last one again; random pitch/volume
namespace {
struct SoundList {
  std::vector<std::string> clips;
  vec2 pitch{1, 1}, volume{1, 1};
  i64 mtime = 0;
};
std::unordered_map<std::string, SoundList> g_lists;
std::unordered_map<std::string, int> g_lastPick;
}  // namespace
std::string pickVariation(const std::string& clip, PlayParams& p) {
  if (!A) return clip;
  bool listFile = clip.size() > 12 && clip.compare(clip.size() - 12, 12, ".sounds.json") == 0;
  if (clip.find('|') == std::string::npos && !listFile && p.pitchRandom <= 0 && p.volumeRandom <= 0) return clip;
  SoundList* L = nullptr;
  SoundList inl;
  if (listFile) {
    std::string path = aud::resolvePath(clip);
    i64 mt = path.empty() ? 0 : fileMTime(path);
    SoundList& sl = g_lists[clip];
    if (!path.empty() && mt != sl.mtime) {   // (re)read when it changes
      sl = SoundList{};
      sl.mtime = mt;
      std::string text;
      try {
        if (!readFile(path, text)) throw std::runtime_error("cannot read");
        json j = json::parse(text, nullptr, true, true);
        for (auto& c : j.value("clips", json::array()))
          if (c.is_string()) sl.clips.push_back(c.get<std::string>());
        auto range = [&](const char* k, vec2& out) {
          if (j.contains(k) && j[k].is_array() && j[k].size() == 2) out = vec2(j[k][0].get<float>(), j[k][1].get<float>());
        };
        range("pitch", sl.pitch);
        range("volume", sl.volume);
      } catch (const std::exception& e) {
        KWARN("audio: sound list %s: %s", path.c_str(), e.what());
      }
    }
    L = &sl;
  } else {
    size_t a = 0;
    while (a <= clip.size()) {
      size_t b = clip.find('|', a);
      if (b == std::string::npos) b = clip.size();
      std::string c = clip.substr(a, b - a);
      while (!c.empty() && c.front() == ' ') c.erase(0, 1);
      while (!c.empty() && c.back() == ' ') c.pop_back();
      if (!c.empty()) inl.clips.push_back(c);
      a = b + 1;
    }
    L = &inl;
  }
  auto rnd = [](float lo, float hi) { return lo + (hi - lo) * (float)A->rng.uniform(); };
  p.pitch *= rnd(L->pitch.x, L->pitch.y) * (1 + rnd(-p.pitchRandom, p.pitchRandom));
  p.volume *= rnd(L->volume.x, L->volume.y) * (1 + rnd(-p.volumeRandom, p.volumeRandom));
  p.pitch = std::max(0.05f, p.pitch), p.volume = std::max(0.0f, p.volume);
  int n = (int)L->clips.size();
  if (n == 0) return listFile ? std::string() : clip;
  int& last = g_lastPick.try_emplace(clip, -1).first->second;
  int i = (int)(A->rng.next() % (u64)(n > 1 && last >= 0 ? n - 1 : n));
  if (n > 1 && last >= 0 && i >= last) i++;   // never the one played last
  last = i;
  if (g_lastPick.size() > 4096) g_lastPick.clear();
  return L->clips[i];
}

int playClock(const std::string& clipIn, const PlayParams& pIn, double at) {
  if (!A || clipIn.empty()) return 0;
  PlayParams p = pIn;
  const std::string clip = pickVariation(clipIn, p);   // (parity1)
  if (clip.empty()) return 0;
  Resolved r = resolve(clip, p, A->rng);
  if (r.key.empty()) {
    if (!A->failed.count(clip)) { A->failed.insert(clip); KWARN("audio: no sound '%s' (a file in data/ or assets/, or synth:<name>: audio.list synth)", clip.c_str()); }
    return 0;
  }
  Live l;
  l.handle = A->nextHandle++;
  l.clip = clip;
  l.asked = A->now;
  if (r.synth) {
    if (!p.loop && r.info.gap > 0) {   // the same sound again too soon (at the same place): once is enough
      std::string gk = r.name;
      if (p.spatial) gk += strf("@%lld,%lld,%lld", (long long)std::floor(p.pos.x / 2), (long long)std::floor(p.pos.y / 2), (long long)std::floor(p.pos.z / 2));
      auto it = A->lastPlay.find(gk);
      if (it != A->lastPlay.end() && A->now - it->second < r.info.gap) return 0;
      A->lastPlay[gk] = A->now;
      if (A->lastPlay.size() > 4096) A->lastPlay.clear();
    }
    l.baseGain = r.info.gain;
    l.alert = r.info.alert;
    if (p.jitter) {
      if (r.info.pv > 0) l.baseRate = 1 + ((float)A->rng.uniform() * 2 - 1) * r.info.pv;
      if (r.info.jitter) l.baseGain *= 0.85f + 0.15f * (float)A->rng.uniform();
    }
  }
  if (!p.fx.empty()) {
    std::string err;
    l.chain = afx::parseChain(p.fx, &err);
    if (!l.chain) KWARN("audio: %s: %s", clip.c_str(), err.c_str());
  }
  l.p = p;
  l.key = r.key;
  if (p.spatial && !p.entity) anchor(l);
  if (r.stream) {
    l.st = std::make_shared<Stream>();
    l.st->path = r.path;
    l.st->loop = p.loop;
    addStream(l.st);
    if (l.st->failed) { KWARN("audio: can't open %s", r.path.c_str()); return 0; }
  }
  int h = l.handle;
  if (l.st) {
    A->live[h] = std::move(l);
    sendPlay(A->live[h], at);
    return h;
  }
  auto it = A->cache.find(r.key);
  if (it != A->cache.end()) {
    it->second.lastUse = A->now;
    l.buf = it->second.buf;
    A->live[h] = std::move(l);
    sendPlay(A->live[h], at);
  } else {
    if (A->failed.count(r.key)) return 0;
    requestLoad(r);
    A->live[h] = std::move(l);   // sent when its sound is made (pollLoads -> update)
  }
  return h;
}
// a generator as a voice (audio_gen.cpp): held like hold(), keyed
int playGen(const std::string& key, std::shared_ptr<Gen> g, const PlayParams& pIn) {
  if (!A || !g) return 0;
  Live l;
  l.handle = A->nextHandle++;
  l.clip = "gen:" + key;
  l.asked = A->now;
  l.p = pIn;
  l.p.loop = true;
  if (l.p.fadeIn <= 0) l.p.fadeIn = 0.08f;
  l.gen = std::move(g);
  if (!l.p.fx.empty()) l.chain = afx::parseChain(l.p.fx);
  if (l.p.spatial && !l.p.entity) anchor(l);
  int h = l.handle;
  A->live[h] = std::move(l);
  sendPlay(A->live[h]);
  return h;
}
int playAt(const std::string& clip, dvec3 pos, float volume, AudioBus bus) {
  PlayParams p;
  p.spatial = true;
  p.pos = pos;
  p.volume = volume;
  p.bus = bus;
  return play(clip, p);
}
int playUi(const std::string& clip, float volume) {
  PlayParams p;
  p.bus = AudioBus::Ui;
  p.volume = volume;
  p.reverb = 0;
  p.occlude = false;
  return play(clip, p);
}
void stopAt(int handle, float fadeOut, double at) {   // at: the mixer clock (0 now)
  if (!A) return;
  auto it = A->live.find(handle);
  if (it == A->live.end()) return;
  if (!it->second.sent) { A->live.erase(it); return; }
  it->second.stopped = true;
  Cmd c;
  c.t = Cmd::Stop;
  c.handle = handle;
  c.fade = fadeOut;
  c.at = at;
  A->send(c);
}
void stop(int handle, float fadeOut) { stopAt(handle, fadeOut, 0); }
void stopAll(float fadeOut, bool includeMusic) {
  if (!A) return;
  std::vector<int> hs;
  for (auto& [h, l] : A->live)
    if (includeMusic || (h != A->musicFile && std::find(A->stems.begin(), A->stems.end(), h) == A->stems.end())) hs.push_back(h);
  for (int h : hs) stop(h, fadeOut);
  A->holds.clear();
  if (includeMusic) music("");
}
bool isPlaying(int handle) { return A && A->live.count(handle) && !A->live[handle].stopped; }
void setVolume(int handle, float v) { if (A && A->live.count(handle)) A->live[handle].p.volume = v; }
void setPitch(int handle, float p) { if (A && A->live.count(handle)) A->live[handle].p.pitch = p; }
void setPosition(int handle, dvec3 pos) {
  if (!A || !A->live.count(handle)) return;
  Live& l = A->live[handle];
  l.p.pos = pos;
  l.p.entity = 0;
  anchor(l);
}
bool holdFresh(const std::string& key, const PlayParams& pIn, const std::string& clip) {   // an existing hold: refreshed
  auto it = A->holds.find(key);
  if (it == A->holds.end()) return false;
  auto lt = A->live.find(it->second);
  if (lt != A->live.end() && !lt->second.stopped && lt->second.clip == clip) {
    Live& l = lt->second;
    l.p.volume = pIn.volume; l.p.pitch = pIn.pitch; l.p.pos = pIn.pos; l.p.entity = pIn.entity; l.p.frame = pIn.frame;
    if (l.p.spatial && !l.p.entity) anchor(l);
    l.asked = A->now;
    return true;
  }
  stop(it->second, 0.1f);
  A->holds.erase(it);
  return false;
}
void hold(const std::string& key, const std::string& clip, const PlayParams& pIn) {
  if (!A || holdFresh(key, pIn, clip)) return;
  PlayParams p = pIn;
  p.loop = true;
  if (p.fadeIn <= 0) p.fadeIn = 0.06f;
  int h = play(clip, p);
  if (!h) return;
  A->holds[key] = h;
  A->live[h].holdKey = key;
}
// a held generator: made by `make` on the first call (and after it stopped); refreshed after that
Gen* holdGen(const std::string& key, const std::function<std::shared_ptr<Gen>()>& make, const PlayParams& p) {
  if (!A) return nullptr;
  const std::string clip = "gen:" + key;
  if (holdFresh(key, p, clip)) return A->live[A->holds[key]].gen.get();
  int h = playGen(key, make(), p);
  if (!h) return nullptr;
  A->holds[key] = h;
  A->live[h].holdKey = key;
  return A->live[h].gen.get();
}
void preload(const std::string& clip, bool loop) {
  if (!A) return;
  PlayParams p;
  p.loop = loop;
  p.take = 0;
  Resolved r = resolve(clip, p, A->rng);
  if (r.key.empty() || r.stream) return;
  if (r.synth)   // every take
    for (int t = 0; t < r.info.takes; t++) { r.take = t; r.key = "synth:" + r.name + "#" + std::to_string(t) + (loop ? "#loop" : ""); requestLoad(r); }
  else requestLoad(r);
}
void setBusVolume(AudioBus b, float v) {
  if (!A || (int)b >= NB) return;
  A->mx->busVol[(int)b] = std::clamp(v, 0.f, 1.f);
  saveAudioSettings();
}
float busVolume(AudioBus b) { return A && (int)b < NB ? A->mx->busVol[(int)b].load() : 0.f; }
void setBusMute(AudioBus b, bool m) {
  if (!A || (int)b >= NB) return;
  A->mx->busMute[(int)b] = m;
  saveAudioSettings();
}

void music(const std::string& what, u32 seed, float fade, MusicSync sync) {
  if (!A) return;
  const bool off = what.empty() || what == "off", file = !off && (what.rfind("file:", 0) == 0 || isAudioExt(what));
  if (file && resolvePath(what).empty()) { KWARN("music: no file '%s'", what.c_str()); return; }   // (what plays goes on)
  if (!off && !file && snd::musicPickStyle(what, 0.5f).empty()) { KWARN("music: no mood or style '%s' (audio.list moods / styles)", what.c_str()); return; }
  const double at = syncTime(sync);   // 0: now
  for (int h : A->stems) stopAt(h, std::max(0.05f, fade), at);
  A->stems.clear();
  A->stemFrom.clear();
  if (A->musicFile) { stopAt(A->musicFile, std::max(0.05f, sync == MusicSync::Now ? fade : std::min(fade, 1.5f)), at); A->musicFile = 0; }
  A->musicAsked = what == "off" ? "" : what;
  if (off) { A->director->stop(fade); return; }
  if (file) {
    A->director->stop(sync == MusicSync::Now ? fade : 0.6f, at);
    PlayParams p;
    p.bus = AudioBus::Music;
    p.loop = true;
    p.stream = true;
    p.fadeIn = sync == MusicSync::Now ? std::max(0.05f, fade) : 0.01f;
    p.reverb = 0;
    p.occlude = false;
    A->musicFile = playClock(what, p, at);   // on the boundary
    A->musicFileStart = (at > 0 ? at : A->clock()) + 0.02;
    A->musicFileBar = fileBar(what);
    if (!A->musicFile) A->musicAsked.clear();
    return;
  }
  A->director->play(what, seed, fade, (int)sync);
  if (A->director->mood().empty()) A->musicAsked.clear();
}
std::string musicNow() { return A ? A->musicAsked : std::string(); }
void musicStinger(const std::string& name, MusicSync sync) {
  if (!A) return;
  if (name.rfind("file:", 0) == 0 || isAudioExt(name)) {
    PlayParams p;
    p.bus = AudioBus::Music;
    p.reverb = 0;
    p.occlude = false;
    playClock(name, p, syncTime(sync));
    return;
  }
  A->director->stinger(name, (int)sync);
}
void musicIntensity(float x) {
  if (!A) return;
  A->intensity = std::clamp(x, 0.f, 1.f);
  A->director->setIntensity(A->intensity);
}
float musicIntensity() { return A ? A->intensity : 0.f; }
void musicStems(const std::vector<std::string>& files, const std::vector<float>& from, float bpm, float fade) {
  if (!A) return;
  music("", 0, fade);
  const double at = A->clock() + 0.25;   // every stem starts on the same sample
  for (size_t i = 0; i < files.size(); i++) {
    PlayParams p;
    p.bus = AudioBus::Music;
    p.loop = true;
    p.stream = true;
    p.reverb = 0;
    p.occlude = false;
    p.fadeIn = std::max(0.05f, fade);
    p.volume = 0;
    Resolved r = resolve(files[i], p, A->rng);
    if (r.key.empty()) { KWARN("music: no stem '%s'", files[i].c_str()); continue; }
    Live l;
    l.handle = A->nextHandle++;
    l.clip = files[i];
    l.asked = A->now;
    l.p = p;
    l.key = r.key;
    l.st = std::make_shared<Stream>();
    l.st->path = r.path;
    l.st->loop = true;
    addStream(l.st);
    if (l.st->failed) continue;
    int h = l.handle;
    A->live[h] = std::move(l);
    sendPlay(A->live[h], at);
    A->stems.push_back(h);
    A->stemFrom.push_back(i < from.size() ? from[i] : (float)i / std::max<size_t>(1, files.size()));
  }
  A->musicAsked = files.empty() ? "" : "stems:" + files[0];
  A->musicFileStart = at;
  A->musicFileBar = bpm > 20 ? 4 * 60.0 / bpm : 0;
}
json musicInfo() {
  if (!A) return json();
  json j = A->director->info();
  j["intensity"] = A->intensity;
  j["asked"] = A->musicAsked;
  if (A->musicFile || !A->stems.empty()) {
    j["file"] = true;
    j["bar"] = A->musicFileBar;
    j["position"] = A->clock() - A->musicFileStart;
    j["stems"] = (int)A->stems.size();
  }
  j["clock"] = A->clock();
  return j;
}
void bed(const std::string& preset, float level) {
  if (!A) return;
  A->bedPreset = preset == "off" ? "" : preset;
  A->bedLevel = level;
}
void bedAdd(const std::string& preset, float w) { if (A && w > 0) A->bedFrame.push_back({preset, w}); }
bool previewInEditor() { return A && A->preview; }
void setPreviewInEditor(bool on) {
  if (!A) return;
  A->preview = on;
  saveAudioSettings();
}
void listener(dvec3& pos, dquat& rot) {
  pos = A ? A->lpos : dvec3(0);
  rot = A ? A->lrot : dquat(1, 0, 0, 0);
}
void setListener(dvec3 pos, dquat rot) {
  if (!A) return;
  A->lOverride = true;
  A->lOvPos = pos;
  A->lOvRot = rot;
}

std::vector<float> renderClip(const std::string& clip, int take, u32 seed) {
  if (clip.rfind("synth:", 0) == 0) return snd::synthRender(clip.substr(6), take, seed);
  if (clip.rfind("babble:", 0) == 0) return snd::synthRender(clip, take, seed);
  std::string path = resolvePath(clip);
  auto b = path.empty() ? nullptr : decodeFile(path);
  if (!b) return {};
  if (b->ch == 1) return b->d;
  std::vector<float> m(b->frames());
  for (size_t i = 0; i < m.size(); i++) m[i] = 0.5f * (b->d[2 * i] + b->d[2 * i + 1]);
  return m;
}
bool writeWav(const std::string& path, const std::vector<float>& s, int ch, int rate) {
  std::string out;
  auto u32le = [&](u32 v) { for (int i = 0; i < 4; i++) out.push_back((char)((v >> (8 * i)) & 255)); };
  auto u16le = [&](u16 v) { out.push_back((char)(v & 255)); out.push_back((char)(v >> 8)); };
  const u32 dataBytes = (u32)s.size() * 2;
  out += "RIFF"; u32le(36 + dataBytes); out += "WAVEfmt "; u32le(16); u16le(1); u16le((u16)ch); u32le((u32)rate);
  u32le((u32)(rate * ch * 2)); u16le((u16)(ch * 2)); u16le(16); out += "data"; u32le(dataBytes);
  out.reserve(out.size() + dataBytes);
  for (float x : s) u16le((u16)(i16)std::lround(std::clamp(x, -1.f, 1.f) * 32767.f));
  return writeFile(path, out);
}
bool capture(const std::string& path, double seconds) {
  if (!A || A->capturing) return false;
  seconds = std::clamp(seconds, 0.1, 120.0);
  A->capBuf.assign((size_t)(seconds * SR) * 2, 0.f);
  A->capPath = path;
  A->capturing = true;
  A->mx->capPos = 0;
  A->mx->capLen = (u64)(seconds * SR);
  A->mx->cap.store(A->capBuf.data(), std::memory_order_release);
  return true;
}

json status(bool voices) {
  json j;
  if (!A) return json{{"running", false}};
  j["running"] = true;
  j["mode"] = A->mode == DevMode::Device ? "device" : A->mode == DevMode::Null ? "null" : "offline";
  j["device"] = A->devName;
  j["backend"] = A->backend;
  j["clock"] = A->clock();
  j["voices"] = (int)A->live.size();
  j["mixing"] = A->mx->active.load();
  j["steals"] = A->mx->steals.load();
  j["musicVoices"] = A->mx->music.voices();
  j["cpu"] = A->mx->cpu.load();
  j["cache"] = {{"entries", (int)A->cache.size()}, {"bytes", (double)A->cacheBytes}, {"loading", (int)A->inflight.size()}};
  j["music"] = {{"asked", A->musicAsked}, {"style", A->director->style()}, {"seed", A->director->seed()},
                {"t", A->director->pieceTime()}, {"length", A->director->pieceLength()}, {"intensity", A->intensity}};
  j["bed"] = A->bedPreset;
  j["preview"] = A->preview;
  j["duck"] = {{"alert", A->mx->duckNow.load()}, {"speech", A->mx->talkNow.load()}};
  json b = json::object();
  for (int i = 0; i < NB; i++)
    b[kBus[i]] = {{"volume", A->mx->busVol[i].load()}, {"mute", A->mx->busMute[i].load()}, {"peak", A->mx->peak[i].load()}, {"fx", (int)A->busFx[i].size()}};
  j["buses"] = b;
  j["listener"] = {A->lpos.x, A->lpos.y, A->lpos.z};
  AudioEnvironment e = environment();
  j["environment"] = {{"estimate", e.estimate}, {"zone", e.zone}, {"enclosure", e.enclosure}, {"sky", e.sky}, {"meanDistance", e.meanDistance},
                      {"wet", e.wet}, {"roomSize", e.roomSize}, {"underwater", e.underwater}, {"worldLp", A->mx->worldLpNow.load()}};
  j["game"] = gameStatus();
  if (voices) {
    json v = json::array();
    for (auto& [h, l] : A->live)
      v.push_back({{"handle", h}, {"clip", l.clip}, {"bus", kBus[(int)l.p.bus]}, {"volume", l.p.volume}, {"loop", l.p.loop},
                   {"spatial", l.p.spatial}, {"distance", l.distance}, {"pitch", l.lastRate}, {"lp", l.lastLp}, {"occlusion", l.occ},
                   {"state", l.stopped ? "stopping" : l.sent ? "playing" : "loading"}, {"hold", l.holdKey}});
    j["list"] = v;
  }
  return j;
}

bool start() {
  if (A) return true;
  A = new Audio();
  A->mx = std::make_unique<Mixer>();
  loadSettings();
  for (int b = 0; b < NB; b++) A->mx->busG[b] = A->mx->busVol[b].load();
  // which output: --audio device|null|off (or KOSMOS_AUDIO); headless runs (offscreen video) default to the null device
  std::string want = "device";
  const char* env = getenv("KOSMOS_AUDIO");
  const char* vd = getenv("SDL_VIDEODRIVER");
  if ((vd && !strcmp(vd, "offscreen")) || getenv("KOSMOS_HEADLESS")) want = "null";   // (platform: KOSMOS_HEADLESS, Wine's hidden window)
  if (env && *env) want = env;
  auto& args = engine().args;
  for (size_t i = 0; i + 1 < args.size(); i++) if (args[i] == "--audio") want = args[i + 1];
  for (auto& a : args) if (a == "--no-audio") want = "off";
  ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
  cfg.playback.format = ma_format_f32;
  cfg.playback.channels = 2;
  cfg.sampleRate = SR;
  cfg.dataCallback = callback;
  cfg.pUserData = A->mx.get();
  cfg.periodSizeInMilliseconds = 10;
  cfg.performanceProfile = ma_performance_profile_low_latency;
  auto tryOpen = [&](const ma_backend* backends, ma_uint32 n) {
    if (ma_context_init(backends, n, nullptr, &A->ctx) != MA_SUCCESS) return false;
    A->ctxOk = true;
    if (ma_device_init(&A->ctx, &cfg, &A->dev) == MA_SUCCESS) {
      A->devOk = true;
      if (ma_device_start(&A->dev) == MA_SUCCESS) return true;
      ma_device_uninit(&A->dev);
      A->devOk = false;
    }
    ma_context_uninit(&A->ctx);
    A->ctxOk = false;
    return false;
  };
  if (want == "device" && tryOpen(nullptr, 0)) {
    A->mode = DevMode::Device;
    A->devName = A->dev.playback.name;
    A->backend = ma_get_backend_name(A->ctx.backend);
  } else {
    if (want == "device") KWARN("audio: no sound device; using a silent one (everything still runs)");
    ma_backend nul[] = {ma_backend_null};
    if (want != "off" && tryOpen(nul, 1)) { A->mode = DevMode::Null; A->backend = "null"; }
    else A->mode = DevMode::Offline;
  }
  A->streamer = std::thread(streamerLoop);
  A->director = std::make_unique<snd::MusicDirector>(
      [](const snd::MusicCmd& m) { Cmd c; c.t = Cmd::Music; c.mus = m; A->send(c); }, [] { return A->clock(); });
  snd::synthLoad();
  A->sfxMTime = snd::synthTablesMTime();
  A->musicMTime = snd::musicTablesMTime();
  fxLoadDefaults();
  std::string out = A->mode == DevMode::Device ? "device '" + A->devName + "' via " + A->backend
                    : A->mode == DevMode::Null ? std::string("null device (silent)") : std::string("offline (no device)");
  KLOG("audio: %s, 48 kHz stereo, %d synth sounds, %d music styles", out.c_str(), (int)snd::synthNames().size(), (int)snd::musicStyleNames().size());
  return true;
}

void update(double dt) {
  if (!A) return;
  A->now += dt;
  Engine& en = engine();
  // the listener: an override (AudioListener), else player 1's camera in play / game, else the editor camera
  const dvec3 lastPos = A->lpos;
  if (A->lOverride) { A->lpos = A->lOvPos; A->lrot = A->lOvRot; A->lOverride = false; }
  else if ((en.playing() || en.mode == Mode::Game) && !en.players.empty() && (en.players[0].entity || en.mode == Mode::Game)) {
    A->lpos = en.players[0].cam.pos;
    A->lrot = en.players[0].cam.rot;
  } else { A->lpos = en.editorCam.pos; A->lrot = en.editorCam.rot; }
  if (dt > 0) {
    dvec3 v = (A->lpos - lastPos) / dt;
    if (glm::length(v) > 2000) v = A->lvel;   // a teleport, not a speed
    A->lvel += (v - A->lvel) * std::min(1.0, dt * 6);
  }
  // voices the mixer finished: let go of their sounds
  int h;
  while (A->mx->done.pop(h)) {
    auto it = A->live.find(h);
    if (it == A->live.end()) continue;
    if (!it->second.holdKey.empty()) {
      auto ht = A->holds.find(it->second.holdKey);
      if (ht != A->holds.end() && ht->second == h) A->holds.erase(ht);
    }
    if (h == A->musicFile) A->musicFile = 0;
    A->live.erase(it);
  }
  fxCollectTrash();
  pollLoads();
  // held sounds not asked for this frame fade out
  for (auto it = A->holds.begin(); it != A->holds.end();) {
    auto lt = A->live.find(it->second);
    if (lt == A->live.end()) { it = A->holds.erase(it); continue; }
    if (A->now - lt->second.asked > 0.15) { stop(it->second, 0.2f); lt->second.holdKey.clear(); it = A->holds.erase(it); }
    else ++it;
  }
  // file stems: their volumes follow the intensity
  for (size_t i = 0; i < A->stems.size(); i++) {
    auto it = A->live.find(A->stems[i]);
    if (it == A->live.end()) continue;
    const float from = A->stemFrom[i];
    it->second.p.volume = from <= 0 ? 1.f : std::clamp((A->intensity - from) / 0.15f + 0.5f, 0.f, 1.f);
  }
  envUpdate(dt);
  std::vector<int> drop;
  for (auto& [hd, l] : A->live) {
    if (!l.sent) {   // waiting for its sound to be made
      auto it = A->cache.find(l.key);
      if (it != A->cache.end()) {
        it->second.lastUse = A->now;
        l.buf = it->second.buf;
        if (!l.p.loop && A->now - l.asked > 1.0) drop.push_back(hd);   // far too late for a one-shot
        else sendPlay(l);
      } else if (A->failed.count(l.key) || A->now - l.asked > 10) drop.push_back(hd);
      continue;
    }
    if (l.stopped) continue;
    Cmd c;
    c.t = Cmd::Set;
    c.handle = hd;
    place(l, dt, c);
    auto diff = [](float a, float b) { return std::abs(a - b) > 0.002f + 0.01f * std::abs(b); };
    if (diff(c.gL, l.lastL) || diff(c.gR, l.lastR) || diff(c.rate, l.lastRate) || diff(c.lp, l.lastLp) || diff(c.send, l.lastSend)) {
      l.lastL = c.gL; l.lastR = c.gR; l.lastRate = c.rate; l.lastLp = c.lp; l.lastSend = c.send;
      A->send(c);
    }
  }
  for (int d : drop) A->live.erase(d);
  A->director->update(dt);
  gameAudioUpdate(dt);
  bedCombine();
  // no device at all: pull the mix ourselves so the clocks (music, fades) run on
  if (A->mode == DevMode::Offline) {
    A->pumpAcc = std::min(A->pumpAcc + dt * SR, (double)SR / 4);
    int n = (int)A->pumpAcc;
    if (n > 0) {
      A->pumpBuf.resize((size_t)n * 2);
      A->mx->mix(A->pumpBuf.data(), n);
      A->pumpAcc -= n;
    }
  }
  // a capture finished: write it (the buffer is let go once the mixer has surely stopped writing)
  if (A->capturing && A->mx->capPos.load() >= A->mx->capLen.load() && A->capRetire == 0) {
    A->mx->cap.store(nullptr, std::memory_order_release);
    A->capRetire = A->mx->callbacks.load() + 2;
    std::vector<float> s(A->capBuf.begin(), A->capBuf.begin() + A->mx->capLen.load() * 2);
    bool ok = writeWav(A->capPath, s, 2, SR);
    float pk = 0;
    double e = 0;
    for (float x : s) { pk = std::max(pk, std::abs(x)); e += (double)x * x; }
    KLOG("audio: captured %.1f s to %s (%s, peak %.3f, rms %.4f)", s.size() / 2.0 / SR, A->capPath.c_str(), ok ? "written" : "FAILED", pk,
         s.empty() ? 0.0 : std::sqrt(e / s.size()));
  }
  if (A->capRetire && (A->mx->callbacks.load() >= A->capRetire || A->mode == DevMode::Offline)) {
    A->capBuf.clear();
    A->capBuf.shrink_to_fit();
    A->capRetire = 0;
    A->capturing = false;
  }
  if (A->settingsDirty && A->now - A->settingsAt > 1.0) { saveSettings(); A->settingsDirty = false; }
  if (A->now - A->reloadCheck > 1.0) {   // the tables edited: hot reload
    A->reloadCheck = A->now;
    i64 s = snd::synthTablesMTime(), m = snd::musicTablesMTime();
    if (s != A->sfxMTime) {
      A->sfxMTime = s;
      snd::synthLoad();
      for (auto it = A->cache.begin(); it != A->cache.end();) {
        if (it->first.rfind("synth:", 0) != 0) { ++it; continue; }
        A->cacheBytes -= it->second.buf->d.size() * sizeof(float);
        it = A->cache.erase(it);
      }
      A->failed.clear();
      KLOG("audio: synth sounds reloaded");
    }
    if (m != A->musicMTime) { A->musicMTime = m; snd::musicReloadTables(); KLOG("audio: music styles reloaded"); }
    evictCache();
  }
  for (int b = 0; b < NB; b++) A->mx->peak[b].store(A->mx->peak[b].load() * std::pow(0.02f, (float)dt));   // meters fall back
}

void shutdown() {
  if (!A) return;
  if (A->devOk) ma_device_uninit(&A->dev);
  if (A->ctxOk) ma_context_uninit(&A->ctx);
  {
    std::lock_guard<std::mutex> g(A->smx);
    A->squit = true;
  }
  A->scv.notify_all();
  if (A->streamer.joinable()) A->streamer.join();
  if (A->settingsDirty) saveSettings();
  fxCollectTrash();
  A->live.clear();   // (the device is closed: nothing reads the buffers now)
  KLOG("audio: stopped");
  delete A;
  A = nullptr;
}

}  // namespace audio
}  // namespace kosmos
