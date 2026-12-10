// world_internal.h: pieces shared by spline.cpp and road.cpp (not for game code): the polyline terrain shaper and the
// profile extrusion that turns a sampled curve into road/river/rail meshes with repeated props.
#pragma once
#include "world.h"

namespace kosmos {

// A corridor along a polyline that pulls the ground to a target height (roads, rivers): flat across `half` metres
// either side of the centre (minus a parabolic channel of `depth` for rivers), blending back to the terrain over
// `fall` metres. Points are base-surface points (plane: (x, 0, z); sphere: dir * radius) with their target heights.
struct PolylineShaper : TerrainShaper {
  struct Pt {
    dvec3 q{0};        // base-surface point under the centre line
    double h = 0;      // target ground height above the base surface
    float half = 4;    // flat half-width, metres
    float fall = 6;    // blend width, metres
    float depth = 0;   // channel depth at the centre (rivers)
  };
  std::vector<Pt> pts;
  bool plane = true;
  bool closed = false;
  void build();   // after filling pts: bounds and the segment grid
  bool sample(dvec3 q, float& height, float& w) const override;
  bool touches(dvec3 boxLo, dvec3 boxHi) const override;
 private:
  double cell_ = 32;
  std::unordered_map<u64, std::vector<u32>> grid_;
  u64 cellKey(i64 x, i64 y, i64 z) const;
};

// one baked point of a curve in the frame meshes are built in (terrain-local): the road surface centre
struct RibbonSample {
  dvec3 pos{0}, tangent{0, 0, -1}, up{0, 1, 0}, right{1, 0, 0};
  double dist = 0;     // arc length (absolute: repeats line up across pieces)
  float width = 1;     // width multiplier
};
struct ProfileSpec {
  SplineProfile profile = SplineProfile::Road;
  float width = 7, shoulder = 1, thickness = 0.5f, uvTiling = 1;
  int lanes = 2;
  SplineRepeat repeat = SplineRepeat::None;
  float spacing = 4, offset = 0;
  bool both = false;
};
// the cross-section swept along samples [first, last] (vertices relative to `origin`)
void extrudeProfile(const std::vector<RibbonSample>& s, size_t first, size_t last, const ProfileSpec& p, dvec3 origin, WMesh& out);
// repeated props at arc distances k * spacing within [from, to): geometry into `out` (posts, fences, poles, guard
// rails, rail sleepers) or instances for a model (`inst`, relative to `origin`, frame rotation = identity)
void addRepeats(const std::vector<RibbonSample>& s, const ProfileSpec& p, double from, double to, dvec3 origin, WMesh& out,
                std::vector<WInstance>* inst);
// a frame along the samples at arc distance d (linear between samples)
RibbonSample ribbonAt(const std::vector<RibbonSample>& s, double d);
void addBox(WMesh& m, const mat4& xf, vec3 half, vec4 color, u8 mat);

}  // namespace kosmos
