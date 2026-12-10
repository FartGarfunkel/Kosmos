// life_creature.cpp: procedural creatures (life.h): a species from a seed and a body plan, its skeleton, a skinned
// body lofted along the skeleton (one tube along the spine from the tail tip to the snout, tubes down every limb,
// membranes for wings and fins, eyes, horns, ears, antennae), a patterned skin picture, and the model provider that
// serves "life:creature/<seed>/<plan>" to the asset cache (clips come from life_gait.cpp).
// The body plan sets the layout (biped, quadruped, hexapod, serpent, flyer, swimmer); the seed sets proportions,
// size, colours, pattern, behaviour and where it likes to live. Nothing here depends on the world it lives on, so
// a species looks the same everywhere it is seen.
#include <mutex>

#include "app.h"
#include "life_internal.h"

namespace kosmos {

using namespace lifeimpl;

static const char* kPlans[] = {"biped", "quadruped", "hexapod", "serpent", "flyer", "swimmer"};
static const char* kTemper[] = {"passive", "skittish", "territorial", "predator", "herd"};
const char* bodyPlanName(BodyPlan p) { return (int)p < (int)BodyPlan::Count ? kPlans[(int)p] : "?"; }
const char* temperamentName(Temperament t) { return (int)t < (int)Temperament::Count ? kTemper[(int)t] : "?"; }

std::string lifeCreaturePath(u64 seed, BodyPlan plan) { return "life:creature/" + std::to_string(seed) + "/" + bodyPlanName(plan); }
bool lifeCreatureParsePath(const std::string& path, u64& seed, BodyPlan& plan) {
  const std::string pre = "life:creature/";
  if (path.compare(0, pre.size(), pre) != 0) return false;
  std::string rest = path.substr(pre.size());
  size_t sl = rest.find('/');
  std::string s = rest.substr(0, sl);
  if (s.empty() || !std::all_of(s.begin(), s.end(), ::isdigit)) return false;
  seed = std::stoull(s);
  plan = lifeCreaturePlanOf(seed);
  if (sl != std::string::npos) {
    std::string p = rest.substr(sl + 1);
    for (int i = 0; i < (int)BodyPlan::Count; i++)
      if (p == kPlans[i]) plan = (BodyPlan)i;
  }
  return true;
}
BodyPlan lifeCreaturePlanOf(u64 seed) {
  static const float w[] = {0.14f, 0.32f, 0.14f, 0.1f, 0.16f, 0.14f};
  float x = (float)Rng(hashCombine(seed, 0x91A4ull)).uniform();
  for (int i = 0; i < 6; i++) {
    if (x < w[i]) return (BodyPlan)i;
    x -= w[i];
  }
  return BodyPlan::Quadruped;
}

namespace lifeimpl {

static vec3 hsv(float h, float s, float v) {
  h = h - std::floor(h);
  vec3 k = glm::clamp(glm::abs(glm::fract(vec3(h) + vec3(1.0f, 2.0f / 3.0f, 1.0f / 3.0f)) * 6.0f - vec3(3.0f)) - vec3(1.0f), vec3(0.0f), vec3(1.0f));
  return v * glm::mix(vec3(1.0f), k, s);
}

static std::string creatureName(u64 seed) {
  static const char* a[] = {"Gr", "Kr", "Vel", "Mor", "Th", "Sk", "Br", "Qu", "Zh", "Pel", "Dr", "Fen", "Hy", "Lor", "Nax", "Ost"};
  static const char* b[] = {"ab", "ix", "or", "ul", "ae", "yn", "ek", "aro", "ith", "um", "ess", "ok"};
  static const char* c[] = {"don", "ra", "x", "pod", "mur", "lisk", "tor", "pha", "nyx", "goth", "ling", "ope"};
  Rng r(seed);
  return std::string(a[r.next() % 16]) + b[r.next() % 12] + c[r.next() % 12];
}

// ---- body plans: bones in rest pose (model space, facing -Z) ---------------------------------------------------------
static void addLeg(Rig& R, const std::string& pre, int parent, vec3 hip, vec3 knee, vec3 ankle, vec3 toe, float side, bool arm = false) {
  Leg L;
  L.upper = R.add(pre + "_upper", parent, hip, R_UPPER);
  L.lower = R.add(pre + "_lower", L.upper, knee, R_LOWER);
  L.foot = R.add(pre + (arm ? "_hand" : "_foot"), L.lower, ankle, R_FOOT);
  L.toe = toe;
  L.side = side;
  L.arm = arm;
  R.legs.push_back(L);
}
static void addTail(Rig& R, int parent, vec3 base, vec3 dir, float len, int n, float curl, float r0, float r1, std::vector<vec2>& rads) {
  vec3 p = base, d = glm::normalize(dir);
  int prev = parent;
  for (int k = 0; k < n; k++) {
    int b = R.add("tail" + std::to_string(k), prev, p, R_TAIL);
    R.tail.push_back(b);
    float f = float(k) / n;
    rads.push_back(vec2(glm::mix(r0, r1, f)));
    p += d * (len / n);
    d = glm::normalize(d + vec3(0, curl, 0));
    prev = b;
  }
  R.tailTip = p;
  R.tailTipRad = vec2(r1 * 0.5f);
}

static void rollQuadruped(CreatureBuild& B, Rng& r) {
  Rig& R = B.rig;
  float sizeRoll = (float)r.uniform();
  float H = sizeRoll < 0.35f ? (float)r.range(0.25, 0.5) : sizeRoll < 0.82f ? (float)r.range(0.5, 1.1) : (float)r.range(1.1, 2.1);
  float bodyLen = H * (float)r.range(0.9, 1.7), bw = H * (float)r.range(0.16, 0.28), bh = bw * (float)r.range(0.95, 1.35);
  float shoulderY = H * (float)r.range(0.95, 1.2), arch = (float)r.range(-0.1, 0.25);
  vec3 hip(0, H + bh * 0.15f, bodyLen * 0.5f), sh(0, shoulderY + bh * 0.1f, -bodyLen * 0.5f);
  R.root = R.add("root", -1, vec3(0), R_ROOT);
  R.pelvis = R.add("pelvis", R.root, hip, R_BODY);
  int s0 = R.add("spine0", R.pelvis, glm::mix(hip, sh, 0.35f) + vec3(0, bh * arch, 0), R_BODY);
  int s1 = R.add("spine1", s0, glm::mix(hip, sh, 0.7f) + vec3(0, bh * arch * 0.8f, 0), R_BODY);
  R.chest = R.add("chest", s1, sh, R_BODY);
  R.spine = {R.pelvis, s0, s1, R.chest};
  float neckLen = H * (float)r.range(0.25, 1.0), na = glm::radians((float)r.range(15, 70));
  vec3 n0 = sh + vec3(0, bh * 0.45f, -bw * 0.5f), nd(0, std::sin(na), -std::cos(na));
  int k0 = R.add("neck0", R.chest, n0, R_NECK);
  int k1 = R.add("neck1", k0, n0 + nd * neckLen * 0.5f, R_NECK);
  R.neck = {k0, k1};
  vec3 hp = n0 + nd * neckLen;
  R.head = R.add("head", k1, hp, R_HEAD);
  float headLen = H * (float)r.range(0.28, 0.5), headR = H * (float)r.range(0.1, 0.16);
  R.snout = hp + vec3(0, -headLen * (float)r.range(0.1, 0.4), -headLen);
  R.snoutRad = vec2(headR * 0.4f, headR * 0.35f);
  R.jaw = R.add("jaw", R.head, hp + vec3(0, -headR * 0.45f, -headLen * 0.15f), R_JAW);
  // the loft: tail tip .. tail0, pelvis .. chest, neck, head
  std::vector<vec2> tailRad;
  float droop = (float)r.range(-0.4, 0.9);
  addTail(R, R.pelvis, hip + vec3(0, bh * 0.2f, bw * 0.6f), vec3(0, -std::sin(droop), std::cos(droop)), H * (float)r.range(0.2, 1.4), r.irange(2, 6),
          (float)r.range(-0.15, 0.25), bw * 0.45f, bw * 0.12f, tailRad);
  for (int k = (int)R.tail.size() - 1; k >= 0; k--) R.chain.push_back(R.tail[k]), R.chainRad.push_back(tailRad[k] * vec2(1, 1.1f));
  float belly = (float)r.range(1.0, 1.25);
  R.chain.insert(R.chain.end(), {R.pelvis, s0, s1, R.chest, k0, k1, R.head});
  R.chainRad.insert(R.chainRad.end(), {vec2(bw, bh), vec2(bw * 1.05f * belly, bh * 1.12f * belly), vec2(bw * 1.04f * belly, bh * 1.1f * belly),
                                       vec2(bw * 1.02f, bh * 1.08f), vec2(bw * 0.55f, bh * 0.6f), vec2(headR * 0.75f), vec2(headR, headR * 1.05f)});
  // legs
  float ankleY = H * 0.06f;
  for (int front = 0; front < 2; front++)
    for (float side : {-1.0f, 1.0f}) {
      vec3 base = front ? sh + vec3(side * bw * 0.72f, -bh * 0.4f, 0) : hip + vec3(side * bw * 0.72f, -bh * 0.3f, 0);
      float legH = base.y - ankleY;
      vec3 knee = base + vec3(0, -legH * 0.5f, front ? legH * 0.1f : -legH * 0.16f);
      vec3 ankle(base.x, ankleY, base.z + (front ? -0.02f : 0.04f) * H);
      vec3 toe = ankle + vec3(0, -ankleY * 0.8f, -H * 0.12f);
      std::string nm = std::string("leg") + (front ? "F" : "H") + (side < 0 ? "L" : "R");
      addLeg(R, nm, front ? R.chest : R.pelvis, base, knee, ankle, toe, side);
    }
  // lateral-sequence walk; trot or bound when running
  B.gait.gallop = r.chance(0.35);
  for (auto& L : R.legs) {
    bool front = L.upper >= 0 && R.bones[L.upper].parent == R.chest;
    bool left = L.side < 0;
    L.phaseWalk = left ? (front ? 0.25f : 0.0f) : (front ? 0.75f : 0.5f);
    L.phaseRun = B.gait.gallop ? (front ? 0.0f : 0.5f) + (left ? 0.0f : 0.08f) : ((front == left) ? 0.0f : 0.5f);
  }
  float legLen = hip.y;
  B.gait.strideWalk = legLen * (float)r.range(0.7, 0.95), B.gait.strideRun = legLen * (float)r.range(1.6, 2.2);
  B.gait.liftWalk = legLen * 0.12f, B.gait.liftRun = legLen * 0.22f, B.gait.bob = legLen * 0.03f;
  if (r.chance(0.45)) R.ears = {R.add("ear_l", R.head, hp + vec3(-headR * 0.6f, headR * 0.75f, headR * 0.25f), R_EAR), R.add("ear_r", R.head, hp + vec3(headR * 0.6f, headR * 0.75f, headR * 0.25f), R_EAR)};
  R.horns = r.chance(0.35) ? 2 : 0;
  R.hornLen = headR * (float)r.range(0.8, 2.5);
  B.sp.hipHeight = hip.y;
  B.sp.height = std::max(hp.y + headR, sh.y + bh);
  B.sp.length = (R.tailTip.z - R.snout.z);
  B.sp.mass = 1000 * 3.1416f * bw * bh * bodyLen * 1.4f;
}

static void rollHexapod(CreatureBuild& B, Rng& r) {
  Rig& R = B.rig;
  float H = (float)r.range(0.15, 0.8);
  float thoraxLen = H * (float)r.range(0.7, 1.1), abdLen = H * (float)r.range(0.8, 2.2), bw = H * (float)r.range(0.25, 0.4), bh = bw * (float)r.range(0.7, 1.0);
  R.root = R.add("root", -1, vec3(0), R_ROOT);
  R.pelvis = R.add("pelvis", R.root, vec3(0, H, thoraxLen * 0.35f), R_BODY);
  R.chest = R.add("chest", R.pelvis, vec3(0, H + bh * 0.05f, -thoraxLen * 0.35f), R_BODY);
  R.spine = {R.pelvis, R.chest};
  float headR = bw * (float)r.range(0.6, 1.0);
  vec3 hp(0, H + bh * 0.15f, -thoraxLen * 0.5f - headR * 0.8f);
  R.head = R.add("head", R.chest, hp, R_HEAD);
  R.snout = hp + vec3(0, -headR * 0.2f, -headR * 1.2f);
  R.snoutRad = vec2(headR * 0.45f, headR * 0.35f);
  R.jaw = R.add("jaw", R.head, hp + vec3(0, -headR * 0.5f, -headR * 0.6f), R_JAW);
  std::vector<vec2> tailRad;
  float ab = bw * (float)r.range(1.1, 1.6);
  vec3 tb(0, H + bh * 0.2f, thoraxLen * 0.5f);
  vec3 td = glm::normalize(vec3(0, (float)r.range(-0.1, 0.35), 1));
  int n = r.irange(2, 3);
  int prev = R.pelvis;
  for (int k = 0; k < n; k++) {
    vec3 p = tb + td * (abdLen * k / n);
    int b = R.add("tail" + std::to_string(k), prev, p, R_TAIL);
    R.tail.push_back(b);
    float f = float(k) / n;
    tailRad.push_back(vec2(ab * std::sin(0.5f + f * 2.4f) + bw * 0.15f));
    prev = b;
  }
  R.tailTip = tb + td * abdLen;
  R.tailTipRad = vec2(bw * 0.12f);
  for (int k = (int)R.tail.size() - 1; k >= 0; k--) R.chain.push_back(R.tail[k]), R.chainRad.push_back(tailRad[k] * vec2(1, 0.85f));
  R.chain.insert(R.chain.end(), {R.pelvis, R.chest, R.head});
  R.chainRad.insert(R.chainRad.end(), {vec2(bw, bh), vec2(bw * 0.95f, bh), vec2(headR, headR * 0.9f)});
  // six legs, knees up, splayed
  float l1 = H * (float)r.range(0.9, 1.3), l2 = H * (float)r.range(1.2, 1.7), rise = glm::radians((float)r.range(25, 50));
  for (int i = 0; i < 3; i++)
    for (float side : {-1.0f, 1.0f}) {
      float z = glm::mix(-thoraxLen * 0.42f, thoraxLen * 0.42f, i * 0.5f);
      float spread = glm::radians(i == 0 ? -35.0f : i == 1 ? 0.0f : 35.0f);
      vec3 out(side * std::cos(spread), 0, std::sin(spread));
      vec3 base(side * bw * 0.8f, H, z);
      vec3 knee = base + out * (l1 * std::cos(rise)) + vec3(0, l1 * std::sin(rise), 0);
      float down = knee.y - H * 0.04f;
      float horiz = std::sqrt(std::max(0.0f, l2 * l2 - down * down));
      vec3 ankle = knee + out * horiz;
      ankle.y = H * 0.04f;
      vec3 toe = ankle + out * (H * 0.06f) - vec3(0, H * 0.035f, 0);
      std::string nm = std::string("leg") + std::to_string(i) + (side < 0 ? "L" : "R");
      addLeg(R, nm, i == 0 ? R.chest : R.pelvis, base, knee, ankle, toe, side);
      Leg& L = R.legs.back();
      static const float waveL[] = {0.667f, 0.333f, 0.0f}, waveR[] = {0.167f, 0.833f, 0.5f};
      L.phaseWalk = side < 0 ? waveL[i] : waveR[i];
      L.phaseRun = ((i % 2 == 0) == (side < 0)) ? 0.0f : 0.5f;   // tripods
    }
  for (float side : {-1.0f, 1.0f}) {   // antennae: two bones each
    vec3 a0 = hp + vec3(side * headR * 0.35f, headR * 0.6f, -headR * 0.5f);
    float al = headR * (float)r.range(1.5, 4.0);
    vec3 ad = glm::normalize(vec3(side * 0.35f, 0.6f, -1));
    int b0 = R.add(std::string("antenna_") + (side < 0 ? "l0" : "r0"), R.head, a0, R_ANTENNA);
    R.add(std::string("antenna_") + (side < 0 ? "l1" : "r1"), b0, a0 + ad * al * 0.5f, R_ANTENNA);
    R.antennae.push_back(b0);
  }
  B.gait.strideWalk = l1 * 0.5f, B.gait.strideRun = l1 * 0.9f, B.gait.dutyWalk = 0.7f, B.gait.dutyRun = 0.5f;
  B.gait.liftWalk = H * 0.25f, B.gait.liftRun = H * 0.35f, B.gait.bob = H * 0.02f;
  B.sp.hipHeight = H;
  B.sp.height = H + bh + headR * 0.3f;
  B.sp.length = R.tailTip.z - R.snout.z;
  B.sp.mass = 1100 * 3.1416f * bw * bh * (thoraxLen + abdLen) * 0.9f;
}

static void rollBiped(CreatureBuild& B, Rng& r) {
  Rig& R = B.rig;
  bool upright = r.chance(0.5);
  float H = r.chance(0.3) ? (float)r.range(0.3, 0.6) : (float)r.range(0.6, 1.4);
  float bw = H * (float)r.range(0.16, 0.26), bh = bw * (float)r.range(0.9, 1.3);
  R.root = R.add("root", -1, vec3(0), R_ROOT);
  vec3 hip(0, H, 0);
  R.pelvis = R.add("pelvis", R.root, hip, R_BODY);
  float headR = H * (float)r.range(0.12, 0.2), headLen = headR * (float)r.range(1.4, 2.6);
  vec3 hp, n0, sh;
  int s0, k0;
  std::vector<vec2> tailRad;
  if (upright) {
    float torso = H * (float)r.range(0.6, 1.0), neck = H * (float)r.range(0.1, 0.3);
    s0 = R.add("spine0", R.pelvis, hip + vec3(0, torso * 0.4f, -0.02f * H), R_BODY);
    sh = hip + vec3(0, torso * 0.8f, -0.04f * H);
    R.chest = R.add("chest", s0, sh, R_BODY);
    n0 = hip + vec3(0, torso, -0.04f * H);
    k0 = R.add("neck0", R.chest, n0, R_NECK);
    hp = n0 + vec3(0, neck + headR * 0.6f, -0.02f * H);
    R.head = R.add("head", k0, hp, R_HEAD);
    R.snout = hp + vec3(0, -headR * 0.2f, -headLen * 0.75f);
    if (r.chance(0.35)) addTail(R, R.pelvis, hip + vec3(0, -bh * 0.3f, bw * 0.6f), vec3(0, -0.6f, 1), H * (float)r.range(0.3, 0.8), 3, 0.08f, bw * 0.35f, bw * 0.1f, tailRad);
    else R.tailTip = hip + vec3(0, -bh * 0.7f, bw * 0.15f), R.tailTipRad = vec2(bw * 0.5f);
  } else {   // a horizontal body balanced by a long tail
    float bodyLen = H * (float)r.range(0.6, 1.1);
    s0 = R.add("spine0", R.pelvis, hip + vec3(0, H * 0.04f, -bodyLen * 0.4f), R_BODY);
    sh = hip + vec3(0, H * 0.08f, -bodyLen * 0.8f);
    R.chest = R.add("chest", s0, sh, R_BODY);
    float neck = H * (float)r.range(0.3, 0.8), na = glm::radians((float)r.range(30, 70));
    n0 = sh + vec3(0, bh * 0.4f, -bw * 0.4f);
    k0 = R.add("neck0", R.chest, n0, R_NECK);
    hp = n0 + vec3(0, std::sin(na), -std::cos(na)) * neck;
    R.head = R.add("head", k0, hp, R_HEAD);
    R.snout = hp + vec3(0, -headR * 0.3f, -headLen);
    addTail(R, R.pelvis, hip + vec3(0, bh * 0.1f, bw * 0.6f), vec3(0, -0.15f, 1), H * (float)r.range(0.9, 1.6), r.irange(3, 6), 0.03f, bw * 0.6f, bw * 0.08f, tailRad);
  }
  R.spine = {R.pelvis, s0, R.chest};
  R.neck = {k0};
  R.snoutRad = vec2(headR * 0.45f);
  R.jaw = R.add("jaw", R.head, hp + vec3(0, -headR * 0.5f, -headLen * 0.2f), R_JAW);
  for (int k = (int)R.tail.size() - 1; k >= 0; k--) R.chain.push_back(R.tail[k]), R.chainRad.push_back(tailRad[k]);
  R.chain.insert(R.chain.end(), {R.pelvis, s0, R.chest, k0, R.head});
  R.chainRad.insert(R.chainRad.end(), {vec2(bw, bh * 0.9f), vec2(bw * 1.1f, bh), vec2(bw * 1.15f, bh * 1.05f), vec2(headR * 0.55f), vec2(headR, headR * 1.05f)});
  float ankleY = H * 0.07f;
  for (float side : {-1.0f, 1.0f}) {
    vec3 base = hip + vec3(side * bw * 0.7f, -bh * 0.3f, 0);
    float legH = base.y - ankleY;
    vec3 knee = base + vec3(0, -legH * 0.5f, -legH * 0.14f), ankle(base.x, ankleY, base.z + 0.03f * H), toe = ankle + vec3(0, -ankleY * 0.8f, -H * 0.17f);
    addLeg(R, std::string("leg") + (side < 0 ? "L" : "R"), R.pelvis, base, knee, ankle, toe, side);
    R.legs.back().phaseWalk = side < 0 ? 0.0f : 0.5f;
    R.legs.back().phaseRun = side < 0 ? 0.0f : 0.5f;
  }
  float armLen = upright ? H * (float)r.range(0.6, 0.9) : H * (float)r.range(0.2, 0.4);
  for (float side : {-1.0f, 1.0f}) {
    vec3 base = sh + vec3(side * bw * 1.05f, upright ? bh * 0.2f : -bh * 0.3f, 0);
    vec3 elbow = base + vec3(side * 0.05f * H, -armLen * 0.5f, upright ? 0.02f * H : -armLen * 0.2f);
    vec3 wrist = elbow + vec3(0, -armLen * 0.45f, upright ? -0.03f * H : -armLen * 0.25f);
    addLeg(R, std::string("arm") + (side < 0 ? "L" : "R"), R.chest, base, elbow, wrist, wrist + vec3(0, -armLen * 0.12f, -0.02f * H), side, true);
    R.legs.back().phaseWalk = R.legs.back().phaseRun = side < 0 ? 0.5f : 0.0f;
  }
  if (r.chance(0.4)) R.ears = {R.add("ear_l", R.head, hp + vec3(-headR * 0.7f, headR * 0.6f, headR * 0.2f), R_EAR), R.add("ear_r", R.head, hp + vec3(headR * 0.7f, headR * 0.6f, headR * 0.2f), R_EAR)};
  R.horns = r.chance(0.25) ? 2 : 0;
  R.hornLen = headR * (float)r.range(0.8, 2.0);
  B.gait.strideWalk = H * (float)r.range(0.8, 1.0), B.gait.strideRun = H * (float)r.range(1.8, 2.4), B.gait.dutyWalk = 0.62f, B.gait.dutyRun = 0.38f;
  B.gait.liftWalk = H * 0.12f, B.gait.liftRun = H * 0.25f, B.gait.bob = H * 0.035f;
  B.sp.hipHeight = H;
  B.sp.height = hp.y + headR;
  B.sp.length = std::max(R.tailTip.z, hip.z + bw) - R.snout.z;
  B.sp.mass = 1000 * 3.1416f * bw * bh * (B.sp.height - H) * 1.6f + 60 * H * H * H;
}

static void rollSerpent(CreatureBuild& B, Rng& r) {
  Rig& R = B.rig;
  float L = (float)r.range(1.5, 6.0), rad = L * (float)r.range(0.022, 0.04);
  int n = r.irange(10, 14);
  R.root = R.add("root", -1, vec3(0), R_ROOT);
  float seg = L / n;
  int mid = n / 2;
  R.pelvis = R.add("pelvis", R.root, vec3(0, rad, 0), R_BODY);
  int prev = R.pelvis;
  std::vector<int> front;
  for (int k = 1; k < n - mid; k++) {
    int b = R.add("spine" + std::to_string(k - 1), prev, vec3(0, rad, -seg * k), R_BODY);
    front.push_back(b);
    prev = b;
  }
  float headR = rad * (float)r.range(1.2, 1.7);
  vec3 hp(0, rad * 1.5f, -seg * (n - mid));
  R.head = R.add("head", prev, hp, R_HEAD);
  R.chest = front.empty() ? R.pelvis : front.back();
  R.spine = {R.pelvis};
  R.spine.insert(R.spine.end(), front.begin(), front.end());
  R.snout = hp + vec3(0, -headR * 0.2f, -headR * 2.2f);
  R.snoutRad = vec2(headR * 0.45f, headR * 0.3f);
  R.jaw = R.add("jaw", R.head, hp + vec3(0, -headR * 0.4f, -headR * 0.5f), R_JAW);
  std::vector<vec2> tailRad;
  addTail(R, R.pelvis, vec3(0, rad, seg), vec3(0, 0, 1), seg * mid, mid, 0.0f, rad, rad * 0.15f, tailRad);
  for (int k = (int)R.tail.size() - 1; k >= 0; k--) R.chain.push_back(R.tail[k]), R.chainRad.push_back(vec2(tailRad[k].x, tailRad[k].x * 0.85f));
  R.chain.push_back(R.pelvis), R.chainRad.push_back(vec2(rad, rad * 0.85f));
  for (int b : front) R.chain.push_back(b), R.chainRad.push_back(vec2(rad * 1.05f, rad * 0.88f));
  R.chain.push_back(R.head), R.chainRad.push_back(vec2(headR, headR * 0.75f));
  B.gait.strideWalk = L * 0.2f, B.gait.strideRun = L * 0.35f, B.gait.dutyWalk = 1, B.gait.dutyRun = 1;
  B.sp.hipHeight = rad;
  B.sp.height = hp.y + headR;
  B.sp.length = R.tailTip.z - R.snout.z;
  B.sp.mass = 1000 * 3.1416f * rad * rad * L;
}

static void rollFlyer(CreatureBuild& B, Rng& r) {
  Rig& R = B.rig;
  float bodyLen = r.chance(0.6) ? (float)r.range(0.15, 0.4) : (float)r.range(0.4, 0.9);
  float bw = bodyLen * (float)r.range(0.18, 0.28), bh = bw * (float)r.range(0.9, 1.2);
  float legH = bodyLen * (float)r.range(0.25, 0.5);
  R.root = R.add("root", -1, vec3(0), R_ROOT);
  vec3 hip(0, legH + bh * 0.6f, bodyLen * 0.25f), sh(0, legH + bh * 0.8f, -bodyLen * 0.25f);
  R.pelvis = R.add("pelvis", R.root, hip, R_BODY);
  R.chest = R.add("chest", R.pelvis, sh, R_BODY);
  R.spine = {R.pelvis, R.chest};
  float headR = bw * (float)r.range(0.6, 0.85), neck = bodyLen * (float)r.range(0.1, 0.45);
  vec3 n0 = sh + vec3(0, bh * 0.5f, -bw * 0.5f);
  int k0 = R.add("neck0", R.chest, n0, R_NECK);
  vec3 hp = n0 + glm::normalize(vec3(0, 1, -0.6f)) * neck;
  R.neck = {k0};
  R.head = R.add("head", k0, hp, R_HEAD);
  float beak = headR * (float)r.range(1.0, 2.8);
  R.snout = hp + vec3(0, -headR * 0.15f, -headR - beak);
  R.snoutRad = vec2(headR * 0.12f);
  R.jaw = R.add("jaw", R.head, hp + vec3(0, -headR * 0.3f, -headR * 0.8f), R_JAW);
  std::vector<vec2> tailRad;
  addTail(R, R.pelvis, hip + vec3(0, bh * 0.2f, bw * 0.5f), vec3(0, -0.2f, 1), bodyLen * (float)r.range(0.3, 0.9), 2, 0.05f, bw * 0.45f, bw * 0.2f, tailRad);
  for (int k = (int)R.tail.size() - 1; k >= 0; k--) R.chain.push_back(R.tail[k]), R.chainRad.push_back(tailRad[k] * vec2(1.2f, 0.6f));
  R.chain.insert(R.chain.end(), {R.pelvis, R.chest, k0, R.head});
  R.chainRad.insert(R.chainRad.end(), {vec2(bw, bh), vec2(bw * 1.1f, bh * 1.1f), vec2(headR * 0.7f), vec2(headR)});
  // wings
  float span = bodyLen * (float)r.range(1.3, 2.6);
  R.wingChord = bodyLen * (float)r.range(0.35, 0.6);
  for (int s = 0; s < 2; s++) {
    float side = s ? 1.0f : -1.0f;
    vec3 w0 = sh + vec3(side * bw * 0.85f, bh * 0.5f, 0);
    std::string nm = s ? "wing_r" : "wing_l";
    R.wing[s][0] = R.add(nm + "0", R.chest, w0, R_WING0);
    R.wing[s][1] = R.add(nm + "1", R.wing[s][0], w0 + vec3(side * span * 0.35f, 0, -span * 0.03f), R_WING1);
    R.wing[s][2] = R.add(nm + "2", R.wing[s][1], w0 + vec3(side * span * 0.68f, 0, span * 0.02f), R_WING2);
  }
  float ankleY = legH * 0.15f;
  for (float side : {-1.0f, 1.0f}) {
    vec3 base = hip + vec3(side * bw * 0.5f, -bh * 0.5f, 0);
    float h = base.y - ankleY;
    vec3 knee = base + vec3(0, -h * 0.5f, -h * 0.25f), ankle(base.x, ankleY, base.z + 0.02f), toe = ankle + vec3(0, -ankleY * 0.8f, -legH * 0.35f);
    addLeg(R, std::string("leg") + (side < 0 ? "L" : "R"), R.pelvis, base, knee, ankle, toe, side);
    R.legs.back().phaseWalk = R.legs.back().phaseRun = side < 0 ? 0.0f : 0.5f;
  }
  B.gait.strideWalk = legH * 0.7f, B.gait.strideRun = legH * 1.2f, B.gait.liftWalk = legH * 0.2f, B.gait.liftRun = legH * 0.3f, B.gait.bob = legH * 0.06f;
  B.gait.flapHz = (float)r.range(2.0, 4.0) / std::sqrt(std::max(0.2f, bodyLen * 3));
  B.sp.hipHeight = hip.y;
  B.sp.height = hp.y + headR;
  B.sp.length = R.tailTip.z - R.snout.z;
  B.sp.mass = 600 * 3.1416f * bw * bh * bodyLen;
  B.sp.cruiseHeight = (float)r.range(8, 28);
}

static void rollSwimmer(CreatureBuild& B, Rng& r) {
  Rig& R = B.rig;
  R.swimmerBody = true;
  float L = r.chance(0.65) ? (float)r.range(0.4, 1.4) : (float)r.range(1.4, 4.5);
  float hh = L * (float)r.range(0.08, 0.16), hw = hh * (float)r.range(0.45, 1.0);
  R.root = R.add("root", -1, vec3(0), R_ROOT);
  R.pelvis = R.add("pelvis", R.root, vec3(0, 0, L * 0.08f), R_BODY);
  int s0 = R.add("spine0", R.pelvis, vec3(0, hh * 0.05f, -L * 0.08f), R_BODY);
  R.chest = R.add("chest", s0, vec3(0, hh * 0.05f, -L * 0.22f), R_BODY);
  R.spine = {R.pelvis, s0, R.chest};
  vec3 hp(0, 0, -L * 0.33f);
  R.head = R.add("head", R.chest, hp, R_HEAD);
  R.snout = vec3(0, -hh * (float)r.range(0.0, 0.3), -L * 0.5f);
  R.snoutRad = vec2(hw * 0.25f, hh * 0.2f);
  R.jaw = R.add("jaw", R.head, hp + vec3(0, -hh * 0.4f, -L * 0.08f), R_JAW);
  std::vector<vec2> tailRad;
  addTail(R, R.pelvis, vec3(0, 0, L * 0.2f), vec3(0, 0, 1), L * 0.3f, 3, 0.0f, hw * 0.8f, hw * 0.15f, tailRad);
  for (int k = (int)R.tail.size() - 1; k >= 0; k--) {
    float f = float(k) / 3;
    R.chain.push_back(R.tail[k]), R.chainRad.push_back(vec2(tailRad[k].x, hh * (0.75f - f * 0.5f)));
  }
  R.tailTipRad = vec2(hw * 0.1f, hh * 0.15f);
  R.chain.insert(R.chain.end(), {R.pelvis, s0, R.chest, R.head});
  R.chainRad.insert(R.chainRad.end(), {vec2(hw * 0.9f, hh * 0.9f), vec2(hw, hh), vec2(hw * 0.98f, hh * 0.97f), vec2(hw * 0.75f, hh * 0.72f)});
  for (int s = 0; s < 2; s++) {
    float side = s ? 1.0f : -1.0f;
    R.fin[s] = R.add(s ? "fin_r" : "fin_l", R.chest, vec3(side * hw * 0.9f, -hh * 0.35f, -L * 0.2f), R_FIN);
  }
  R.dorsal = s0;
  B.gait.swimHz = (float)r.range(0.8, 1.6) / std::sqrt(std::max(0.3f, L));
  B.gait.strideWalk = L * 0.6f, B.gait.strideRun = L * 0.9f;
  B.sp.hipHeight = 0;
  B.sp.height = hh * 2;
  B.sp.length = L;
  B.sp.mass = 1000 * 3.1416f * hw * hh * L * 0.6f;
}

// ---- look --------------------------------------------------------------------------------------------------------
static void rollLook(CreatureBuild& B, Rng& r) {
  Look& k = B.look;
  k.seed = hashCombine(B.sp.seed, 0x1004ull);
  float h = (float)r.uniform();
  bool vivid = r.chance(0.35);
  k.main = hsv(h, vivid ? (float)r.range(0.55, 0.85) : (float)r.range(0.15, 0.55), (float)r.range(0.3, 0.75));
  k.belly = glm::mix(k.main, vec3(0.92f, 0.88f, 0.78f), (float)r.range(0.35, 0.75));
  float ah = r.chance(0.5) ? h + 0.5f : h + (float)r.range(-0.15, 0.15);
  k.accent = hsv(ah, (float)r.range(0.55, 0.95), (float)r.range(0.55, 0.95));
  k.eye = r.chance(0.6) ? vec3(0.03f) : hsv((float)r.uniform(), 0.9f, 0.85f);
  k.horn = r.chance(0.6) ? vec3(0.85f, 0.8f, 0.68f) : vec3(0.15f, 0.13f, 0.12f);
  k.membrane = glm::mix(k.main, k.accent, (float)r.range(0.3, 0.8));
  k.pattern = r.irange(0, 6);
  k.patScale = (float)r.range(0.6, 1.8);
  k.patAmount = (float)r.range(0.5, 0.95);
}

// the skin picture: 128 x 256, u (x) round the body, v (y) along it from the tail tip to the snout; the last 16
// columns are solid swatches for eyes, horns, membranes and accents
constexpr int TEX_W = 128, TEX_H = 256;
constexpr float SWATCH_U = 112.0f / TEX_W;
static float hash2(int x, int y, u64 s) { return (float)((hash64(hashCombine(s, (u64)(u32)x * 73856093ULL ^ (u64)(u32)y * 19349663ULL)) >> 11) * (1.0 / 9007199254740992.0)); }
static float vnoise(float x, float y, u64 s) {
  int xi = (int)std::floor(x), yi = (int)std::floor(y);
  float fx = x - xi, fy = y - yi;
  fx = fx * fx * (3 - 2 * fx), fy = fy * fy * (3 - 2 * fy);
  float a = hash2(xi, yi, s), b = hash2(xi + 1, yi, s), c = hash2(xi, yi + 1, s), d = hash2(xi + 1, yi + 1, s);
  return glm::mix(glm::mix(a, b, fx), glm::mix(c, d, fx), fy);
}
static vec2 swatchUv(int which) { return vec2((SWATCH_U * TEX_W + 8) / TEX_W, (which * 64 + 32) / float(TEX_H)); }   // 0 eye 1 horn 2 membrane 3 accent

static ModelImage skinImage(const CreatureBuild& B) {
  const Look& k = B.look;
  ModelImage img;
  img.w = TEX_W, img.h = TEX_H;
  img.rgba.resize(TEX_W * TEX_H * 4);
  float tailEnd = B.rig.tail.empty() ? 0.0f : 0.35f;
  for (int y = 0; y < TEX_H; y++)
    for (int x = 0; x < TEX_W; x++) {
      vec3 c;
      if (x >= (int)(SWATCH_U * TEX_W)) {
        int w = y / 64;
        c = w == 0 ? k.eye : w == 1 ? k.horn : w == 2 ? k.membrane : k.accent;
      } else {
        float u = (x + 0.5f) / (SWATCH_U * TEX_W), v = (y + 0.5f) / TEX_H;
        float th = u * float(TAU), up = std::cos(th);   // 1 on the back, -1 on the belly
        c = glm::mix(k.main, k.belly, glm::smoothstep(-0.15f, -0.65f, up));
        float S = k.patScale, m = 0;
        float side = std::min(u, 1 - u) * 2;   // 0 on the back line .. 1 under the belly
        switch (k.pattern) {
          case 1: {   // stripes across the body, warped
            float w = vnoise(u * 6, v * 20 * S, k.seed) * 0.8f;
            m = glm::smoothstep(0.55f, 0.7f, 0.5f + 0.5f * std::sin((v * 26 * S + w * 3) * 3.1416f)) * glm::smoothstep(0.95f, 0.5f, side);
            break;
          }
          case 2: {   // spots
            float cx = u * 10 * S, cy = v * 40 * S;
            int ix = (int)std::floor(cx), iy = (int)std::floor(cy);
            float best = 9;
            for (int dy = -1; dy <= 1; dy++)
              for (int dx = -1; dx <= 1; dx++) {
                float px = ix + dx + hash2(ix + dx, iy + dy, k.seed), py = iy + dy + hash2(iy + dy, ix + dx, k.seed ^ 5);
                best = std::min(best, (cx - px) * (cx - px) + (cy - py) * (cy - py));
              }
            m = glm::smoothstep(0.16f, 0.1f, best) * glm::smoothstep(0.9f, 0.55f, side);
            break;
          }
          case 3: m = glm::smoothstep(0.16f * S, 0.08f * S, side) * glm::smoothstep(0.02f, 0.12f, v); break;   // a back stripe
          case 4: m = glm::smoothstep(0.55f, 0.62f, vnoise(u * 5 * S, v * 14 * S, k.seed)) * glm::smoothstep(0.9f, 0.6f, side); break;   // patches
          case 5: m = v < tailEnd ? glm::smoothstep(0.3f, 0.45f, 0.5f + 0.5f * std::sin(v / std::max(0.01f, tailEnd) * 22 * 3.1416f)) : 0.0f; break;   // tail rings
          case 6: c = glm::mix(c, k.accent * 0.9f, glm::smoothstep(0.3f, 1.0f, v) * 0.6f * (1 - glm::smoothstep(-0.2f, -0.6f, up))); break;   // gradient
          default: break;
        }
        c = glm::mix(c, k.accent * (k.pattern == 3 ? 0.8f : 0.6f), m * k.patAmount);
        c *= 0.9f + 0.2f * vnoise(u * 40, v * 120, k.seed ^ 77);   // grain
      }
      u8* p = &img.rgba[(y * TEX_W + x) * 4];
      for (int i = 0; i < 3; i++) p[i] = (u8)std::clamp(c[i] * 255.0f + 0.5f, 0.0f, 255.0f);
      p[3] = 255;
    }
  return img;
}

// ---- the skinned mesh --------------------------------------------------------------------------------------------------
struct Skinw {
  int j[4] = {0, 0, 0, 0};
  float w[4] = {1, 0, 0, 0};
};
static Skinw sw(int a) {
  Skinw s;
  s.j[0] = a;
  return s;
}
static Skinw sw2(int a, float wa, int b, float wb) {
  Skinw s;
  s.j[0] = a, s.w[0] = wa, s.j[1] = b, s.w[1] = wb;
  return s;
}
struct MeshBuild {
  std::vector<ModelVertex> v;
  std::vector<u32> skin, membrane;   // two primitives: textured skin, double-sided membranes
  void add(vec3 p, vec3 n, vec2 uv, const Skinw& s) {
    ModelVertex mv{};
    mv.pos = p;
    vec3 nn = glm::length2(n) > 1e-12f ? glm::normalize(n) : vec3(0, 1, 0);
    mv.normal = packModelNormal(nn);
    vec3 t = glm::cross(vec3(0, 1, 0), nn);
    if (glm::length2(t) < 1e-8f) t = vec3(1, 0, 0);
    mv.tangent = packModelTangent(vec4(glm::normalize(t), 1));
    mv.uv = uv;
    float tot = s.w[0] + s.w[1] + s.w[2] + s.w[3];
    for (int k = 0; k < 4; k++) {
      mv.joints[k] = (u16)std::max(0, s.j[k]);
      mv.weights[k] = (u16)std::round(std::clamp(tot > 0 ? s.w[k] / tot : (k == 0 ? 1.0f : 0.0f), 0.0f, 1.0f) * 65535.0f);
    }
    v.push_back(mv);
  }
  u32 base() const { return (u32)v.size(); }
};

static int ownerOf(const Rig& R, int a, int b) {
  if (a < 0) return b;
  if (b < 0) return a;
  return R.bones[b].parent == a ? a : R.bones[a].parent == b ? b : a;
}

// a loft through points P with cross-section radii (half width, half height); owner[k] owns the span P[k] -> P[k+1].
// up0: the direction of the cross-section's "up" (the back) at the start. v runs v0 .. v1.
static void loft(MeshBuild& M, const std::vector<vec3>& P, const std::vector<vec2>& Rad, const std::vector<int>& owner, int sides, int sub, float v0, float v1,
                 vec3 up0, bool capStart, bool capEnd, bool swatchUvs = false, vec2 swatch = vec2(0)) {
  size_t n = P.size();
  if (n < 2) return;
  struct Ring {
    vec3 c, t;
    vec2 r;
    Skinw w;
    float v;
  };
  std::vector<Ring> rings;
  float total = 0;
  std::vector<float> acc(n, 0);
  for (size_t i = 1; i < n; i++) total += glm::distance(P[i - 1], P[i]), acc[i] = total;
  size_t segs = n - 1;
  for (size_t k = 0; k < segs; k++) {
    int steps = (k + 1 == segs) ? sub + 1 : sub;
    for (int s = 0; s < steps; s++) {
      float t = float(s) / sub;
      vec3 p0 = P[k > 0 ? k - 1 : 0], p1 = P[k], p2 = P[k + 1], p3 = P[std::min(k + 2, n - 1)];
      float t2 = t * t, t3 = t2 * t;   // Catmull-Rom
      vec3 c = 0.5f * ((2.0f * p1) + (-p0 + p2) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
      vec3 d = 0.5f * ((-p0 + p2) + 2.0f * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t + 3.0f * (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t2);
      float ts = glm::smoothstep(0.0f, 1.0f, t);
      Ring R;
      R.c = c;
      R.t = glm::length2(d) > 1e-12f ? glm::normalize(d) : glm::normalize(p2 - p1);
      R.r = glm::mix(Rad[k], Rad[k + 1], ts);
      int own = owner[k], prev = k > 0 ? owner[k - 1] : -1, next = k + 1 < segs ? owner[k + 1] : -1;
      float wp = (t < 0.5f && prev >= 0 && prev != own) ? 0.5f * sq(1 - t / 0.5f) : 0.0f;
      float wn = (t > 0.5f && next >= 0 && next != own) ? 0.5f * sq((t - 0.5f) / 0.5f) : 0.0f;
      R.w = Skinw{};
      R.w.j[0] = own, R.w.w[0] = 1 - wp - wn;
      int q = 1;
      if (wp > 0) R.w.j[q] = prev, R.w.w[q++] = wp;
      if (wn > 0) R.w.j[q] = next, R.w.w[q++] = wn;
      R.v = glm::mix(v0, v1, (acc[k] + glm::distance(P[k], P[k + 1]) * t) / std::max(total, 1e-6f));
      rings.push_back(R);
    }
  }
  // frames: parallel transport of the "up" from the start
  vec3 U = up0 - rings[0].t * glm::dot(up0, rings[0].t);
  if (glm::length2(U) < 1e-8f) U = glm::cross(rings[0].t, vec3(1, 0, 0));
  U = glm::normalize(U);
  u32 i0 = M.base();
  for (size_t i = 0; i < rings.size(); i++) {
    Ring& R = rings[i];
    if (i) {
      vec3 q = U - R.t * glm::dot(U, R.t);
      if (glm::length2(q) > 1e-10f) U = glm::normalize(q);
    }
    vec3 S = glm::cross(R.t, U);   // the creature's right when U is up and t points forward
    float drdx = 0;
    if (i > 0 && i + 1 < rings.size()) {
      float ds = glm::distance(rings[i + 1].c, rings[i - 1].c);
      drdx = ds > 1e-6f ? ((rings[i + 1].r.x + rings[i + 1].r.y) - (rings[i - 1].r.x + rings[i - 1].r.y)) * 0.5f / ds : 0.0f;
    }
    for (int s = 0; s <= sides; s++) {
      float th = float(TAU) * s / sides;
      vec3 off = U * (std::cos(th) * R.r.y) + S * (std::sin(th) * R.r.x);
      vec3 nrm = U * (std::cos(th) / std::max(R.r.y, 1e-4f)) + S * (std::sin(th) / std::max(R.r.x, 1e-4f));
      nrm = glm::normalize(nrm) - R.t * drdx;
      vec2 uv = swatchUvs ? swatch : vec2(float(s) / sides * SWATCH_U * 0.999f, R.v);
      M.add(R.c + off, nrm, uv, R.w);
    }
  }
  for (size_t i = 0; i + 1 < rings.size(); i++)
    for (int s = 0; s < sides; s++) {
      u32 a = i0 + (u32)(i * (sides + 1) + s), b = a + (u32)(sides + 1);
      M.skin.insert(M.skin.end(), {a, a + 1, b + 1, a, b + 1, b});
    }
  auto cap = [&](size_t ri, bool start) {
    const Ring& R = rings[ri];
    vec3 tip = R.c + R.t * (start ? -1.0f : 1.0f) * std::min(R.r.x, R.r.y) * 0.7f;
    u32 c = M.base();
    M.add(tip, R.t * (start ? -1.0f : 1.0f), swatchUvs ? swatch : vec2(0.25f * SWATCH_U, R.v), R.w);
    u32 ring = i0 + (u32)(ri * (sides + 1));
    for (int s = 0; s < sides; s++) {
      if (start) M.skin.insert(M.skin.end(), {c, ring + s + 1, ring + s});
      else M.skin.insert(M.skin.end(), {c, ring + s, ring + s + 1});
    }
  };
  if (capStart) cap(0, true);
  if (capEnd) cap(rings.size() - 1, false);
}

static void sphere(MeshBuild& M, vec3 c, float r, int bone, vec2 uv, int rings = 6, int sides = 8) {
  u32 i0 = M.base();
  for (int i = 0; i <= rings; i++) {
    float ph = float(PI) * i / rings;
    for (int s = 0; s <= sides; s++) {
      float th = float(TAU) * s / sides;
      vec3 d(std::sin(ph) * std::cos(th), std::cos(ph), std::sin(ph) * std::sin(th));
      M.add(c + d * r, d, uv, sw(bone));
    }
  }
  for (int i = 0; i < rings; i++)
    for (int s = 0; s < sides; s++) {
      u32 a = i0 + (u32)(i * (sides + 1) + s), b = a + (u32)(sides + 1);
      M.skin.insert(M.skin.end(), {a, b, b + 1, a, b + 1, a + 1});
    }
}

static void flap(MeshBuild& M, const std::vector<vec3>& P, const std::vector<Skinw>& W, vec2 uv) {   // a flat fan (fins)
  if (P.size() < 3) return;
  vec3 n = glm::normalize(glm::cross(P[1] - P[0], P[2] - P[0]) + vec3(1e-6f));
  u32 i0 = M.base();
  for (size_t i = 0; i < P.size(); i++) M.add(P[i], n, uv, W[i]);
  for (u32 i = 1; i + 1 < P.size(); i++) M.membrane.insert(M.membrane.end(), {i0, i0 + i, i0 + i + 1});
}

static void buildMesh(const CreatureBuild& B, MeshBuild& M) {
  const Rig& R = B.rig;
  float scale = std::max(0.2f, B.sp.height);
  int bodySides = 12, limbSides = scale < 0.4f ? 6 : 8;
  // the body: tail tip -> chain -> snout
  std::vector<vec3> P;
  std::vector<vec2> Rd;
  std::vector<int> own;
  P.push_back(R.tailTip), Rd.push_back(R.tailTipRad);
  for (size_t i = 0; i < R.chain.size(); i++) P.push_back(R.bones[R.chain[i]].pos), Rd.push_back(R.chainRad[i]);
  P.push_back(R.snout), Rd.push_back(R.snoutRad);
  std::vector<int> joints;
  joints.push_back(-1);
  for (int b : R.chain) joints.push_back(b);
  joints.push_back(-1);
  for (size_t k = 0; k + 1 < joints.size(); k++) {
    int a = joints[k], b = joints[k + 1];
    own.push_back(a < 0 ? b : b < 0 ? a : ownerOf(R, a, b));
  }
  loft(M, P, Rd, own, bodySides, 3, 0.0f, 1.0f, vec3(0, 1, 0), true, true);
  // limbs
  for (auto& L : R.legs) {
    vec3 hp = R.bones[L.upper].pos, kp = R.bones[L.lower].pos, ap = R.bones[L.foot].pos;
    float l = glm::distance(hp, kp) + glm::distance(kp, ap);
    float th = l * (B.sp.plan == BodyPlan::Hexapod ? 0.06f : L.arm ? 0.1f : 0.13f);
    std::vector<vec3> LP = {hp, kp, ap, L.toe};
    std::vector<vec2> LR = {vec2(th * 1.3f), vec2(th * 0.75f), vec2(th * 0.55f), vec2(th * 0.4f, th * 0.25f)};
    std::vector<int> LO = {L.upper, L.lower, L.foot};
    vec3 fwd = glm::normalize(vec3(0, 0, -1) - (kp - hp) * glm::dot(vec3(0, 0, -1), glm::normalize(kp - hp)) + vec3(0, 1e-4f, 0));
    loft(M, LP, LR, LO, limbSides, 2, 0.45f, 0.55f, fwd, true, true);
  }
  // wings: a bony leading edge and a membrane behind it
  for (int s = 0; s < 2; s++) {
    if (R.wing[s][0] < 0) continue;
    float side = s ? 1.0f : -1.0f;
    vec3 L0 = R.bones[R.wing[s][0]].pos, L1 = R.bones[R.wing[s][1]].pos, L2 = R.bones[R.wing[s][2]].pos;
    vec3 L3 = L2 + (L2 - L1) * 1.05f + vec3(0, 0, R.wingChord * 0.2f);
    float th = R.wingChord * 0.06f;
    loft(M, {L0, L1, L2, L3}, {vec2(th * 1.6f), vec2(th * 1.2f), vec2(th), vec2(th * 0.4f)}, {R.wing[s][0], R.wing[s][1], R.wing[s][2]}, 5, 2, 0.5f, 0.6f, vec3(0, 1, 0), false, true);
    float c0 = R.wingChord, c1 = R.wingChord * 0.95f, c2 = R.wingChord * 0.65f;
    vec3 T0 = L0 + vec3(-side * 0.02f, -0.02f, c0 * 1.1f), T1 = L1 + vec3(0, -0.01f, c1), T2 = L2 + vec3(0, 0, c2);
    std::vector<vec3> pts = {L0, L1, T1, T0, L1, L2, T2, T1, L2, L3, T2};
    Skinw w0 = sw(R.wing[s][0]), w01 = sw2(R.wing[s][1], 0.7f, R.wing[s][0], 0.3f), w12 = sw2(R.wing[s][2], 0.7f, R.wing[s][1], 0.3f), w2 = sw(R.wing[s][2]);
    std::vector<Skinw> ws = {w0, w01, w01, w0, w01, w12, w12, w01, w12, w2, w12};
    vec2 uv = swatchUv(2);
    vec3 n(0, 1, 0);
    u32 i0 = M.base();
    for (size_t i = 0; i < pts.size(); i++) M.add(pts[i], n, uv, ws[i]);
    M.membrane.insert(M.membrane.end(), {i0, i0 + 1, i0 + 2, i0, i0 + 2, i0 + 3, i0 + 4, i0 + 5, i0 + 6, i0 + 4, i0 + 6, i0 + 7, i0 + 8, i0 + 9, i0 + 10});
  }
  // fins
  float L = B.sp.length;
  for (int s = 0; s < 2; s++) {
    if (R.fin[s] < 0) continue;
    float side = s ? 1.0f : -1.0f;
    vec3 a = R.bones[R.fin[s]].pos, fl = vec3(L * 0.16f);
    flap(M, {a, a + vec3(0, 0, fl.z * 0.6f), a + vec3(side * fl.x, -fl.y * 0.35f, fl.z * 0.9f)}, {sw(R.fin[s]), sw(R.fin[s]), sw(R.fin[s])}, swatchUv(2));
  }
  if (R.dorsal >= 0) {
    vec3 a = R.bones[R.dorsal].pos;
    float top = R.chainRad.size() > 1 ? R.chainRad[R.chainRad.size() - 3].y : 0.1f;
    flap(M, {a + vec3(0, top * 0.8f, -L * 0.06f), a + vec3(0, top * 0.8f, L * 0.12f), a + vec3(0, top + L * 0.14f, L * 0.1f)}, {sw(R.dorsal), sw(R.dorsal), sw(R.dorsal)}, swatchUv(2));
  }
  if (B.sp.plan == BodyPlan::Swimmer && !R.tail.empty()) {   // the tail fin
    int t = R.tail.back();
    vec3 a = R.tailTip;
    float fh = L * 0.16f, fl = L * 0.14f;
    flap(M, {a - vec3(0, 0, fl * 0.2f), a + vec3(0, fh, fl), a + vec3(0, 0, fl * 0.45f)}, {sw(t), sw(t), sw(t)}, swatchUv(2));
    flap(M, {a - vec3(0, 0, fl * 0.2f), a + vec3(0, 0, fl * 0.45f), a + vec3(0, -fh * 0.85f, fl)}, {sw(t), sw(t), sw(t)}, swatchUv(2));
  }
  if (B.sp.plan == BodyPlan::Flyer && R.tail.size() >= 2) {   // a fanned tail
    int t = R.tail.back();
    vec3 a = R.bones[t].pos, tip = R.tailTip;
    float w = B.sp.length * 0.18f;
    flap(M, {a, tip + vec3(-w, 0, w * 0.3f), tip + vec3(0, 0, w * 0.5f), tip + vec3(w, 0, w * 0.3f)}, {sw(t), sw(t), sw(t), sw(t)}, swatchUv(2));
  }
  // head details: eyes, horns, ears, antennae, mandibles
  if (R.head >= 0) {
    vec3 hp = R.bones[R.head].pos;
    vec2 hr = R.chainRad.back();
    float er = std::max(hr.x, hr.y) * (B.sp.plan == BodyPlan::Hexapod ? 0.45f : 0.24f);
    vec3 fwd = glm::normalize(R.snout - hp);
    for (float side : {-1.0f, 1.0f}) {
      vec3 e = hp + vec3(side * hr.x * 0.72f, hr.y * 0.3f, 0) + fwd * (hr.x * 0.35f);
      sphere(M, e, er, R.head, swatchUv(0), 5, 8);
    }
    for (int h = 0; h < R.horns; h++) {
      float side = h ? 1.0f : -1.0f;
      vec3 b = hp + vec3(side * hr.x * 0.5f, hr.y * 0.75f, hr.x * 0.1f);
      std::vector<vec3> HP;
      std::vector<vec2> HR;
      vec3 d = glm::normalize(vec3(side * 0.4f, 1, 0.5f));
      for (int k = 0; k <= 4; k++) {
        float f = k / 4.0f;
        HP.push_back(b + d * R.hornLen * f + vec3(0, 0, R.hornLen * 0.35f * f * f));
        HR.push_back(vec2(hr.x * 0.16f * (1 - f * 0.9f)));
      }
      loft(M, HP, HR, {R.head, R.head, R.head, R.head}, 6, 1, 0, 1, vec3(0, 0, -1), true, true, true, swatchUv(1));
    }
    for (int e : R.ears) {
      vec3 b = R.bones[e].pos;
      float side = b.x < 0 ? -1.0f : 1.0f, el = hr.y * 1.1f;
      std::vector<vec3> EP = {b, b + vec3(side * el * 0.3f, el * 0.55f, el * 0.15f), b + vec3(side * el * 0.45f, el, el * 0.3f)};
      std::vector<vec2> ER = {vec2(hr.x * 0.28f, hr.x * 0.1f), vec2(hr.x * 0.22f, hr.x * 0.08f), vec2(0.01f)};
      loft(M, EP, ER, {e, e}, 6, 2, 0.8f, 0.9f, vec3(0, 0, -1), false, true);
    }
    for (int a0 : R.antennae) {
      int a1 = -1;
      for (size_t i = 0; i < R.bones.size(); i++)
        if (R.bones[i].parent == a0) a1 = (int)i;
      if (a1 < 0) continue;
      vec3 p0 = R.bones[a0].pos, p1 = R.bones[a1].pos, tip = p1 + (p1 - p0) * 1.1f + vec3(0, (p1 - p0).y * 0.3f, 0);
      float ar = hr.x * 0.06f;
      loft(M, {p0, p1, tip}, {vec2(ar), vec2(ar * 0.8f), vec2(ar * 0.4f)}, {a0, a1}, 4, 2, 0, 1, vec3(0, 1, 0), false, true, true, swatchUv(3));
    }
    if (B.sp.plan == BodyPlan::Hexapod && R.jaw >= 0)   // mandibles
      for (float side : {-1.0f, 1.0f}) {
        vec3 b = R.bones[R.jaw].pos + vec3(side * hr.x * 0.4f, 0, 0);
        loft(M, {b, b + vec3(side * hr.x * 0.3f, -hr.y * 0.1f, -hr.x * 0.6f), b + vec3(side * hr.x * 0.05f, -hr.y * 0.15f, -hr.x * 1.0f)},
             {vec2(hr.x * 0.12f), vec2(hr.x * 0.09f), vec2(hr.x * 0.02f)}, {R.jaw, R.jaw}, 5, 2, 0, 1, vec3(0, 1, 0), false, true, true, swatchUv(1));
      }
  }
  // a lower jaw under the snout (it opens in Attack and Eat)
  if (R.jaw >= 0 && B.sp.plan != BodyPlan::Hexapod && B.sp.plan != BodyPlan::Flyer) {
    vec3 j = R.bones[R.jaw].pos, s = R.snout;
    vec2 hr = R.chainRad.back();
    vec3 tip = vec3(s.x, s.y - hr.y * 0.25f, glm::mix(j.z, s.z, 0.9f));
    loft(M, {j, glm::mix(j, tip, 0.5f), tip}, {vec2(hr.x * 0.45f, hr.y * 0.22f), vec2(hr.x * 0.35f, hr.y * 0.16f), vec2(hr.x * 0.15f, hr.y * 0.08f)}, {R.jaw, R.jaw}, 8, 2, 0.97f, 1.0f,
         vec3(0, 1, 0), false, true);
  }
}

// ---- species --------------------------------------------------------------------------------------------------------
CreatureBuild rollCreature(u64 seed, BodyPlan plan) {
  CreatureBuild B;
  B.sp.seed = seed;
  B.sp.plan = plan;
  B.sp.path = lifeCreaturePath(seed, plan);
  B.sp.name = creatureName(hashCombine(seed, 0xA4E5ull));
  Rng r(hashCombine(seed, (u64)plan * 1000 + 7));
  switch (plan) {
    case BodyPlan::Biped: rollBiped(B, r); break;
    case BodyPlan::Hexapod: rollHexapod(B, r); break;
    case BodyPlan::Serpent: rollSerpent(B, r); break;
    case BodyPlan::Flyer: rollFlyer(B, r); break;
    case BodyPlan::Swimmer: rollSwimmer(B, r); break;
    default: rollQuadruped(B, r); break;
  }
  rollLook(B, r);
  // (polishA) a stride the legs can reach: a foot planned further out than the leg is long can't follow its path in
  // the baked clip and slides. Each leg reaches sqrt(R^2 - h^2) fore and aft of its hip (R: 95% of its length).
  for (auto& L : B.rig.legs) {
    if (L.arm) continue;
    vec3 hip = B.rig.bones[L.upper].pos, knee = B.rig.bones[L.lower].pos, ank = B.rig.bones[L.foot].pos;
    float R = (glm::length(knee - hip) + glm::length(ank - knee)) * 0.95f;
    float h = hip.y - ank.y, dz = ank.z - hip.z;   // (the foot's rest spot may sit fore or aft of the hip)
    float half = std::sqrt(std::max(0.0f, R * R - h * h)) - std::abs(dz);
    if (half <= 0) continue;
    for (float* S : {&B.gait.strideWalk, &B.gait.strideRun}) *S = std::min(*S, 2 * half);
  }
  CreatureSpecies& s = B.sp;
  // behaviour from size, plan and the seed
  float m = std::max(0.05f, s.mass);
  s.herbivore = !r.chance(plan == BodyPlan::Serpent ? 0.45 : plan == BodyPlan::Hexapod ? 0.25 : plan == BodyPlan::Flyer || plan == BodyPlan::Swimmer ? 0.15 : 0.18);
  s.nocturnal = r.chance(0.22);
  if (!s.herbivore) s.temperament = Temperament::Predator;
  else if (plan == BodyPlan::Quadruped && m > 15 && r.chance(0.55)) s.temperament = Temperament::Herd;
  else if (plan == BodyPlan::Flyer || plan == BodyPlan::Swimmer) s.temperament = r.chance(0.4) ? Temperament::Herd : r.chance(0.5) ? Temperament::Skittish : Temperament::Passive;
  else if (m < 8) s.temperament = r.chance(0.7) ? Temperament::Skittish : Temperament::Passive;
  else s.temperament = r.chance(0.35) ? Temperament::Territorial : r.chance(0.5) ? Temperament::Skittish : Temperament::Passive;
  if (s.temperament == Temperament::Herd) s.herdMin = r.irange(3, 5), s.herdMax = s.herdMin + r.irange(2, 6);
  else if (s.temperament == Temperament::Predator) s.herdMin = 1, s.herdMax = r.chance(0.35) ? 3 : 1;
  else s.herdMin = 1, s.herdMax = r.irange(1, 3);
  float legs = std::max(0.1f, s.hipHeight);
  s.walkSpeed = plan == BodyPlan::Serpent ? 0.6f + s.length * 0.15f : plan == BodyPlan::Swimmer ? 0.5f + s.length * 0.4f : plan == BodyPlan::Flyer ? 1.2f : 0.9f + 1.1f * std::sqrt(legs);
  s.runSpeed = s.walkSpeed * (float)r.range(2.4, 3.6);
  if (plan == BodyPlan::Flyer) s.runSpeed = (float)r.range(7, 14);
  s.health = std::round(15 + 25 * std::pow(m, 0.42f));
  s.damage = std::round(s.temperament == Temperament::Predator ? 5 + 4 * std::pow(m, 0.35f) : 2 + 2 * std::pow(m, 0.3f));
  s.sight = 14 + 6 * std::sqrt(s.height) + (s.temperament == Temperament::Predator ? 10 : 0);
  s.hearing = 10 + 4 * std::sqrt(s.height);
  // where it likes to live
  float tc = (float)r.range(0.15, 0.85), mc = (float)r.range(0.15, 0.85);
  if (plan == BodyPlan::Serpent || plan == BodyPlan::Hexapod) tc = std::max(tc, 0.45f);
  s.temp = vec2(tc, (float)r.range(0.25, 0.45));
  s.moist = vec2(mc, (float)r.range(0.3, 0.5));
  // rig names for FootIK and springs
  for (auto& L : B.rig.legs)
    if (!L.arm) s.feet += (s.feet.empty() ? "" : " ") + B.rig.bones[L.foot].name;
  auto chainNames = [&](const std::vector<int>& bs) {
    std::string out;
    for (int b : bs) out += (out.empty() ? "" : " ") + B.rig.bones[b].name;
    return out;
  };
  std::vector<std::string> chains;
  if (!B.rig.tail.empty() && plan != BodyPlan::Serpent && plan != BodyPlan::Swimmer) chains.push_back(chainNames(B.rig.tail));
  for (int e : B.rig.ears) chains.push_back(B.rig.bones[e].name);
  for (int a : B.rig.antennae) {
    std::string c = B.rig.bones[a].name;
    for (size_t i = 0; i < B.rig.bones.size(); i++)
      if (B.rig.bones[i].parent == a) c += " " + B.rig.bones[i].name;
    chains.push_back(c);
  }
  for (auto& c : chains) s.springs += (s.springs.empty() ? "" : "; ") + c;
  s.bones = (int)B.rig.bones.size();
  return B;
}

}  // namespace lifeimpl

// cached species descriptors (no mesh): spawning and behaviour read these on any thread
static std::mutex g_speciesMu;
static std::unordered_map<u64, CreatureSpecies>& speciesCache() {
  static std::unordered_map<u64, CreatureSpecies> c;
  return c;
}
CreatureSpecies lifeCreatureSpecies(u64 seed, BodyPlan plan) {
  u64 key = hashCombine(seed, (u64)plan);
  {
    std::lock_guard lk(g_speciesMu);
    auto it = speciesCache().find(key);
    if (it != speciesCache().end()) return it->second;
  }
  CreatureSpecies s = rollCreature(seed, plan).sp;
  std::lock_guard lk(g_speciesMu);
  auto& c = speciesCache();
  if (c.size() > 4096) c.clear();
  return c[key] = s;
}
CreatureSpecies lifeCreatureSpecies(u64 seed) { return lifeCreatureSpecies(seed, lifeCreaturePlanOf(seed)); }

// the model provider: "life:creature/<seed>[/<plan>]"
static bool provideCreature(const std::string& path, ModelData& out, std::string& err) {
  u64 seed;
  BodyPlan plan;
  if (!lifeCreatureParsePath(path, seed, plan)) {
    err = "not a creature path (life:creature/<seed>/<plan>)";
    return false;
  }
  double t0 = nowSeconds();
  CreatureBuild B = rollCreature(seed, plan);
  const Rig& R = B.rig;
  int nb = (int)R.bones.size();
  // nodes: the bones (rest rotations identity), then the mesh node
  for (int i = 0; i < nb; i++) {
    ModelNode n;
    n.name = R.bones[i].name;
    n.parent = R.bones[i].parent;
    n.t = R.bones[i].pos - (n.parent >= 0 ? R.bones[n.parent].pos : vec3(0));
    out.nodes.push_back(n);
  }
  ModelNode mn;
  mn.name = "body";
  mn.mesh = 0;
  mn.skin = 0;
  out.nodes.push_back(mn);
  out.drawNodes = {nb};
  Skin sk;
  sk.name = "creature";
  for (int i = 0; i < nb; i++) {
    sk.joints.push_back(i);
    sk.inverseBind.push_back(glm::translate(mat4(1), -R.bones[i].pos));
  }
  out.skins.push_back(sk);
  MeshBuild M;
  buildMesh(B, M);
  out.verts = std::move(M.v);
  ModelMesh mesh;
  mesh.name = "body";
  auto prim = [&](std::vector<u32>& idx, int mat) {
    if (idx.empty()) return;
    Primitive p;
    p.firstIndex = (u32)out.indices.size();
    p.indexCount = (u32)idx.size();
    p.material = mat;
    p.skinned = true;
    p.bmin = vec3(1e30f), p.bmax = vec3(-1e30f);
    for (u32 i : idx) p.bmin = glm::min(p.bmin, out.verts[i].pos), p.bmax = glm::max(p.bmax, out.verts[i].pos);
    out.indices.insert(out.indices.end(), idx.begin(), idx.end());
    mesh.prims.push_back(p);
  };
  prim(M.skin, 0);
  prim(M.membrane, 1);
  out.meshes.push_back(mesh);
  PbrMaterial skin;
  skin.name = "skin";
  skin.metallic = 0, skin.roughness = 0.72f;
  PbrMaterial memb = skin;
  memb.name = "membrane";
  memb.doubleSided = true;
  memb.roughness = 0.6f;
  out.materials = {skin, memb};
  out.images.push_back(skinImage(B));
  out.images.back().clamp = true;
  out.materialImage = {0, 0};
  bakeClips(B, out.clips);
  double ms = (nowSeconds() - t0) * 1000;
  lifeNoteGenerated(true, ms);
  KLOG("life: creature %s (%s %s): %d bones, %zu triangles, %zu clips, %.1f ms", path.c_str(), B.sp.name.c_str(), bodyPlanName(plan), nb, out.indices.size() / 3,
       out.clips.size(), ms);
  return true;
}

void lifeRegisterCreatures() { assetsAddModelProvider("life", provideCreature); }

}  // namespace kosmos
