// space.h: the universe above the planets.
//  - Orbit: Keplerian elements on rails (exact position at any time, no drift, time warp is free).
//  - Spin: a body's day and axial tilt.
//  - Galaxy: an endless procedural spiral galaxy. Stars live in 10-light-year cells hashed from the galaxy seed, so
//    any star can be regenerated from its 64-bit id alone. Spectral classes follow real stellar frequencies.
//  - SystemGen: builds a star system (star, planets, moons) as scene entities. Physics is real (inverse-square
//    gravity, Kepler's laws); distances and radii are scaled for play (SpaceScale) and can be dialled toward reality.
// Frames: y is up. An orbit's reference plane is xz.
#pragma once
#include "core.h"

namespace kosmos {

constexpr double LIGHT_YEAR = 9.4607e15;
constexpr double AU = 1.495978707e11;
constexpr double G_CONST = 6.674e-11;

double solveKepler(double M, double e);   // eccentric anomaly E from mean anomaly M (elliptic orbits, e < 1)

struct Orbit {
  double a = 1e6;      // semi-major axis, metres
  double e = 0;        // eccentricity (0 circle .. <1 ellipse)
  double inc = 0;      // inclination, radians
  double lan = 0;      // longitude of the ascending node, radians
  double argp = 0;     // argument of periapsis, radians
  double M0 = 0;       // mean anomaly at t = 0, radians
  double period(double mu) const { return TAU * std::sqrt(a * a * a / mu); }
  dvec3 position(double t, double mu) const;   // relative to the parent, inertial
  dvec3 velocity(double t, double mu) const;
  static Orbit fromState(dvec3 r, dvec3 v, double mu, double t);
  void points(double mu, int n, std::vector<dvec3>& out) const;   // the ellipse, for drawing
  json toJson() const;
  static Orbit fromJson(const json& j);
};

struct Spin {
  double period = 3600;   // seconds per turn (sidereal day); <0 retrograde
  double tilt = 0.4;      // axial tilt, radians
  double phase = 0;
  dquat rotation(double t) const;
};

// sphere of influence radius (Laplace): where the child's gravity dominates its parent's
inline double sphereOfInfluence(double a, double muChild, double muParent) { return a * std::pow(muChild / muParent, 0.4); }

// ---- stars and the galaxy -------------------------------------------------------------------------------------------
enum class StarClass : u8 { O, B, A, F, G, K, M, WhiteDwarf, Giant, COUNT };
const char* starClassName(StarClass c);
vec3 blackbodyColor(float kelvin);

struct StarInfo {
  u64 id = 0;                  // cell (3 x 20 bits) + index (4 bits): regenerates the star
  dvec3 posLy{0};              // galactic position, light years (galaxy centre at 0, disc in xz)
  StarClass cls = StarClass::G;
  float temperature = 5800;    // K
  float mass = 1;              // solar masses
  float radius = 1;            // solar radii
  float luminosity = 1;        // solar luminosities
  vec3 color{1};
  u64 seed = 0;
  std::string name;
};

class Galaxy {
 public:
  static constexpr double CELL_LY = 10.0;
  u64 seed = 0x4b6f736d6f73ULL;
  double radiusLy = 50000, thicknessLy = 1000, coreLy = 8000;
  int arms = 2;
  double density(dvec3 posLy) const;   // stars per cubic light year
  void starsInCell(i64 cx, i64 cy, i64 cz, std::vector<StarInfo>& out) const;
  std::vector<StarInfo> starsNear(dvec3 posLy, double radiusLy, size_t max = 4096) const;
  bool star(u64 id, StarInfo& out) const;
  StarInfo homeStar() const;   // a G-class star in a spiral arm, ~26,000 ly from the core
};

std::string makeName(u64 seed, int syllablesMin = 2, int syllablesMax = 3);

// game scale: real orbital mechanics with play-sized numbers (see docs/ARCHITECTURE.md "Scale")
struct SpaceScale {
  double metersPerAU = 6.0e5;      // 1 AU of a real system becomes this many metres
  double yearSeconds = 4 * 3600;   // a body at 1 AU round a 1-solar-mass star takes this long per orbit
  double planetRadiusMin = 900, planetRadiusMax = 3500;   // rocky planets, metres
  double surfaceGravity = 9.81;    // typical; each planet varies around it
  double dayMin = 20 * 60, dayMax = 90 * 60;
};

class Scene;
// Fills the scene with the system of `star` (clears what was there). Returns the id of the "home" planet entity.
u32 generateSystem(Scene& scene, const StarInfo& star, const SpaceScale& scale = {});

}  // namespace kosmos
