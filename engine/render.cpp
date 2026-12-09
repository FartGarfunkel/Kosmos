// render.cpp: OpenGL 4.5 renderer. See render.h.
#include "render.h"

#include <glad/gl.h>

#include <algorithm>

#include "planet.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace kosmos {

// ---- camera ---------------------------------------------------------------------------------------------------------
mat4 Camera::proj(float aspect) const {
  float f = 1.0f / std::tan(fovY * 0.5f);
  mat4 p(0.0f);
  p[0][0] = f / aspect;
  p[1][1] = f;
  p[2][3] = -1.0f;
  p[3][2] = nearZ;   // reversed-Z, infinite far: depth = near / distance
  return p;
}
mat4 Camera::view() const { return mat4(glm::transpose(mat3(glm::mat3_cast(rot)))); }

// ---- view targets ---------------------------------------------------------------------------------------------------
void ViewTarget::destroy() {
  if (fbo) glDeleteFramebuffers(1, &fbo);
  if (outFbo) glDeleteFramebuffers(1, &outFbo);
  GLuint t[3] = {color, depth, outTex};
  glDeleteTextures(3, t);
  fbo = outFbo = color = depth = outTex = 0;
  size = ivec2(0);
}
void ViewTarget::resize(ivec2 s) {
  s = glm::max(s, ivec2(8));
  if (s == size && fbo) return;
  destroy();
  size = s;
  glCreateTextures(GL_TEXTURE_2D, 1, &color);
  glTextureStorage2D(color, 1, GL_RGBA16F, s.x, s.y);
  glCreateTextures(GL_TEXTURE_2D, 1, &depth);
  glTextureStorage2D(depth, 1, GL_DEPTH_COMPONENT32F, s.x, s.y);
  for (GLuint t : {color, depth}) {
    glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTextureParameteri(t, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(t, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
  glCreateFramebuffers(1, &fbo);
  glNamedFramebufferTexture(fbo, GL_COLOR_ATTACHMENT0, color, 0);
  glNamedFramebufferTexture(fbo, GL_DEPTH_ATTACHMENT, depth, 0);
  glCreateTextures(GL_TEXTURE_2D, 1, &outTex);
  glTextureStorage2D(outTex, 1, GL_RGBA8, s.x, s.y);
  glTextureParameteri(outTex, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTextureParameteri(outTex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glCreateFramebuffers(1, &outFbo);
  glNamedFramebufferTexture(outFbo, GL_COLOR_ATTACHMENT0, outTex, 0);
}

// ---- shaders --------------------------------------------------------------------------------------------------------
struct Shader {
  std::string name;
  GLuint prog = 0;
  std::unordered_map<std::string, GLint> locs;
  std::vector<std::string> files;
  std::vector<i64> mtimes;
  GLint loc(const char* n) {
    auto it = locs.find(n);
    if (it != locs.end()) return it->second;
    GLint l = glGetUniformLocation(prog, n);
    locs[n] = l;
    return l;
  }
  void set(const char* n, float v) { glProgramUniform1f(prog, loc(n), v); }
  void set(const char* n, int v) { glProgramUniform1i(prog, loc(n), v); }
  void set(const char* n, vec2 v) { glProgramUniform2fv(prog, loc(n), 1, &v.x); }
  void set(const char* n, vec3 v) { glProgramUniform3fv(prog, loc(n), 1, &v.x); }
  void set(const char* n, vec4 v) { glProgramUniform4fv(prog, loc(n), 1, &v.x); }
  void set(const char* n, const mat3& m) { glProgramUniformMatrix3fv(prog, loc(n), 1, GL_FALSE, &m[0][0]); }
  void set(const char* n, const mat4& m) { glProgramUniformMatrix4fv(prog, loc(n), 1, GL_FALSE, &m[0][0]); }
};

static bool loadSource(const std::string& file, std::string& out, std::vector<std::string>& deps, int depth) {
  std::string src;
  if (depth > 8 || !readFile(file, src)) return false;
  deps.push_back(file);
  size_t pos = 0;
  while (pos < src.size()) {
    size_t e = src.find('\n', pos);
    if (e == std::string::npos) e = src.size();
    std::string line = src.substr(pos, e - pos);
    if (line.rfind("#include", 0) == 0) {
      auto a = line.find('"'), b = line.rfind('"');
      std::string inc = line.substr(a + 1, b - a - 1);
      if (!loadSource(paths::shader(inc), out, deps, depth + 1)) return false;
    } else out += line + "\n";
    pos = e + 1;
  }
  return true;
}

static bool compileShader(Shader& sh, std::string& log) {
  std::string src;
  std::vector<std::string> deps;
  if (!loadSource(paths::shader(sh.name + ".glsl"), src, deps, 0)) {
    log += "shader " + sh.name + ": cannot read\n";
    return false;
  }
  bool geom = src.find("#ifdef GEOMETRY") != std::string::npos;
  std::vector<GLuint> stages;
  bool ok = true;
  auto stage = [&](GLenum type, const char* def) {
    std::string full = std::string("#version 450 core\n#define ") + def + "\n" + src;
    GLuint s = glCreateShader(type);
    const char* p = full.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    GLint good = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &good);
    if (!good) {
      char buf[4096];
      glGetShaderInfoLog(s, sizeof buf, nullptr, buf);
      log += "shader " + sh.name + " (" + def + "):\n" + buf;
      ok = false;
    }
    stages.push_back(s);
  };
  stage(GL_VERTEX_SHADER, "VERTEX");
  if (geom) stage(GL_GEOMETRY_SHADER, "GEOMETRY");
  stage(GL_FRAGMENT_SHADER, "FRAGMENT");
  GLuint prog = 0;
  if (ok) {
    prog = glCreateProgram();
    for (GLuint s : stages) glAttachShader(prog, s);
    glLinkProgram(prog);
    GLint good = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &good);
    if (!good) {
      char buf[4096];
      glGetProgramInfoLog(prog, sizeof buf, nullptr, buf);
      log += "shader " + sh.name + " link:\n" + buf;
      glDeleteProgram(prog);
      prog = 0;
      ok = false;
    }
  }
  for (GLuint s : stages) glDeleteShader(s);
  sh.files = deps;
  sh.mtimes.clear();
  for (auto& f : deps) sh.mtimes.push_back(fileMTime(f));
  if (!ok) return false;   // keep the old program running
  if (sh.prog) glDeleteProgram(sh.prog);
  sh.prog = prog;
  sh.locs.clear();
  return true;
}

// ---- meshes ---------------------------------------------------------------------------------------------------------
struct GpuMesh {
  GLuint vbo = 0, ibo = 0;
  u32 count = 0, solid = 0;
  size_t bytes = 0;
  bool live = false;
};

struct DLine {
  dvec3 a, b;
  vec4 c;
};
struct LineVert {
  vec3 p;
  vec4 c;
};

struct Renderer::Impl {
  std::vector<GpuMesh> meshes{1};
  std::vector<u32> freeSlots;
  GLuint vao = 0, lineVao = 0, lineVbo = 0, emptyVao = 0, matUbo = 0;
  size_t lineCap = 0;
  u64 matVersion = 0;
  Shader voxel{"voxel"}, lines{"lines"}, post{"post"};
  std::vector<DLine> dlines;
  double nextPoll = 0;
  GLuint query[2] = {0, 0};
  int qi = 0;
  bool qpending[2] = {false, false};
};

static void uploadMaterials(Renderer::Impl& I) {
  auto& M = materials();
  struct { vec4 c[64], c2[64], p[64]; } ub{};
  for (int i = 0; i < M.count() && i < 64; i++) {
    const Material& m = M[i];
    ub.c[i] = vec4(m.color, m.roughness);
    ub.c2[i] = vec4(m.color2, m.emissive);
    ub.p[i] = vec4(m.noiseScale, m.ore ? 1.f : 0.f, m.planetTint ? 1.f : 0.f, m.hardness);
  }
  glNamedBufferSubData(I.matUbo, 0, sizeof ub, &ub);
  I.matVersion = M.version();
}

static MeshData boxMesh() {
  MeshData m;
  for (int f = 0; f < 6; f++) {
    int a = f >> 1;
    float s = (f & 1) ? -1.f : 1.f;
    int b = (a + 1) % 3, c = (a + 2) % 3;
    vec3 n(0);
    n[a] = s;
    u32 base = (u32)m.verts.size();
    for (int q = 0; q < 4; q++) {
      vec3 p;
      p[a] = s;
      p[b] = (q == 1 || q == 2) ? 1.f : -1.f;
      p[c] = (q >= 2) ? 1.f : -1.f;
      m.verts.push_back({p.x, p.y, p.z, packNormal(n), 0, 255, 0, 0});
    }
    if (s > 0) m.indices.insert(m.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    else m.indices.insert(m.indices.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
  }
  m.solidIndexCount = (u32)m.indices.size();
  m.bmin = vec3(-1);
  m.bmax = vec3(1);
  return m;
}
static MeshData sphereMesh() {
  MeshData m;
  const int SL = 32, ST = 16;
  for (int j = 0; j <= ST; j++)
    for (int i = 0; i <= SL; i++) {
      float th = float(PI) * j / ST, ph = float(TAU) * i / SL;
      vec3 p(std::sin(th) * std::cos(ph), std::cos(th), std::sin(th) * std::sin(ph));
      m.verts.push_back({p.x, p.y, p.z, packNormal(p), 0, 255, 0, 0});
    }
  for (int j = 0; j < ST; j++)
    for (int i = 0; i < SL; i++) {
      u32 a = j * (SL + 1) + i, b = a + SL + 1;
      m.indices.insert(m.indices.end(), {a, a + 1, b, a + 1, b + 1, b});
    }
  m.solidIndexCount = (u32)m.indices.size();
  m.bmin = vec3(-1);
  m.bmax = vec3(1);
  return m;
}

bool Renderer::init() {
  impl_ = new Impl();
  auto& I = *impl_;
  glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
  glCreateVertexArrays(1, &I.vao);
  glEnableVertexArrayAttrib(I.vao, 0);
  glVertexArrayAttribFormat(I.vao, 0, 3, GL_FLOAT, GL_FALSE, 0);
  glVertexArrayAttribBinding(I.vao, 0, 0);
  glEnableVertexArrayAttrib(I.vao, 1);
  glVertexArrayAttribFormat(I.vao, 1, 4, GL_INT_2_10_10_10_REV, GL_TRUE, 12);
  glVertexArrayAttribBinding(I.vao, 1, 0);
  glEnableVertexArrayAttrib(I.vao, 2);
  glVertexArrayAttribIFormat(I.vao, 2, 4, GL_UNSIGNED_BYTE, 16);
  glVertexArrayAttribBinding(I.vao, 2, 0);
  glCreateVertexArrays(1, &I.lineVao);
  glEnableVertexArrayAttrib(I.lineVao, 0);
  glVertexArrayAttribFormat(I.lineVao, 0, 3, GL_FLOAT, GL_FALSE, 0);
  glVertexArrayAttribBinding(I.lineVao, 0, 0);
  glEnableVertexArrayAttrib(I.lineVao, 1);
  glVertexArrayAttribFormat(I.lineVao, 1, 4, GL_FLOAT, GL_FALSE, 12);
  glVertexArrayAttribBinding(I.lineVao, 1, 0);
  glCreateVertexArrays(1, &I.emptyVao);
  glCreateBuffers(1, &I.matUbo);
  glNamedBufferStorage(I.matUbo, sizeof(vec4) * 64 * 3, nullptr, GL_DYNAMIC_STORAGE_BIT);
  glCreateQueries(GL_TIME_ELAPSED, 2, I.query);
  reloadShaders();
  unitBox_ = createMesh(boxMesh());
  unitSphere_ = createMesh(sphereMesh());
  return I.voxel.prog && I.post.prog && I.lines.prog;
}

void Renderer::shutdown() {
  if (!impl_) return;
  for (size_t i = 1; i < impl_->meshes.size(); i++) destroyMesh((u32)i);
  delete impl_;
  impl_ = nullptr;
}

void Renderer::reloadShaders() {
  if (!impl_) return;   // (no GL context: a dedicated server)
  auto& I = *impl_;
  std::string log;
  int ok = 0;
  for (Shader* s : {&I.voxel, &I.lines, &I.post}) ok += compileShader(*s, log);
  shaderLog_ = log;
  if (!log.empty()) KERR("%s", log.c_str());
  KLOG("shaders: %d/3 compiled", ok);
}

void Renderer::pollShaderChanges() {
  if (!impl_) return;
  auto& I = *impl_;
  double t = nowSeconds();
  if (t < I.nextPoll) return;
  I.nextPoll = t + 0.3;
  for (Shader* s : {&I.voxel, &I.lines, &I.post})
    for (size_t i = 0; i < s->files.size(); i++)
      if (fileMTime(s->files[i]) != s->mtimes[i]) {
        std::string log;
        bool ok = compileShader(*s, log);
        shaderLog_ = log;
        if (ok) KLOG("shader %s reloaded", s->name.c_str());
        else KERR("%s", log.c_str());
        break;
      }
}

u32 Renderer::createMesh(const MeshData& m) {
  if (m.indices.empty() || !impl_) return 0;
  auto& I = *impl_;
  u32 h;
  if (!I.freeSlots.empty()) {
    h = I.freeSlots.back();
    I.freeSlots.pop_back();
  } else {
    h = (u32)I.meshes.size();
    I.meshes.emplace_back();
  }
  GpuMesh& g = I.meshes[h];
  glCreateBuffers(1, &g.vbo);
  glNamedBufferStorage(g.vbo, m.verts.size() * sizeof(VoxelVertex), m.verts.data(), 0);
  glCreateBuffers(1, &g.ibo);
  glNamedBufferStorage(g.ibo, m.indices.size() * 4, m.indices.data(), 0);
  g.count = (u32)m.indices.size();
  g.solid = m.solidIndexCount ? m.solidIndexCount : g.count;
  g.bytes = m.verts.size() * sizeof(VoxelVertex) + m.indices.size() * 4;
  g.live = true;
  meshBytes_ += g.bytes;
  return h;
}

void Renderer::destroyMesh(u32 h) {
  if (!impl_ || !h || h >= impl_->meshes.size() || !impl_->meshes[h].live) return;
  GpuMesh& g = impl_->meshes[h];
  glDeleteBuffers(1, &g.vbo);
  glDeleteBuffers(1, &g.ibo);
  meshBytes_ -= g.bytes;
  g = GpuMesh{};
  impl_->freeSlots.push_back(h);
}

// ---- debug lines ----------------------------------------------------------------------------------------------------
void Renderer::line(dvec3 a, dvec3 b, vec4 c) {
  if (impl_) impl_->dlines.push_back({a, b, c});
}
void Renderer::box(dvec3 center, dquat rot, vec3 h, vec4 c) {
  dvec3 p[8];
  for (int i = 0; i < 8; i++) p[i] = center + rot * dvec3((i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z);
  const int e[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
  for (auto& k : e) line(p[k[0]], p[k[1]], c);
}
void Renderer::circle(dvec3 c, dvec3 n, double r, vec4 col, int seg) {
  n = glm::normalize(n);
  dvec3 a = glm::normalize(glm::cross(n, std::abs(n.y) < 0.9 ? dvec3(0, 1, 0) : dvec3(1, 0, 0)));
  dvec3 b = glm::cross(n, a);
  dvec3 prev = c + a * r;
  for (int i = 1; i <= seg; i++) {
    double t = TAU * i / seg;
    dvec3 p = c + (a * std::cos(t) + b * std::sin(t)) * r;
    line(prev, p, col);
    prev = p;
  }
}
void Renderer::polyline(const std::vector<dvec3>& pts, vec4 c, bool closed) {
  for (size_t i = 1; i < pts.size(); i++) line(pts[i - 1], pts[i], c);
  if (closed && pts.size() > 2) line(pts.back(), pts.front(), c);
}
void Renderer::endFrame() {
  if (impl_) impl_->dlines.clear();
}

// ---- rendering ------------------------------------------------------------------------------------------------------
struct Frustum {
  vec4 pl[6];
  void from(const mat4& m) {
    for (int i = 0; i < 4; i++) {
      pl[0][i] = m[i][3] + m[i][0];
      pl[1][i] = m[i][3] - m[i][0];
      pl[2][i] = m[i][3] + m[i][1];
      pl[3][i] = m[i][3] - m[i][1];
      pl[4][i] = m[i][3] - m[i][2];   // reversed-Z near plane (z <= w)
      pl[5][i] = m[i][2];             // far: z >= 0 (infinite, never culls much)
    }
    for (auto& p : pl) p /= glm::length(vec3(p));
  }
  bool sphere(vec3 c, float r) const {
    for (int i = 0; i < 5; i++)
      if (glm::dot(vec3(pl[i]), c) + pl[i].w < -r) return false;
    return true;
  }
};

void Renderer::render(ViewTarget& vt, const Camera& cam, const FrameScene& sc, const RenderSettings& rs) {
  if (!impl_) return;
  auto& I = *impl_;
  if (materials().version() != I.matVersion) uploadMaterials(I);
  double lastGpu = stats.gpuMs;
  stats = RenderStats{};
  stats.gpuMs = lastGpu;
  // GPU time of the previous use of this query
  int q = I.qi;
  I.qi ^= 1;
  if (I.qpending[q]) {
    GLuint64 ns = 0;
    GLint avail = 0;
    glGetQueryObjectiv(I.query[q], GL_QUERY_RESULT_AVAILABLE, &avail);
    if (avail) {
      glGetQueryObjectui64v(I.query[q], GL_QUERY_RESULT, &ns);
      stats.gpuMs = ns / 1e6;
      I.qpending[q] = false;
    }
  }
  if (!I.qpending[q]) glBeginQuery(GL_TIME_ELAPSED, I.query[q]);

  float aspect = vt.size.x / float(std::max(vt.size.y, 1));
  mat4 P = cam.proj(aspect), V = cam.view(), VP = P * V;
  Frustum fr;
  fr.from(VP);
  glBindFramebuffer(GL_FRAMEBUFFER, vt.fbo);
  glViewport(0, 0, vt.size.x, vt.size.y);
  float clearC[4] = {0, 0, 0, 1}, clearD = 0.0f;
  glClearNamedFramebufferfv(vt.fbo, GL_COLOR, 0, clearC);
  glClearNamedFramebufferfv(vt.fbo, GL_DEPTH, 0, &clearD);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);
  glDepthMask(GL_TRUE);
  glEnable(GL_CULL_FACE);
  glDisable(GL_BLEND);
  if (rs.wireframe) glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);

  const StarDraw* sun = sc.stars.empty() ? nullptr : &sc.stars[0];
  vec3 sunCol = sun ? sun->color * sun->intensity : vec3(0);
  Shader& S = I.voxel;
  glUseProgram(S.prog);
  glBindVertexArray(I.vao);
  glBindBufferBase(GL_UNIFORM_BUFFER, 0, I.matUbo);
  S.set("uViewProj", VP);
  S.set("uSunColor", sunCol * 0.05f);
  S.set("uAmbient", rs.ambient);
  S.set("uDebugView", rs.debugView);

  auto drawMesh = [&](u32 h, bool skirts) {
    if (!h || h >= I.meshes.size()) return;
    GpuMesh& g = I.meshes[h];
    glVertexArrayVertexBuffer(I.vao, 0, g.vbo, 0, sizeof(VoxelVertex));
    glVertexArrayElementBuffer(I.vao, g.ibo);
    glDrawElements(GL_TRIANGLES, g.solid, GL_UNSIGNED_INT, nullptr);   // the surface, back faces culled
    stats.drawCalls++;
    stats.triangles += g.solid / 3;
    if (skirts && g.count > g.solid) {   // the skirts, both sides
      glDisable(GL_CULL_FACE);
      glDrawElements(GL_TRIANGLES, g.count - g.solid, GL_UNSIGNED_INT, (void*)(uintptr_t)(g.solid * 4));
      glEnable(GL_CULL_FACE);
      stats.drawCalls++;
    }
  };

  // terrain
  std::vector<TerrainDraw> td;
  S.set("uMode", 0);
  S.set("uSelected", 0.0f);
  for (auto& pd : sc.planets) {
    if (!pd.terrain) continue;
    dvec3 upW = pd.terrainRot * dvec3(0, 1, 0);
    // "up" in the shader comes from the planet's centre; a flat world uses a point far below its terrain
    vec3 pc = pd.flat ? vec3(pd.terrainPos - upW * 1.0e7 - cam.pos) : vec3(pd.center - cam.pos);
    vec3 sunDir = sun ? vec3(glm::normalize(sun->center - pd.center)) : vec3(0, 1, 0);
    S.set("uPlanetCenter", pc);
    S.set("uSunDir", sunDir);
    S.set("uSkyColor", (pd.atmosphere ? pd.rayleigh * 0.35f + vec3(0.05f) : vec3(0.03f)) * (sun ? sun->intensity * 0.05f : 0.0f));
    glProgramUniform3fv(S.prog, S.loc("uPalette"), 5, &pd.palette[0].x);
    S.set("uBlocks", pd.terrain->params().style == TerrainStyle::Blocks ? 1 : 0);
    mat3 R = mat3(glm::mat3_cast(pd.terrainRot));
    td.clear();
    pd.terrain->collect(td);
    for (auto& t : td) {
      dvec3 originW = pd.terrainPos + pd.terrainRot * t.origin - cam.pos;
      mat4 M = mat4(R);
      M[3] = vec4(vec3(originW), 1.0f);
      vec3 bc = vec3(M * vec4((t.bmin + t.bmax) * 0.5f, 1.0f));
      float br = glm::length(t.bmax - t.bmin) * 0.5f + t.voxel * 2;
      if (!fr.sphere(bc, br)) {
        stats.chunksCulled++;
        continue;
      }
      S.set("uModel", M);
      S.set("uLocalOrigin", vec3(t.origin));
      S.set("uLevel", t.level);
      drawMesh(t.mesh, rs.skirts);
      stats.chunksDrawn++;
      if (rs.showChunkBounds) {
        vec3 h = (t.bmax - t.bmin) * 0.5f;
        box(pd.terrainPos + pd.terrainRot * (t.origin + dvec3((t.bmin + t.bmax) * 0.5f)), pd.terrainRot, h, vec4(0.2f, 1, 0.4f, 1));
      }
    }
  }
  // grids and props
  S.set("uMode", 1);
  S.set("uBlocks", 0);
  for (auto& md : sc.meshes) {
    if (!md.mesh) continue;
    const PlanetDraw* near = nullptr;
    double best = 1e300;
    for (auto& pd : sc.planets) {
      double d = pd.flat ? 0.0 : glm::distance(pd.center, md.pos) - pd.radius;
      if (d < best) best = d, near = &pd;
    }
    vec3 pc = !near ? vec3(0, -1e6f, 0) : near->flat ? vec3(near->terrainPos - near->terrainRot * dvec3(0, 1e7, 0) - cam.pos) : vec3(near->center - cam.pos);
    S.set("uPlanetCenter", pc);
    S.set("uSunDir", sun ? vec3(glm::normalize(sun->center - md.pos)) : vec3(0, 1, 0));
    S.set("uSkyColor", (near && near->atmosphere ? near->rayleigh * 0.35f + vec3(0.05f) : vec3(0.03f)) * (sun ? sun->intensity * 0.05f : 0.0f));
    mat4 M = glm::scale(mat4(mat3(glm::mat3_cast(md.rot))), md.scale);
    M[3] = vec4(vec3(md.pos - cam.pos), 1.0f);
    S.set("uModel", M);
    S.set("uLocalOrigin", vec3(0));
    S.set("uTint", md.tint);
    S.set("uSelected", md.entity && md.entity == sc.selected ? 1.0f : 0.0f);
    drawMesh(md.mesh, false);
  }
  if (rs.wireframe) glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

  // debug lines
  if (!I.dlines.empty()) {
    std::vector<LineVert> lv;
    lv.reserve(I.dlines.size() * 2);
    for (auto& l : I.dlines) {
      lv.push_back({vec3(l.a - cam.pos), l.c});
      lv.push_back({vec3(l.b - cam.pos), l.c});
    }
    size_t bytes = lv.size() * sizeof(LineVert);
    if (bytes > I.lineCap) {
      if (I.lineVbo) glDeleteBuffers(1, &I.lineVbo);
      glCreateBuffers(1, &I.lineVbo);
      I.lineCap = std::max<size_t>(bytes * 2, 1 << 16);
      glNamedBufferStorage(I.lineVbo, I.lineCap, nullptr, GL_DYNAMIC_STORAGE_BIT);
    }
    glNamedBufferSubData(I.lineVbo, 0, bytes, lv.data());
    glUseProgram(I.lines.prog);
    I.lines.set("uViewProj", VP);
    glBindVertexArray(I.lineVao);
    glVertexArrayVertexBuffer(I.lineVao, 0, I.lineVbo, 0, sizeof(LineVert));
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    glDrawArrays(GL_LINES, 0, (GLsizei)lv.size());
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
  }

  // post: sky, oceans, atmospheres, tonemap -> outTex
  glBindFramebuffer(GL_FRAMEBUFFER, vt.outFbo);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  Shader& Pp = I.post;
  glUseProgram(Pp.prog);
  glBindTextureUnit(0, vt.color);
  glBindTextureUnit(1, vt.depth);
  Pp.set("uCamRot", mat3(glm::mat3_cast(cam.rot)));
  float th = std::tan(cam.fovY * 0.5f);
  Pp.set("uTan", vec2(th * aspect, th));
  Pp.set("uNear", cam.nearZ);
  Pp.set("uExposure", rs.exposure);
  Pp.set("uStars", rs.stars ? 1 : 0);
  Pp.set("uAtmos", rs.atmosphere ? 1 : 0);
  Pp.set("uTime", (float)std::fmod(sc.time, 10000.0));
  Pp.set("uSunPos", sun ? vec3(sun->center - cam.pos) : vec3(0, 1e9f, 0));
  Pp.set("uSunRadius", sun ? (float)sun->radius : 1.0f);
  Pp.set("uSunColor", sunCol);
  // planets far to near (the shader composites in this order), at most 8
  std::vector<const PlanetDraw*> pl;
  for (auto& p : sc.planets) pl.push_back(&p);
  std::sort(pl.begin(), pl.end(), [&](auto a, auto b) { return glm::distance2(a->center, cam.pos) < glm::distance2(b->center, cam.pos); });
  if (pl.size() > 8) pl.resize(8);
  std::reverse(pl.begin(), pl.end());
  vec4 A[8], B[8], Ry[8], W[8];
  mat3 Rot[8];
  for (size_t i = 0; i < pl.size(); i++) {
    const PlanetDraw& p = *pl[i];
    if (p.flat) {   // see post.glsl: origin, atmosphere height, sea level, kind 2
      A[i] = vec4(vec3(p.terrainPos - cam.pos), 0.0f);
      B[i] = vec4(p.atmosphere ? (float)p.atmoRadius : 0.f, (float)(p.seaRadius), 2.0f, p.atmoDensity);
      Rot[i] = mat3(glm::mat3_cast(p.terrainRot));
    } else {
      A[i] = vec4(vec3(p.center - cam.pos), (float)p.radius);
      B[i] = vec4(p.atmosphere ? (float)p.atmoRadius : 0.f, p.ocean ? (float)p.seaRadius : 0.f, p.gasGiant ? 1.f : 0.f, p.atmoDensity);
      Rot[i] = mat3(glm::mat3_cast(p.rot));
    }
    Ry[i] = vec4(p.rayleigh, p.mie);
    W[i] = vec4(p.waterColor, p.ocean ? 1.f : 0.f);
  }
  Pp.set("uPlanetCount", (int)pl.size());
  if (!pl.empty()) {
    glProgramUniform4fv(Pp.prog, Pp.loc("uPlanet"), (GLsizei)pl.size(), &A[0].x);
    glProgramUniform4fv(Pp.prog, Pp.loc("uPlanetB"), (GLsizei)pl.size(), &B[0].x);
    glProgramUniform4fv(Pp.prog, Pp.loc("uRayleigh"), (GLsizei)pl.size(), &Ry[0].x);
    glProgramUniform4fv(Pp.prog, Pp.loc("uWater"), (GLsizei)pl.size(), &W[0].x);
    glProgramUniformMatrix3fv(Pp.prog, Pp.loc("uPlanetRot"), (GLsizei)pl.size(), GL_FALSE, &Rot[0][0][0]);
  }
  glBindVertexArray(I.emptyVao);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  if (!I.qpending[q]) {
    glEndQuery(GL_TIME_ELAPSED);
    I.qpending[q] = true;
  }
}

void Renderer::blitToScreen(const ViewTarget& vt, ivec2 screen, ivec4 r) {
  if (!impl_) return;
  glBlitNamedFramebuffer(vt.outFbo, 0, 0, 0, vt.size.x, vt.size.y, r.x, r.y, r.x + r.z, r.y + r.w, GL_COLOR_BUFFER_BIT, GL_LINEAR);
}

bool Renderer::screenshot(const ViewTarget& vt, const std::string& path) {
  if (!impl_ || !vt.outTex) return false;
  int w = vt.size.x, h = vt.size.y;
  std::vector<u8> px((size_t)w * h * 4), flip((size_t)w * h * 4);
  glGetTextureImage(vt.outTex, 0, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)px.size(), px.data());
  for (int y = 0; y < h; y++) memcpy(&flip[(size_t)y * w * 4], &px[(size_t)(h - 1 - y) * w * 4], (size_t)w * 4);
  for (size_t i = 3; i < flip.size(); i += 4) flip[i] = 255;
  writeFile(path, "");   // makes the folder
  bool ok = stbi_write_png(path.c_str(), w, h, 4, flip.data(), w * 4) != 0;
  if (ok) KLOG("screenshot: %s (%dx%d)", path.c_str(), w, h);
  return ok;
}

Renderer& renderer() {
  static Renderer r;
  return r;
}

}  // namespace kosmos
