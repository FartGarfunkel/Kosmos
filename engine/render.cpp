// render.cpp: OpenGL 4.5 renderer. See render.h.
#include "render.h"

#include <algorithm>
#include <array>
#include <map>
#include <regex>
#include <set>

#include "assets.h"
#include "planet.h"
#include "render_impl.h"
#include "render_terrain.h"
#include "render_lighting.h"
#include "render_water.h"
#include "render_retro.h"   // (polishA)
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace kosmos {

// ---- camera ---------------------------------------------------------------------------------------------------------
mat4 Camera::proj(float aspect) const {
  if (ortho) {   // reversed-Z too: depth 1 at -orthoDepth (behind the eye), 0 at +orthoDepth
    float h = std::max(orthoHeight, 1e-4f) * 0.5f, n = -orthoDepth, fz = orthoDepth;
    mat4 p(1.0f);
    p[0][0] = 1.0f / (h * aspect);
    p[1][1] = 1.0f / h;
    p[2][2] = 1.0f / (fz - n);
    p[3][2] = fz / (fz - n);
    return p;
  }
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
  postDestroy(*this);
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
  // depth + an 8-bit stencil: bit 0 marks pixels whose surface takes no decals (characters; MeshRenderer.decals)
  glTextureStorage2D(depth, 1, GL_DEPTH32F_STENCIL8, s.x, s.y);
  for (GLuint t : {color, depth}) {
    glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTextureParameteri(t, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(t, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
  glCreateFramebuffers(1, &fbo);
  glNamedFramebufferTexture(fbo, GL_COLOR_ATTACHMENT0, color, 0);
  glNamedFramebufferTexture(fbo, GL_DEPTH_STENCIL_ATTACHMENT, depth, 0);
  glCreateTextures(GL_TEXTURE_2D, 1, &outTex);
  glTextureStorage2D(outTex, 1, GL_RGBA8, s.x, s.y);
  glTextureParameteri(outTex, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTextureParameteri(outTex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glCreateFramebuffers(1, &outFbo);
  glNamedFramebufferTexture(outFbo, GL_COLOR_ATTACHMENT0, outTex, 0);
  postResize(*this);
}

// ---- shaders --------------------------------------------------------------------------------------------------------
// (polishC: #line directives give every file its own GLSL source-string number, deps[n - 1], and its own line numbers,
// so compile errors point at the real file and line through #includes and the #version/#define preamble)
static const std::string* g_surface = nullptr;   // (polishC) the Shader being compiled's surface file, for "@surface"
static bool loadSource(const std::string& file, std::string& out, std::vector<std::string>& deps, int depth) {
  std::string src;
  if (depth > 8 || !readFile(file, src)) return false;
  int idx = (int)deps.size() + 1;
  deps.push_back(file);
  out += "#line 1 " + std::to_string(idx) + "\n";
  size_t pos = 0;
  int ln = 0;
  while (pos < src.size()) {
    size_t e = src.find('\n', pos);
    if (e == std::string::npos) e = src.size();
    std::string line = src.substr(pos, e - pos);
    ln++;
    if (line.rfind("#include", 0) == 0) {
      auto a = line.find('"'), b = line.rfind('"');
      std::string inc = line.substr(a + 1, b - a - 1);
      if (inc == "@surface") {   // (polishC) a material's own surface function (render_material.cpp); none: nothing
        if (g_surface && !g_surface->empty() && !loadSource(*g_surface, out, deps, depth + 1)) return false;
      } else if (!loadSource(paths::shader(inc), out, deps, depth + 1)) return false;
      out += "#line " + std::to_string(ln + 1) + " " + std::to_string(idx) + "\n";   // back in this file, after the include
    } else {
      out += line + "\n";
      // after a conditional: in again (a skipped block's lines, an include in it, are not counted the same way)
      size_t h = line.find_first_not_of(" \t");
      if (h != std::string::npos && line[h] == '#' && (line.find("endif", h) != std::string::npos || line.find("else", h) != std::string::npos || line.find("elif", h) != std::string::npos))
        out += "#line " + std::to_string(ln + 1) + " " + std::to_string(idx) + "\n";
    }
    pos = e + 1;
  }
  return true;
}

// a driver's compile log with "source:line" turned into "shaders/file.glsl:line:col: ..." (Mesa "2:14(7): error: ..",
// NVIDIA "2(14) : error C1008: ..", AMD "ERROR: 2:14: ..")
static std::string mapShaderLog(const std::string& log, const std::vector<std::string>& files) {
  std::string out;
  size_t p = 0;
  while (p < log.size()) {
    size_t e = log.find('\n', p);
    if (e == std::string::npos) e = log.size();
    std::string line = log.substr(p, e - p);
    p = e + 1;
    int n = -1, l = 0, c = 0, off = 0;
    std::string kind;
    if (sscanf(line.c_str(), "%d:%d(%d): %n", &n, &l, &c, &off) == 3 && off > 0) {}
    else if (n = -1, off = 0; sscanf(line.c_str(), "%d(%d) : %n", &n, &l, &off) == 2 && off > 0) {}
    else if (n = -1, off = 0; sscanf(line.c_str(), "ERROR: %d:%d: %n", &n, &l, &off) == 2 && off > 0) kind = "error: ";
    else if (n = -1, off = 0; sscanf(line.c_str(), "WARNING: %d:%d: %n", &n, &l, &off) == 2 && off > 0) kind = "warning: ";
    else n = -1;
    if (n >= 1 && n <= (int)files.size()) {
      std::string f = files[n - 1];
      if (f.rfind(paths::root() + "/", 0) == 0) f = f.substr(paths::root().size() + 1);
      out += f + ":" + std::to_string(l) + ":" + std::to_string(std::max(c, 1)) + ": " + kind + line.substr(off) + "\n";
    } else out += line + "\n";
  }
  return out;
}

// one file, every stage (#ifdef VERTEX/GEOMETRY/FRAGMENT, or COMPUTE alone); sh.defs picks a variant. The stages'
// full sources ("VERTEX", text), as the driver gets them: compileShader, and render.shaderdump for tools/shadercheck
static bool shaderSources(Shader& sh, std::vector<std::pair<const char*, std::string>>& out, std::vector<std::string>& deps, std::string& log) {
  std::string src;
  g_surface = &sh.surface;
  bool read = loadSource(paths::shader(sh.name + ".glsl"), src, deps, 0);
  g_surface = nullptr;
  if (!read) {
    log += "shader " + sh.name + ": cannot read" + (sh.surface.empty() ? "" : " (or " + sh.surface + ")") + "\n";
    return false;
  }
  // (a variant can do without the file's geometry stage: defs "NO_GEOMETRY")
  bool geom = src.find("#ifdef GEOMETRY") != std::string::npos && sh.defs.find("NO_GEOMETRY") == std::string::npos;
  bool compute = src.find("#ifdef COMPUTE") != std::string::npos;
  std::string defs;
  for (auto& w : splitWords(sh.defs)) defs += "#define " + w + "\n";
  auto stage = [&](const char* def) { out.push_back({def, std::string("#version 450 core\n#define ") + def + "\n" + defs + src}); };
  if (compute) stage("COMPUTE");
  else {
    stage("VERTEX");
    if (geom) stage("GEOMETRY");
    stage("FRAGMENT");
  }
  return true;
}

static std::map<std::string, std::array<std::string, 3>> g_variants;   // every variant compiled (render.shaderdump)
bool compileShader(Shader& sh, std::string& log) {
  g_variants[sh.name + "|" + sh.defs + "|" + sh.surface] = {sh.name, sh.defs, sh.surface};
  std::vector<std::pair<const char*, std::string>> srcs;
  std::vector<std::string> deps;
  if (!shaderSources(sh, srcs, deps, log)) return false;
  std::string label = sh.name + (sh.defs.empty() ? "" : ":" + sh.defs);
  std::vector<GLuint> stages;
  bool ok = true;
  for (auto& [def, full] : srcs) {
    GLenum type = !strcmp(def, "COMPUTE") ? GL_COMPUTE_SHADER : !strcmp(def, "VERTEX") ? GL_VERTEX_SHADER : !strcmp(def, "GEOMETRY") ? GL_GEOMETRY_SHADER : GL_FRAGMENT_SHADER;
    GLuint s = glCreateShader(type);
    const char* p = full.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    GLint good = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &good);
    if (!good) {
      char buf[4096];
      glGetShaderInfoLog(s, sizeof buf, nullptr, buf);
      log += "shader " + label + " (" + def + "):\n" + mapShaderLog(buf, deps);
      ok = false;
    }
    stages.push_back(s);
  }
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
      log += "shader " + label + " link:\n" + mapShaderLog(buf, deps);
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

static std::vector<std::function<void(std::vector<Shader*>&)>>& shaderSets() {
  static std::vector<std::function<void(std::vector<Shader*>&)>> v;
  return v;
}
void addShaderSet(std::function<void(std::vector<Shader*>&)> fn) { shaderSets().push_back(std::move(fn)); }

// (platform) every program variant compiled in this session (any subsystem's), each stage's full source to
// <dir>/<name>[.<defs>].<stage>.glsl, and <dir>/manifest.json: what tools/shadercheck compiles to SPIR-V (Vulkan rules)
json Renderer::dumpShaderSources(const std::string& dir) {
  json list = json::array();
  // + every program file this session did not compile, in its default variant (a file with stages that no other
  // shader #includes: lazily used ones such as clouds, particles, weather, decals, trails, ray-marched grids)
  auto all = g_variants;
  std::set<std::string> names, included;
  for (auto& [k, v] : all) names.insert(v[0]);
  std::vector<std::string> files = listDir(paths::root() + "/shaders");
  for (auto& f : files) {
    std::string t;
    if (!f.ends_with(".glsl") || !readFile(paths::shader(f), t)) continue;
    for (size_t p = t.find("#include \""); p != std::string::npos; p = t.find("#include \"", p + 1)) {
      size_t a = p + 10, e = t.find('"', a);
      if (e != std::string::npos) included.insert(t.substr(a, e - a));
    }
  }
  // the variants the engine's code names ("program", "DEFINES": every Shader / vfxShader declaration has that form;
  // dev builds have the source next to the data). CUSTOM_SURFACE ones need a material: only those compiled count
  std::map<std::string, std::vector<std::string>> named;
  for (auto& f : listDir(paths::root() + "/engine")) {
    std::string t;
    if (!(f.ends_with(".cpp") || f.ends_with(".h")) || !readFile(paths::root() + "/engine/" + f, t)) continue;
    static const std::regex pair("\"([a-z0-9_]+)\"\\s*,\\s*\"([A-Z0-9_ ]*)\"");
    for (std::sregex_iterator it(t.begin(), t.end(), pair), end; it != end; ++it)
      if ((*it)[2].str().find("CUSTOM_SURFACE") == std::string::npos) named[(*it)[1].str()].push_back((*it)[2].str());
  }
  for (auto& f : files) {
    std::string t, n = f.substr(0, f.size() - 5);
    if (!f.ends_with(".glsl") || included.count(f) || !readFile(paths::shader(f), t)) continue;
    if (t.find("#ifdef VERTEX") == std::string::npos && t.find("#ifdef COMPUTE") == std::string::npos) continue;
    std::vector<std::string> defs = named.count(n) ? named[n] : std::vector<std::string>{""};
    if (!named.count(n) && names.count(n)) continue;   // (compiled, and nothing else named)
    for (auto& d : defs) all.emplace(n + "|" + d + "|", std::array<std::string, 3>{n, d, ""});
  }
  for (auto& [key, v] : all) {
    Shader tmp(v[0].c_str(), v[1].c_str());
    tmp.surface = v[2];
    Shader* sh = &tmp;
    std::vector<std::pair<const char*, std::string>> srcs;
    std::vector<std::string> deps;
    std::string log;
    json e = {{"name", sh->name}, {"defs", sh->defs}, {"surface", sh->surface}, {"stages", json::object()}};
    std::string base = sh->name;
    for (auto& w : splitWords(sh->defs + (sh->surface.empty() ? "" : " " + std::to_string(hashString(sh->surface) % 100000)))) base += "." + w;
    if (shaderSources(*sh, srcs, deps, log))
      for (auto& [def, full] : srcs) {
        std::string f = base + "." + def + ".glsl";
        writeFile(dir + "/" + f, full);
        e["stages"][def] = f;
      }
    else e["error"] = log;
    for (auto& d : deps) e["files"].push_back(d.rfind(paths::root() + "/", 0) == 0 ? d.substr(paths::root().size() + 1) : d);
    list.push_back(e);
  }
  saveJson(dir + "/manifest.json", list);
  return list;
}

// ---- meshes ---------------------------------------------------------------------------------------------------------
static void uploadMaterials(Renderer::Impl& I) {
  auto& M = materials();
  struct { vec4 c[64], c2[64], p[64]; } ub{};
  for (int i = 0; i < M.count() && i < 64; i++) {
    const Material& m = M[i];
    ub.c[i] = vec4(m.color, m.roughness);
    ub.c2[i] = vec4(m.color2, m.emissive);
    ub.p[i] = vec4(m.noiseScale, m.ore ? 1.f : 0.f, m.planetTint ? 1.f : m.ground ? 1.f + m.ground : 0.f, m.hardness);   // z: 1 planet tint, 2..6 biome ground (kind + 1)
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
  for (auto& s : I.stamps) glCreateQueries(GL_TIME_ELAPSED, 3, s);
  pbrInit(I);
  postInit(I);
  lightingInit(I);   // sky light, LUT atmosphere, TAA, AO, look, space sky (render_lighting.h)
  terrainRenderInit(I);   // render_terrain.cpp: the chunk arena, multi-draw, terrain.* render commands
  reloadShaders();
  terrainTexInit(I);      // render_terrain_tex.cpp: material texture arrays (made by a compute shader)
  unitBox_ = createMesh(boxMesh());
  unitSphere_ = createMesh(sphereMesh());
  bool ok = true;
  for (Shader* s : I.shaders()) ok &= s->prog != 0;
  return ok;
}

void Renderer::shutdown() {
  if (!impl_) return;
  for (size_t i = 1; i < impl_->meshes.size(); i++) destroyMesh((u32)i);
  renderTargetsShutdown();   // render_rtt.cpp (its views first)
  terrainTexShutdown(*impl_);
  terrainRenderShutdown(*impl_);
  shadowCacheShutdown(*impl_);
  pbrShutdown(*impl_);
  postShutdown(*impl_);
  lightingShutdown(*impl_);
  waterShutdown(*impl_);   // render_water.cpp
  assets().shutdown();   // models and textures still referenced by the scene must not touch GL after this
  delete impl_;
  impl_ = nullptr;
}

void Renderer::reloadShaders() {
  if (!impl_) return;   // (no GL context: a dedicated server)
  auto& I = *impl_;
  std::string log;
  int ok = 0;
  auto all = I.shaders();
  all.insert(all.end(), I.extraShaders.begin(), I.extraShaders.end());   // lighting passes (render_lighting.h)
  for (Shader* s : all) ok += compileShader(*s, log);
  shaderLog_ = log;
  if (!log.empty()) KERR("%s", log.c_str());
  KLOG("shaders: %d/%d compiled", ok, (int)all.size());
}

void Renderer::pollShaderChanges() {
  if (!impl_) return;
  auto& I = *impl_;
  double t = nowSeconds();
  if (t < I.nextPoll) return;
  I.nextPoll = t + 0.3;
  auto all = I.shaders();
  all.insert(all.end(), I.extraShaders.begin(), I.extraShaders.end());
  for (Shader* s : all)
    for (size_t i = 0; i < s->files.size(); i++)
      if (fileMTime(s->files[i]) != s->mtimes[i]) {
        std::string log;
        bool ok = compileShader(*s, log);
        shaderLog_ = log;
        if (ok) KLOG("shader %s%s%s reloaded", s->name.c_str(), s->defs.empty() ? "" : ":", s->defs.c_str());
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
  g.bmin = m.bmin, g.bmax = m.bmax;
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
  terrainUploadFrameReset();   // the chunk upload budget is per frame (render_terrain.h)
  if (impl_) impl_->frameNo++;
}

// ---- rendering ------------------------------------------------------------------------------------------------------
dvec3 flatAnchor(const PlanetDraw& pd, dvec3 camPos) {
  dvec3 l = glm::inverse(pd.terrainRot) * (camPos - pd.terrainPos);
  auto snap = [](double v) { return std::floor(v / FLAT_WRAP + 0.5) * FLAT_WRAP; };   // grid lines at +-4 km, not through the origin
  return pd.terrainPos + pd.terrainRot * dvec3(snap(l.x), 0, snap(l.z));
}

void Renderer::compileEverything() {
  auto& I = *impl_;
  std::vector<Shader*> all = I.shaders();
  all.insert(all.end(), I.extraShaders.begin(), I.extraShaders.end());
  for (auto& fn : shaderSets()) fn(all);
  std::sort(all.begin(), all.end());
  all.erase(std::unique(all.begin(), all.end()), all.end());
  std::string log;
  int ok = 0;
  for (Shader* s : all) {
    if (!s->prog) compileShader(*s, log);
    ok += s->prog != 0;
  }
  if (!log.empty()) {
    shaderLog_ += log;
    KERR("%s", log.c_str());
  }
  KLOG("shaders (every subsystem): %d/%d compiled", ok, (int)all.size());
}

void Renderer::render(ViewTarget& vtOut, const Camera& cam, const FrameScene& sc, const RenderSettings& rs) {
  if (!impl_) return;
  auto& I = *impl_;
  // a view that was never sized (a player's view on the frame play starts, before the viewport lays it out, e.g. a
  // client joining a game): give it a small target for this frame instead of making zero-size textures and drawing
  // into framebuffer 0 (the GL errors "glTexStorage2D(width, height or depth < 1)")
  if (!vtOut.fbo || vtOut.size.x < 1 || vtOut.size.y < 1) vtOut.resize(ivec2(64, 36));
  if (!I.everythingCompiled) {   // (once, on the first frame: every subsystem has registered its programs by then)
    I.everythingCompiled = true;
    compileEverything();
  }
  // render scale / dynamic resolution: the 3D image goes into a smaller internal view, upscaled at the end (render_taa.cpp)
  ViewTarget& vt = taaRenderTarget(I, vtOut, rs, stats.gpuMs, cam);
  if (materials().version() != I.matVersion) uploadMaterials(I);
  RenderStats last = stats;
  stats = RenderStats{};
  stats.gpuMs = last.gpuMs, stats.shadowMs = last.shadowMs, stats.opaqueMs = last.opaqueMs, stats.postMs = last.postMs;
  stats.exposure = last.exposure;
  // GPU time per stage (shadows + light culling, scene, post): elapsed-time queries one after another, read back
  // 4 renders later (never stalls). Their sum is the view's GPU time.
  int sf = I.stampFrame;
  I.stampFrame = (sf + 1) % 4;
  if (I.stampPending[sf]) {
    GLint avail = 0;
    glGetQueryObjectiv(I.stamps[sf][2], GL_QUERY_RESULT_AVAILABLE, &avail);
    if (avail) {
      GLuint64 t[3];
      for (int k = 0; k < 3; k++) glGetQueryObjectui64v(I.stamps[sf][k], GL_QUERY_RESULT, &t[k]);
      stats.shadowMs = t[0] / 1e6, stats.opaqueMs = t[1] / 1e6, stats.postMs = t[2] / 1e6;
      stats.gpuMs = stats.shadowMs + stats.opaqueMs + stats.postMs;
      I.stampPending[sf] = false;
    }
  }
  bool stamping = !I.stampPending[sf];
  auto stage = [&](int k) {   // end stage k-1, begin stage k (3 = done)
    if (!stamping) return;
    if (k > 0) glEndQuery(GL_TIME_ELAPSED);
    if (k < 3) glBeginQuery(GL_TIME_ELAPSED, I.stamps[sf][k]);
  };
  stage(0);
  double cpu0 = nowSeconds();

  float aspect = vtOut.size.x / float(std::max(vtOut.size.y, 1));
  mat4 P = cam.proj(aspect), V = cam.view(), VP = P * V;
  FrameCtx f;
  f.cam = &cam, f.sc = &sc, f.rs = &rs, f.vt = &vt;
  f.aspect = aspect, f.P = P, f.V = V, f.VP = VP;
  f.fr.from(VP);
  occlusionBegin(f);         // the occlusion map earlier frames of this view left (render_occlusion.cpp)
  pbrPrepare(I, f, stats);   // the sun, lights -> clusters, model instances
  terrainPrepare(I, f, stats);   // terrain chunks: collected and culled once for the view and its shadow maps
  worldPrepare(I, f, stats); // scatter and spline batches (render_world.cpp)
  skyPrepare(I, f, stats);   // LUT atmosphere + sky light capture, bound for every lit shader (render_sky.cpp)
  waterPrepare(I, f, stats); // FFT waves, this view's near-field sea (render_water.cpp)
  taaBeginView(I, f);        // TAA: sub-pixel jitter in f.P / f.VP (render_taa.cpp); VP below follows it
  const mat4 VPview = VP;    // un-jittered (the 2D/UI view passes)
  VP = f.VP;
  double cpu1 = nowSeconds();
  giPlan(I, f);              // global illumination: the cascade this frame refreshes (render_gi.cpp)
  pbrShadows(I, f, stats);   // sun cascades
  pbrBindFrame(I);
  giUpdate(I, f, stats);     // ... voxelised, lit, its probes traced (render_gi.cpp)
  stats.cpuPrepMs = (cpu1 - cpu0) * 1000, stats.cpuShadowMs = (nowSeconds() - cpu1) * 1000;
  stage(1);
  glBindFramebuffer(GL_FRAMEBUFFER, vt.fbo);
  glViewport(0, 0, vt.size.x, vt.size.y);
  float clearC[4] = {0, 0, 0, 1};
  glClearNamedFramebufferfv(vt.fbo, GL_COLOR, 0, clearC);
  glClearNamedFramebufferfi(vt.fbo, GL_DEPTH_STENCIL, 0, 0.0f, 0);
  taaGeometryTargets(I, f);   // velocity + indirect-light targets (render_taa.cpp); their writes are masked per draw
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GREATER);
  glDepthMask(GL_TRUE);
  glEnable(GL_CULL_FACE);
  glDisable(GL_BLEND);
  if (rs.wireframe) glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);

  const StarDraw* sun = f.hasSun ? &f.sunStar : nullptr;
  vec3 sunCol = sun ? sun->color * sun->intensity : vec3(0);
  Shader& S = I.voxel;
  glUseProgram(S.prog);
  glBindVertexArray(I.vao);
  glBindBufferBase(GL_UNIFORM_BUFFER, 0, I.matUbo);
  pbrBindFrame(I);   // shadows + clustered lights for every lit shader
  S.set("uViewProj", VP);
  S.set("uSunColor", sunCol * 0.05f);
  S.set("uAmbient", rs.ambient);
  S.set("uDebugView", rs.debugView);

  auto drawMesh = [&](u32 h, bool skirts) {
    if (!h || h >= I.meshes.size()) return;
    GpuMesh& g = I.meshes[h];
    // voxel.glsl pulls its vertices: the mesh's buffers as SSBOs, drawn over the index range without indices
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, g.vbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, g.ibo);
    glBindVertexArray(I.emptyVao);
    glDrawArrays(GL_TRIANGLES, 0, g.solid);   // the surface, back faces culled
    stats.drawCalls++;
    stats.triangles += g.solid / 3;
    if (skirts && g.count > g.solid) {   // the skirts, both sides
      glDisable(GL_CULL_FACE);
      glDrawArrays(GL_TRIANGLES, g.solid, g.count - g.solid);
      glEnable(GL_CULL_FACE);
      stats.drawCalls++;
    }
  };

  // the decal mask (stencil bit 0): every opaque surface writes 0 where it is drawn, models that take no decals 1
  // (pbrDrawModels), so a decal never paints a character standing in its box (vfx_decals.cpp)
  glEnable(GL_STENCIL_TEST);
  glStencilFunc(GL_ALWAYS, 0, 1);
  glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
  glStencilMask(1);
  // terrain: the arena, multi-drawn (render_terrain.cpp); then grids and props with the VoxelVertex program
  lightingMrt(f.motion, true);   // voxel.glsl writes its sky light for the AO pass (render_ao.cpp), terrain its motion
  terrainDrawMain(I, f, stats);
  lightingMrt(false, true);
  glUseProgram(S.prog);
  glBindVertexArray(I.vao);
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
    vec3 pc = !near ? vec3(0, -1e6f, 0) : near->flat ? vec3(flatAnchor(*near, cam.pos) - near->terrainRot * dvec3(0, 1e7, 0) - cam.pos) : vec3(near->center - cam.pos);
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
  glBindVertexArray(I.vao);
  voxelDrawGrids(I, f, stats);         // building grids (voxel_render.cpp)
  giDebugDraw(I, f);                   // (render.gi debug probes)
  lightingMrt(f.motion, true);         // models also write their motion (TAA)
  pbrDrawModels(I, f, stats, false);   // glTF models, opaque and alpha-tested
  impostorDraw(I, f, stats);           // far models as cards (render_impostor.cpp)
  lightingMrt(f.motion, true);         // (foliage writes its wind sway's motion)
  worldDraw(I, f, stats);              // foliage, rocks, roads, rivers (render_world.cpp)
  glStencilMask(0xff);
  glDisable(GL_STENCIL_TEST);          // (the decal mask is written)
  occlusionBuild(I, f);                // the opaque depth's farthest-per-tile map for the next frames' culling
  lightingMrt(false, false);           // (passes below write colour only)
  vfxAfterOpaque(I, f, stats);         // decals, wet ground / snow cover / cloud shadows, particle simulation
  aoRun(I, f, stats);                  // GTAO + contact shadows on the opaque image (render_ao.cpp)
  spaceDrawSky(I, f, stats);           // real stars + nebula backdrop into the empty sky (render_space.cpp)
  waterDraw(I, f, stats);              // sea near the camera, pools, rivers: over a copy of the opaque scene (render_water.cpp)
  pbrDrawModels(I, f, stats, true);    // then alpha-blended, far to near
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
  lightingMrt(true, true);   // (GL default again)

  stage(2);
  // post: sky, oceans, atmospheres -> hdrTex; then bloom, eye adaptation, tonemap, FXAA -> outTex (render_post.cpp)
  glBindFramebuffer(GL_FRAMEBUFFER, vt.hdrFbo);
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
  skyPostUniforms(I, f, Pp);   // sun, stars, planets far to near, the LUT atmosphere's planet (render_sky.cpp)
  giBind();                    // (no haze where the GI sees no sky: caves; render_gi.cpp)
  waterBindPost();             // the analytic sea's waves, underwater (render_water.cpp)
  glBindVertexArray(I.emptyVao);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  spaceDrawRings(I, f);                // planets' rings (render_space.cpp)
  vfxAfterPost(I, f, stats);           // clouds and weather haze, particles, rain and snow (into hdrTex)
  taaResolve(I, f, stats);             // temporal anti-aliasing of hdrTex (render_taa.cpp)
  dofMotionBlurRun(I, f, stats);       // motion blur + depth of field (render_dof.cpp)
  postRun(I, f, stats);
  if (&vt != &vtOut) taaUpscale(I, f, vtOut);   // FSR1 EASU + RCAS into the real view (render_taa.cpp)
  retroPost(I, f, vtOut);   // (polishA) the retro look's low resolution, colour depth, fog (render_retro.cpp)
  for (auto& fn : viewPasses_) fn(ViewPass{&vtOut, &cam, &sc, &rs, VPview, aspect});   // 2D and other late passes
  taaEndView(I, f);
  stage(3);
  stats.cpuMs = (nowSeconds() - cpu0) * 1000;
  if (stamping) I.stampPending[sf] = true;
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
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
