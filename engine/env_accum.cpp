// env_accum.cpp: ground cover (stub while the rest compiles)
#include "env_internal.h"

namespace kosmos {
namespace envi {
void accumUpdate(const Scene&, Snap&, const std::vector<std::pair<u32, dvec3>>&, double) {}
float accumSnow(const Snap&, dvec3, float*) { return -1; }
float iceOnWater(dvec3) { return 0; }
void registerAccum() {}
json accumStats() { return json::object(); }
float climaticSnowpack(const WorldSnap&, dvec3, double) { return 0; }
}  // namespace envi
bool env::bindAccum(Shader&, const Camera&) { return false; }
}  // namespace kosmos
