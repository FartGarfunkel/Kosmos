// tint_mask.surface.glsl: (polishA) a character part's colour slot (engine/character.cpp): the MeshRenderer's tint
// applies only where the mask is white (a shirt's cloth, not its buttons; hair, not the hair band).
uniform sampler2D mask;   // texture linear: white = takes the tint, black = keeps its own colour
void surface(inout Surface s, SurfaceIn i) {
  vec3 t = max(i.tint.rgb, vec3(1e-3));
  vec3 own = s.albedo / t;   // (the standard material has already multiplied the tint in)
  float m = texture(mask, i.uv).r;
  s.albedo = own * mix(vec3(1.0), i.tint.rgb, m);
}
