// life_gait.cpp: animation clips for procedural creatures, baked from a gait generator (life.h, life_internal.h).
// No hand-made clips: every clip is a function of the rig and the gait (phase -> pose), sampled into keys.
//  - Legs: each foot has a phase offset in the cycle (lateral-sequence walk, trot or bound for four legs, a wave or
//    tripods for six, alternating for two); it stands for the duty share of the cycle, sliding back under the body
//    one stride, then swings forward on an arc. Two-bone IK in the generator puts the leg on that foot with the knee
//    in its rest bend plane. A walk or run cycle lasts stride / duty seconds, which makes its natural speed exactly
//    1 m/s: the anim graph plays it at `pace` (speed / scale), so feet do not slide at any speed.
//  - Bodies: pelvis bob and roll per footfall, spine flex in a bound, the head steadied against the bob, tails swaying
//    in a travelling wave; serpents and swimmers undulate (a wave running from head to tail), flyers flap with the
//    outer wing lagging, or glide.
//  - Actions: idle (breathing, looking round), eat (head down, chewing), attack (wind-up, lunge with the jaw open),
//    hurt (a flinch), die (rolling onto its side).
// FootIK (anim.h) then fits the planted feet to the real ground, and the Creature pose layer (life_anim.cpp) adds
// lean, look and tail springs on top.
#include "life_internal.h"

namespace kosmos {
namespace lifeimpl {

namespace {

struct PoseK {
  std::vector<quat> r;
  std::vector<vec3> t;
};
struct Fk {
  std::vector<vec3> gp;
  std::vector<quat> gr;
};

quat rx(float a) { return glm::angleAxis(a, vec3(1, 0, 0)); }
quat ry(float a) { return glm::angleAxis(a, vec3(0, 1, 0)); }
quat rz(float a) { return glm::angleAxis(a, vec3(0, 0, 1)); }
float sn(float ph) { return std::sin(float(TAU) * ph); }
float fract(float x) { return x - std::floor(x); }

void restPoseK(const Rig& R, PoseK& p) {
  size_t n = R.bones.size();
  p.r.assign(n, quat(1, 0, 0, 0));
  p.t.resize(n);
  for (size_t i = 0; i < n; i++) p.t[i] = R.bones[i].pos - (R.bones[i].parent >= 0 ? R.bones[R.bones[i].parent].pos : vec3(0));
}
void runFk(const Rig& R, const PoseK& p, Fk& f) {
  size_t n = R.bones.size();
  f.gp.resize(n), f.gr.resize(n);
  for (size_t i = 0; i < n; i++) {   // bones were added after their parents
    int par = R.bones[i].parent;
    if (par < 0) f.gr[i] = p.r[i], f.gp[i] = p.t[i];
    else f.gr[i] = f.gr[par] * p.r[i], f.gp[i] = f.gp[par] + f.gr[par] * p.t[i];
  }
}
// the rotation taking frame (a0, b0) to (a1, b1): a's exactly, b's as near as the a's allow
quat alignFrames(vec3 a0, vec3 b0, vec3 a1, vec3 b1) {
  auto frame = [](vec3 a, vec3 b) {
    vec3 x = glm::normalize(a);
    vec3 y = b - x * glm::dot(b, x);
    if (glm::length2(y) < 1e-10f) y = glm::cross(x, std::abs(x.y) < 0.9f ? vec3(0, 1, 0) : vec3(1, 0, 0));
    y = glm::normalize(y);
    return mat3(x, y, glm::cross(x, y));
  };
  mat3 m0 = frame(a0, b0), m1 = frame(a1, b1);
  return glm::normalize(glm::quat_cast(m1 * glm::transpose(m0)));
}

// put a leg's ankle on F (model space) with the foot turned to footG; the rest of the pose must be final
void legIK(const Rig& R, PoseK& p, Fk& f, const Leg& L, vec3 F, quat footG) {
  int par = R.bones[L.upper].parent;
  quat PR = par >= 0 ? f.gr[par] : quat(1, 0, 0, 0);
  vec3 H = par >= 0 ? f.gp[par] + PR * p.t[L.upper] : p.t[L.upper];
  vec3 hip0 = R.bones[L.upper].pos, knee0 = R.bones[L.lower].pos, ank0 = R.bones[L.foot].pos;
  vec3 d1 = knee0 - hip0, d2 = ank0 - knee0;
  float l1 = glm::length(d1), l2 = glm::length(d2);
  vec3 n0 = glm::cross(d1, d2);
  if (glm::length2(n0) < 1e-10f) n0 = vec3(1, 0, 0);
  n0 = glm::normalize(n0);
  // knee direction: its rest offset from the hip-ankle line, carried by the body
  vec3 line0 = glm::normalize(ank0 - hip0);
  vec3 kOff = d1 - line0 * glm::dot(d1, line0);
  if (glm::length2(kOff) < 1e-10f) kOff = vec3(0, 0, -1);
  vec3 pole = PR * glm::normalize(kOff);
  vec3 HF = F - H;
  float d = glm::length(HF);
  float dMin = std::abs(l1 - l2) + 1e-3f, dMax = (l1 + l2) * 0.999f;
  if (d < 1e-5f) HF = PR * line0, d = dMin;
  vec3 dir = glm::normalize(HF);
  d = std::clamp(d, dMin, dMax);
  F = H + dir * d;
  float a = (l1 * l1 - l2 * l2 + d * d) / (2 * d), h = std::sqrt(std::max(0.0f, l1 * l1 - a * a));
  vec3 pp = pole - dir * glm::dot(pole, dir);
  if (glm::length2(pp) < 1e-10f) pp = glm::cross(dir, PR * n0);
  pp = glm::normalize(pp);
  vec3 K = H + dir * a + pp * h;
  vec3 n1 = glm::cross(K - H, F - K);
  n1 = glm::length2(n1) > 1e-12f ? glm::normalize(n1) : PR * n0;
  quat Gu = alignFrames(d1, n0, K - H, n1), Gl = alignFrames(d2, n0, F - K, n1);
  p.r[L.upper] = glm::normalize(glm::inverse(PR) * Gu);
  p.r[L.lower] = glm::normalize(glm::inverse(Gu) * Gl);
  p.r[L.foot] = glm::normalize(glm::inverse(Gl) * footG);
}

enum ClipKind { C_IDLE, C_WALK, C_RUN, C_FLY, C_GLIDE, C_SWIM, C_ATTACK, C_EAT, C_HURT, C_DIE };

struct Ctx {
  const CreatureBuild& B;
  const Rig& R;
  const Gait& G;
  float size;   // the creature's height (amplitudes)
};

void tailSway(const Ctx& c, PoseK& p, float ph, float amp, float k = 0.7f, float freq = 1) {
  for (size_t i = 0; i < c.R.tail.size(); i++) {
    float f = float(i + 1) / c.R.tail.size();
    p.r[c.R.tail[i]] = ry(amp * f * sn(ph * freq - i * k / float(TAU))) * rx(amp * 0.25f * sn(2 * ph * freq - i * 0.15f)) * p.r[c.R.tail[i]];
  }
}
void wingsFolded(const Ctx& c, PoseK& p) {
  for (int s = 0; s < 2; s++) {
    if (c.R.wing[s][0] < 0) continue;
    float side = s ? 1.0f : -1.0f;
    p.r[c.R.wing[s][0]] = ry(-side * 1.45f) * rz(-side * 0.35f);
    p.r[c.R.wing[s][1]] = ry(side * 2.5f);
    p.r[c.R.wing[s][2]] = ry(-side * 2.3f);
  }
}
void legsTucked(const Ctx& c, PoseK& p) {
  for (auto& L : c.R.legs) {
    if (L.arm) continue;
    p.r[L.upper] = rx(-1.0f);
    p.r[L.lower] = rx(1.6f);
    p.r[L.foot] = rx(-0.8f);
  }
}
// feet on their rest spots (standing), or walking a cycle
void plantFeet(const Ctx& c, PoseK& p, Fk& f, float ph, int mode /*0 stand, 1 walk, 2 run*/) {
  runFk(c.R, p, f);
  float S = mode == 2 ? c.G.strideRun : c.G.strideWalk, duty = mode == 2 ? c.G.dutyRun : c.G.dutyWalk, lift = mode == 2 ? c.G.liftRun : c.G.liftWalk;
  for (auto& L : c.R.legs) {
    if (L.arm) continue;
    vec3 F = c.R.bones[L.foot].pos;
    quat fg(1, 0, 0, 0);
    if (mode) {
      float q = fract(ph + (mode == 2 ? L.phaseRun : L.phaseWalk));
      if (q < duty) F.z += -S * 0.5f + S * (q / duty);   // standing: the ground slides back under the body
      else {
        float s = (q - duty) / (1 - duty), e = s * s * (3 - 2 * s);
        F.z += S * 0.5f - S * e;
        F.y += lift * std::sin(float(PI) * s);
        fg = rx(0.5f * std::sin(float(PI) * s) * (s < 0.5f ? -1.0f : 0.6f));   // toe off, then reach
      }
    }
    legIK(c.R, p, f, L, F, fg);
  }
}
void armsSwing(const Ctx& c, PoseK& p, float ph, float amp) {
  for (auto& L : c.R.legs) {
    if (!L.arm) continue;
    float s = sn(ph + L.phaseWalk);
    p.r[L.upper] = rx(amp * s) * rz(L.side * 0.12f);
    p.r[L.lower] = rx(-0.35f - amp * 0.4f * std::max(0.0f, s));
  }
}

void undulate(const Ctx& c, PoseK& p, float ph, float amp, float waves) {
  // the forward chain from the pelvis to the head, then the tail: one wave travelling backward along the body
  std::vector<int> body;
  for (int b : c.R.spine)
    if (b != c.R.pelvis) body.push_back(b);
  int nf = (int)body.size(), nt = (int)c.R.tail.size(), n = nf + nt + 1;
  auto wave = [&](int idx) { return sn(ph - waves * float(idx) / n); };   // idx 0 = head end
  float headYaw = 0;
  for (int i = 0; i < nf; i++) {   // forward chain: index from the head
    int idx = nf - i;
    float a = amp * 0.5f * wave(idx) * (0.5f + 0.5f * float(i) / std::max(1, nf));
    p.r[body[i]] = ry(a) * p.r[body[i]];
    headYaw += a;
  }
  if (c.R.head >= 0) p.r[c.R.head] = ry(-headYaw * 0.8f) * p.r[c.R.head];   // the head keeps its heading
  p.r[c.R.pelvis] = ry(amp * 0.5f * wave(nf)) * p.r[c.R.pelvis];
  for (int i = 0; i < nt; i++) {
    float grow = 0.6f + 1.2f * float(i + 1) / nt;
    p.r[c.R.tail[i]] = ry(amp * 0.5f * grow * (wave(nf + 1 + i) - wave(nf + i))) * p.r[c.R.tail[i]];
  }
}

void pose(const Ctx& c, ClipKind k, float ph, PoseK& p) {
  const Rig& R = c.R;
  restPoseK(R, p);
  Fk f;
  BodyPlan plan = c.B.sp.plan;
  float H = c.size;
  bool legged = plan == BodyPlan::Quadruped || plan == BodyPlan::Hexapod || plan == BodyPlan::Biped || plan == BodyPlan::Flyer;
  auto neckPitch = [&](float a) {
    for (size_t i = 0; i < R.neck.size(); i++) p.r[R.neck[i]] = rx(a / R.neck.size()) * p.r[R.neck[i]];
  };
  auto jawOpen = [&](float a) {
    if (R.jaw >= 0) p.r[R.jaw] = rx(a) * p.r[R.jaw];
  };
  if (plan == BodyPlan::Flyer && (k == C_FLY || k == C_GLIDE)) {
    legsTucked(c, p);
    for (int s = 0; s < 2; s++) {
      float side = s ? 1.0f : -1.0f;
      if (k == C_FLY) {
        float a = 0.85f * sn(ph) + 0.15f;
        p.r[R.wing[s][0]] = rz(side * a) * ry(side * 0.15f * sn(ph + 0.25f));
        p.r[R.wing[s][1]] = rz(side * 0.45f * sn(ph - 0.1f)) * ry(-side * 0.25f * std::max(0.0f, -sn(ph)));
        p.r[R.wing[s][2]] = rz(side * 0.35f * sn(ph - 0.2f));
      } else {
        float a = 0.06f * sn(ph);
        p.r[R.wing[s][0]] = rz(side * (0.08f + a));
        p.r[R.wing[s][1]] = rz(side * 0.04f);
        p.r[R.wing[s][2]] = rz(-side * 0.05f);
      }
    }
    p.t[R.pelvis].y += (k == C_FLY ? -0.06f * H * sn(ph) : 0.0f);
    p.r[R.pelvis] = rx(0.12f) * p.r[R.pelvis];   // nose a little down in flight
    neckPitch(-0.1f);
    tailSway(c, p, ph, 0.08f);
    return;
  }
  if (plan == BodyPlan::Swimmer || (plan == BodyPlan::Serpent && (k == C_WALK || k == C_RUN || k == C_SWIM || k == C_IDLE))) {
    float amp = k == C_RUN ? 0.55f : k == C_IDLE ? 0.12f : 0.35f;
    float waves = plan == BodyPlan::Serpent ? 1.6f : 0.8f;
    if (k == C_ATTACK || k == C_EAT || k == C_HURT || k == C_DIE) amp = 0.1f;
    undulate(c, p, ph, amp, waves);
    for (int s = 0; s < 2; s++)
      if (R.fin[s] >= 0) p.r[R.fin[s]] = rz((s ? 1.0f : -1.0f) * 0.3f * sn(ph * (k == C_IDLE ? 1 : 2) + s * 0.5f)) * ry(0.2f * sn(ph));
    if (plan == BodyPlan::Serpent && R.head >= 0) p.r[R.head] = rx(-0.1f) * p.r[R.head];
    if (k == C_IDLE) jawOpen(0.05f * std::max(0.0f, sn(ph * 2)));
  }
  switch (k) {
    case C_IDLE: {
      if (plan == BodyPlan::Swimmer || plan == BodyPlan::Serpent) break;
      float br = sn(ph * 2);   // two breaths per cycle
      for (int b : R.spine) p.r[b] = rx(0.015f * br) * p.r[b];
      if (!R.neck.empty()) {
        float look = sn(ph) * 0.45f * glm::smoothstep(0.1f, 0.3f, std::abs(sn(ph)));
        p.r[R.neck[0]] = ry(look * 0.6f) * rx(0.05f * sn(ph * 2 + 0.3f)) * p.r[R.neck[0]];
        if (R.head >= 0) p.r[R.head] = ry(look * 0.4f) * p.r[R.head];
      }
      tailSway(c, p, ph, 0.18f, 0.9f, 2);
      if (plan == BodyPlan::Flyer) wingsFolded(c, p);
      armsSwing(c, p, ph, 0.04f);
      p.t[R.pelvis].y += -0.008f * H * (0.5f - 0.5f * sn(ph * 2));
      if (legged) plantFeet(c, p, f, ph, 0);
      break;
    }
    case C_WALK:
    case C_RUN: {
      if (!legged) break;
      bool run = k == C_RUN;
      float bobAmp = c.G.bob * (run ? 2.0f : 1.0f);
      int dips = (plan == BodyPlan::Quadruped && run && c.G.gallop) ? 1 : 2;
      p.t[R.pelvis].y += -bobAmp * (0.5f - 0.5f * std::cos(float(TAU) * dips * ph));
      p.r[R.pelvis] = rz(0.03f * sn(ph)) * ry(0.04f * sn(ph)) * p.r[R.pelvis];
      if (plan == BodyPlan::Quadruped && run && c.G.gallop) {   // a bound: the back flexes and stretches
        for (int b : R.spine)
          if (b != R.pelvis) p.r[b] = rx(0.12f * sn(ph + 0.1f)) * p.r[b];
      }
      if (plan == BodyPlan::Biped) {
        if (R.chest >= 0) p.r[R.chest] = ry(-0.1f * sn(ph)) * p.r[R.chest];
        armsSwing(c, p, ph, run ? 0.7f : 0.35f);
      }
      neckPitch(0.06f * std::cos(float(TAU) * dips * ph));   // the head steadied against the bob
      tailSway(c, p, ph, run ? 0.2f : 0.28f, 0.8f);
      if (plan == BodyPlan::Flyer) wingsFolded(c, p);
      plantFeet(c, p, f, ph, run ? 2 : 1);
      break;
    }
    case C_SWIM: break;   // undulation above
    case C_EAT: {
      if (plan == BodyPlan::Swimmer || plan == BodyPlan::Serpent) {
        jawOpen(0.25f * (0.5f + 0.5f * sn(ph * 3)));
        break;
      }
      float down = plan == BodyPlan::Hexapod ? 0.25f : plan == BodyPlan::Flyer ? 1.0f : 1.25f;
      float bob = plan == BodyPlan::Flyer ? 0.25f * std::max(0.0f, sn(ph * 3)) : 0.06f * sn(ph * 3);
      neckPitch(-(down + bob));
      if (R.head >= 0) p.r[R.head] = rx(-0.35f) * p.r[R.head];
      jawOpen(0.18f * (0.5f + 0.5f * sn(ph * 4)));
      if (plan == BodyPlan::Quadruped && R.chest >= 0) p.r[R.pelvis] = rx(-0.06f) * p.r[R.pelvis];
      tailSway(c, p, ph, 0.15f);
      if (plan == BodyPlan::Flyer) wingsFolded(c, p);
      armsSwing(c, p, ph, 0.05f);
      if (legged) plantFeet(c, p, f, ph, 0);
      break;
    }
    case C_ATTACK: {
      float w = glm::smoothstep(0.0f, 0.35f, ph) * (1 - glm::smoothstep(0.35f, 0.5f, ph));   // wind-up
      float l = glm::smoothstep(0.35f, 0.5f, ph) * (1 - glm::smoothstep(0.6f, 1.0f, ph));   // lunge
      neckPitch(0.4f * w - 0.5f * l);
      jawOpen(0.15f * w + 0.6f * l);
      p.t[R.pelvis].z += (0.1f * w - 0.25f * l) * H;
      p.t[R.pelvis].y += -0.06f * w * H;
      if (plan == BodyPlan::Biped)
        for (auto& L : R.legs)
          if (L.arm) p.r[L.upper] = rx(-1.4f * l + 0.3f * w) * p.r[L.upper];
      if (plan == BodyPlan::Flyer)
        for (int s = 0; s < 2; s++)
          if (R.wing[s][0] >= 0) p.r[R.wing[s][0]] = rz((s ? 1.0f : -1.0f) * (0.9f * w + 0.3f * l));
      tailSway(c, p, ph, 0.3f);
      if (legged) plantFeet(c, p, f, ph, 0);
      break;
    }
    case C_HURT: {
      float a = std::sin(float(PI) * ph) * (1 - ph);
      if (R.chest >= 0) p.r[R.chest] = rz(0.25f * a) * rx(0.15f * a) * p.r[R.chest];
      neckPitch(0.4f * a);
      p.t[R.pelvis].y += -0.08f * a * H;
      tailSway(c, p, ph, 0.4f * a);
      if (plan == BodyPlan::Flyer) wingsFolded(c, p);
      if (legged) plantFeet(c, p, f, ph, 0);
      break;
    }
    case C_DIE: {
      float s = glm::smoothstep(0.0f, 0.75f, ph);
      float side = (c.B.sp.seed & 1) ? 1.0f : -1.0f;
      float w = std::max(0.05f, R.chainRad.empty() ? 0.1f : R.chainRad[R.chainRad.size() / 2].x);
      p.r[R.root] = rz(side * 1.45f * s);
      p.t[R.root] = vec3(-side * (c.B.sp.hipHeight * 0.9f) * s, w * 0.9f * s, 0);
      neckPitch(-0.3f * s);
      jawOpen(0.2f * s);
      for (auto& L : R.legs) p.r[L.upper] = rx(0.2f * s * L.side) * p.r[L.upper];
      if (plan == BodyPlan::Flyer)
        for (int sd = 0; sd < 2; sd++)
          if (R.wing[sd][0] >= 0) p.r[R.wing[sd][0]] = rz((sd ? 1.0f : -1.0f) * -0.4f * s);
      break;
    }
    default: break;
  }
}

void bake(const Ctx& c, ClipKind k, const char* name, float duration, int keys, bool loop, std::vector<AnimClip>& out) {
  AnimClip clip;
  clip.name = name;
  clip.duration = duration;
  size_t n = c.R.bones.size();
  std::vector<std::vector<quat>> rot(n);
  std::vector<std::vector<vec3>> tr(n);
  PoseK p;
  for (int i = 0; i <= keys; i++) {
    float ph = loop && i == keys ? 0.0f : float(i) / keys;   // a loop ends where it starts
    if (!loop && i == keys) ph = 1.0f;
    pose(c, k, ph, p);
    for (size_t b = 0; b < n; b++) {
      quat q = glm::normalize(p.r[b]);
      if (!rot[b].empty() && glm::dot(rot[b].back(), q) < 0) q = -q;
      rot[b].push_back(q);
      tr[b].push_back(p.t[b]);
    }
  }
  std::vector<float> times;
  for (int i = 0; i <= keys; i++) times.push_back(duration * float(i) / keys);
  PoseK rest;
  restPoseK(c.R, rest);
  for (size_t b = 0; b < n; b++) {
    bool moves = false, slides = false;
    for (auto& q : rot[b]) moves |= std::abs(q.w) < 0.99999f;
    for (auto& t : tr[b]) slides |= glm::distance(t, rest.t[b]) > 1e-5f;
    if (moves) {
      AnimChannel ch;
      ch.node = (int)b, ch.path = AnimPath::Rotation, ch.times = times;
      for (auto& q : rot[b]) ch.values.push_back(vec4(q.x, q.y, q.z, q.w));
      clip.channels.push_back(std::move(ch));
    }
    if (slides) {
      AnimChannel ch;
      ch.node = (int)b, ch.path = AnimPath::Translation, ch.times = times;
      for (auto& t : tr[b]) ch.values.push_back(vec4(t, 0));
      clip.channels.push_back(std::move(ch));
    }
  }
  out.push_back(std::move(clip));
}

}  // namespace

void bakeClips(const CreatureBuild& B, std::vector<AnimClip>& out) {
  Ctx c{B, B.rig, B.gait, std::max(0.1f, B.sp.height)};
  const Gait& G = B.gait;
  BodyPlan plan = B.sp.plan;
  // locomotion cycles last stride / duty seconds: 1 m/s at playback speed 1 (the graph plays them at `pace`)
  float tWalk = std::max(0.2f, G.strideWalk / std::max(0.2f, G.dutyWalk)), tRun = std::max(0.15f, G.strideRun / std::max(0.2f, G.dutyRun));
  bake(c, C_IDLE, "Idle", 4.0f, 32, true, out);
  bake(c, C_WALK, "Walk", tWalk, 24, true, out);
  bake(c, C_RUN, "Run", tRun, 24, true, out);
  if (plan == BodyPlan::Flyer) {
    bake(c, C_FLY, "Fly", 1.0f / G.flapHz, 16, true, out);
    bake(c, C_GLIDE, "Glide", 3.0f, 16, true, out);
  }
  if (plan == BodyPlan::Swimmer || plan == BodyPlan::Serpent) bake(c, C_SWIM, "Swim", std::max(0.3f, G.strideWalk), 24, true, out);
  bake(c, C_EAT, "Eat", 2.0f, 24, true, out);
  bake(c, C_ATTACK, "Attack", 0.8f, 20, false, out);
  bake(c, C_HURT, "Hurt", 0.4f, 10, false, out);
  bake(c, C_DIE, "Die", 1.2f, 16, false, out);
}

}  // namespace lifeimpl
}  // namespace kosmos
