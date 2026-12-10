// render_material.cpp: material assets and their surface shaders (materials.h). The design follows Godot's shader
// includes (ideas only: the engine owns the vertex stage, the lighting and the outputs; a material writes one function
// that fills a Surface); the code is Kosmos's own. One GL program per surface file: pbr.glsl compiled with
// CUSTOM_SURFACE and the file included at "@surface" (render.cpp's loader), so errors map to the file's own lines.
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <regex>

#include "assets.h"
#include "materials.h"
#include "render_impl.h"

namespace kosmos::matassets {

namespace {
struct Prog {   // one surface file
  Shader sh{"pbr", "CUSTOM_SURFACE"};
  std::vector<Param> params;
  i64 srcMTime = -2;         // the surface file when its parameters were read
  bool tried = false;        // compiled at least once (ok or not)
  std::string error;
};
struct Mat {
  Info info;
  i64 mtime = -2;            // the material file when read
  std::string readError;     // reading it (its shader's compile errors are the Prog's)
  std::unordered_map<std::string, TextureRef> tex;   // by parameter
};
std::vector<Mat> g_mats;                                     // handle - 1
std::unordered_map<std::string, u32> g_byPath;               // the path as given -> handle
std::unordered_map<std::string, std::unique_ptr<Prog>> g_progs;   // by the surface file's absolute path
std::string g_log;
double g_nextPoll = 0;

std::string firstLines(const std::string& s, int n) {
  size_t p = 0;
  for (int i = 0; i < n && p != std::string::npos; i++) p = s.find('\n', p + (i ? 1 : 0));
  return p == std::string::npos ? s : s.substr(0, p);
}

// the `uniform`s of a surface file: the material's parameters
std::vector<Param> parseParams(const std::string& src) {
  std::vector<Param> out;
  static const std::regex re(R"(^\s*uniform\s+(float|int|bool|vec2|vec3|vec4|sampler2D)\s+(\w+)\s*(?:=\s*([^;]*))?;\s*(?://\s*(.*))?$)");
  static const std::regex num(R"([-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?)");
  static const std::regex range(R"(\[\s*([-+0-9.eE]+)\s*,\s*([-+0-9.eE]+)\s*\])");
  size_t p = 0;
  while (p < src.size()) {
    size_t e = src.find('\n', p);
    if (e == std::string::npos) e = src.size();
    std::string line = src.substr(p, e - p);
    p = e + 1;
    std::smatch m;
    if (!std::regex_match(line, m, re)) continue;
    Param q;
    q.type = m[1];
    q.name = m[2];
    std::string init = m[3], note = m[4];
    std::smatch r;
    if (std::regex_search(note, r, range)) {
      q.lo = std::strtof(r[1].str().c_str(), nullptr);
      q.hi = std::strtof(r[2].str().c_str(), nullptr);
      note = r.prefix().str() + r.suffix().str();
    }
    std::string low = note;
    std::transform(low.begin(), low.end(), low.begin(), ::tolower);
    q.color = low.find("colour") != std::string::npos || low.find("color") != std::string::npos;
    q.linear = low.find("linear") != std::string::npos;
    std::vector<double> v;
    if (size_t par = init.find('('); par != std::string::npos) init = init.substr(par + 1);   // "vec3(1, 0, 0)": not the 3
    for (auto it = std::sregex_iterator(init.begin(), init.end(), num); it != std::sregex_iterator(); ++it) v.push_back(std::stod(it->str()));
    int n = q.type == "vec2" ? 2 : q.type == "vec3" ? 3 : q.type == "vec4" ? 4 : 1;
    if (q.type == "sampler2D") {
      size_t t = low.find("texture:");
      if (t != std::string::npos) {
        std::string path = note.substr(t + 8);
        path = path.substr(path.find_first_not_of(" \t") == std::string::npos ? 0 : path.find_first_not_of(" \t"));
        path = path.substr(0, path.find_first_of(" \t"));
        q.def = path;
        note = note.substr(0, t);
      } else q.def = "";
    } else if (q.type == "bool") q.def = init.find("true") != std::string::npos;
    else if (n == 1) q.def = v.empty() ? 0.0 : v[0];
    else {
      json a = json::array();
      for (int i = 0; i < n; i++) a.push_back(v.empty() ? (q.color ? 1.0 : 0.0) : v[std::min(i, (int)v.size() - 1)]);
      q.def = a;
    }
    for (const char* w : {"colour:", "color:", "colour", "color", "linear"})   // the hint words are not help
      if (size_t k = low.find(w); k != std::string::npos && k < note.size()) {
        note.erase(k, strlen(w));
        low.erase(k, strlen(w));
      }
    size_t a = note.find_first_not_of(" \t:-");
    q.help = a == std::string::npos ? "" : note.substr(a);
    out.push_back(q);
  }
  return out;
}

Prog* progOf(const std::string& abs) {
  if (abs.empty()) return nullptr;
  auto& p = g_progs[abs];
  if (!p) {
    p = std::make_unique<Prog>();
    p->sh.surface = abs;
  }
  return p.get();
}

void readParams(Prog& p) {
  i64 mt = fileMTime(p.sh.surface);
  if (mt == p.srcMTime) return;
  p.srcMTime = mt;
  std::string src;
  if (readFile(p.sh.surface, src)) p.params = parseParams(src);
}

void readMaterial(Mat& m) {
  Info& I = m.info;
  m.mtime = fileMTime(I.abs);
  json j;
  std::string& err = m.readError;
  err.clear();
  if (!fileExists(I.abs)) err = "no such file: " + I.path;
  else if (!loadJson(I.abs, j) || !j.is_object()) err = "not a material (JSON object): " + I.path;
  if (!err.empty()) {
    I.shader.clear();
    I.shaderAbs.clear();
    return;
  }
  I.shader = j.value("shader", std::string());
  I.values = j.value("params", json::object());
  if (!I.values.is_object()) I.values = json::object();
  I.alphaClip = j.value("alphaClip", 0.0f);
  I.blend = j.value("blend", false);
  I.shaderAbs.clear();
  if (!I.shader.empty()) {   // next to the material, the project, the engine root
    std::string dir = std::filesystem::path(I.abs).parent_path().string();
    std::vector<std::string> cand{dir + "/" + I.shader, paths::projectFile(I.shader), paths::root() + "/" + I.shader};
    if (isAbsPath(I.shader)) cand = {I.shader};
    for (auto& c : cand)
      if (fileExists(c)) {
        I.shaderAbs = std::filesystem::path(c).lexically_normal().string();
        break;
      }
    if (I.shaderAbs.empty()) err = "no such shader: " + I.shader;
  }
  m.tex.clear();
  if (Prog* p = progOf(I.shaderAbs)) readParams(*p);
}

void rebuildLog() {
  g_log.clear();
  for (auto& [k, p] : g_progs)
    if (!p->error.empty()) g_log += p->error;
}

void compile(Prog& p) {
  std::string log;
  bool ok = compileShader(p.sh, log);
  p.tried = true;
  // the label names the file: "shader pbr:CUSTOM_SURFACE (FRAGMENT):" -> Problems at the surface file's lines
  p.error = ok ? "" : log;
  if (ok) KLOG("material shader %s compiled", p.sh.surface.c_str());
  else KERR("%s", log.c_str());
  readParams(p);
  rebuildLog();
}
}  // namespace

std::string resolve(const std::string& path) {
  if (path.empty() || isAbsPath(path)) return path;
  if (fileExists(paths::root() + "/" + path)) return paths::root() + "/" + path;
  if (fileExists(paths::projectFile(path))) return paths::projectFile(path);
  return paths::root() + "/" + path;
}

u32 handle(const std::string& path) {
  if (path.empty()) return 0;
  if (auto it = g_byPath.find(path); it != g_byPath.end()) return it->second;
  Mat m;
  m.info.path = path;
  m.info.abs = resolve(path);
  readMaterial(m);
  g_mats.push_back(std::move(m));
  return g_byPath[path] = (u32)g_mats.size();
}

const Info* info(u32 h) {
  if (!h || h > g_mats.size()) return nullptr;
  Mat& m = g_mats[h - 1];
  m.info.error = m.readError;
  if (auto it = g_progs.find(m.info.shaderAbs); it != g_progs.end()) {
    Prog& p = *it->second;
    readParams(p);
    m.info.params = p.params;
    m.info.compiled = p.sh.prog != 0;
    if (!p.error.empty() && m.info.error.empty()) m.info.error = firstLines(p.error, 6);
  } else {
    m.info.params.clear();
    m.info.compiled = false;
  }
  return &m.info;
}

bool setParam(u32 h, const std::string& name, const json& v, bool doSave) {
  if (!h || h > g_mats.size()) return false;
  Mat& m = g_mats[h - 1];
  m.info.values[name] = v;
  m.tex.erase(name);
  return doSave ? save(h) : true;
}

bool save(u32 h) {
  if (!h || h > g_mats.size()) return false;
  Mat& m = g_mats[h - 1];
  json j;
  if (!loadJson(m.info.abs, j) || !j.is_object()) j = json::object();
  j["params"] = m.info.values;
  bool ok = saveJson(m.info.abs, j);
  m.mtime = fileMTime(m.info.abs);   // (ours: no reload)
  return ok;
}

const std::string& log() { return g_log; }

// ---- new materials ------------------------------------------------------------------------------------------------------
namespace {
const char* kHeader = R"(// %s.surface.glsl: the surface function of %s.material.json (docs/manual/materials.md).
// It runs for every pixel of the models that use the material, after the model's own textures and factors filled `s`
// and before lighting. The uniforms are the material's parameters: the Inspector shows them under MeshRenderer
// (values live in the .material.json). Saving this file recompiles it; errors go to the Problems panel.
//   s (inout Surface): albedo, alpha, normal, roughness, metallic, emission, ao, unlit
//   i (SurfaceIn):     uv, worldPos, localPos, cameraRel, normal, view, tint, fragCoord, time
)";
struct Templ {
  const char* name;
  const char* help;
  const char* body;
  json extra;
};
const Templ kTempl[] = {
    {"basic", "tint, roughness and a rim glow: a starting point", R"(
uniform vec3 tint = vec3(1.0, 1.0, 1.0);        // colour: multiplies the albedo
uniform float roughness = 0.5;                  // [0, 1] 0 mirror, 1 matte
uniform float metallic = 0.0;                   // [0, 1]
uniform float rim = 0.0;                        // [0, 4] a glow at grazing angles
uniform vec3 rimColour = vec3(0.3, 0.6, 1.0);   // colour: the rim glow

void surface(inout Surface s, SurfaceIn i) {
  s.albedo *= tint;
  s.roughness = roughness;
  s.metallic = metallic;
  float f = pow(1.0 - max(dot(s.normal, i.view), 0.0), 3.0);
  s.emission += rimColour * rim * f;
}
)",
     json::object()},
    {"dissolve", "burns away through noise with a glowing edge (alphaClip cuts it)", R"(
uniform float amount = 0.5;                     // [0, 1] how much is gone
uniform float scale = 4.0;                      // [0.1, 20] noise size (per metre of the model)
uniform float edgeWidth = 0.06;                 // [0, 0.3] the burning edge
uniform vec3 edgeColour = vec3(1.0, 0.45, 0.1); // colour: the edge's glow
uniform float edgeGlow = 6.0;                   // [0, 30]
uniform bool animate = false;                   // amount goes up and down by itself

float hash(vec3 p) { return fract(sin(dot(p, vec3(127.1, 311.7, 74.7))) * 43758.5453); }
float noise(vec3 p) {   // value noise
  vec3 c = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(hash(c), hash(c + vec3(1, 0, 0)), f.x), mix(hash(c + vec3(0, 1, 0)), hash(c + vec3(1, 1, 0)), f.x), f.y),
             mix(mix(hash(c + vec3(0, 0, 1)), hash(c + vec3(1, 0, 1)), f.x), mix(hash(c + vec3(0, 1, 1)), hash(c + vec3(1, 1, 1)), f.x), f.y), f.z);
}

void surface(inout Surface s, SurfaceIn i) {
  float a = animate ? 0.5 + 0.5 * sin(i.time) : amount;
  float n = 0.65 * noise(i.localPos * scale) + 0.35 * noise(i.localPos * scale * 2.7);
  float d = n - a;
  s.alpha = d < 0.0 ? 0.0 : s.alpha;   // under the material's alphaClip: cut
  s.emission += edgeColour * edgeGlow * (1.0 - smoothstep(0.0, edgeWidth, d));
}
)",
     json{{"alphaClip", 0.5}}},
    {"stripes", "moving world-space stripes and a pulse: time, world position", R"(
uniform vec3 colourA = vec3(0.9, 0.9, 0.9);     // colour
uniform vec3 colourB = vec3(0.1, 0.3, 0.9);     // colour
uniform float width = 0.5;                      // [0.05, 5] stripe width in metres
uniform float speed = 0.5;                      // [-5, 5] metres per second
uniform float pulse = 0.0;                      // [0, 5] glow of the second colour, pulsing

void surface(inout Surface s, SurfaceIn i) {
  float t = step(0.5, fract((i.worldPos.y + i.time * speed) / (2.0 * width)));
  s.albedo = mix(colourA, colourB, t) * s.albedo;
  s.emission += colourB * pulse * t * (0.5 + 0.5 * sin(i.time * 4.0));
}
)",
     json::object()},
};
}  // namespace

std::vector<std::string> templates() {
  std::vector<std::string> r;
  for (auto& t : kTempl) r.push_back(std::string(t.name) + ": " + t.help);
  return r;
}

bool create(const std::string& name, const std::string& templ, std::string& outPath) {
  const Templ* t = &kTempl[0];
  for (auto& x : kTempl)
    if (templ == x.name) t = &x;
  if (name.empty() || name.find('/') != std::string::npos) return false;
  std::string dir = paths::projectFile("materials");
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  outPath = dir + "/" + name + ".material.json";
  std::string shader = dir + "/" + name + ".surface.glsl";
  if (fileExists(outPath)) return true;   // (there already: use it)
  if (!fileExists(shader) && !writeFile(shader, strf(kHeader, name.c_str(), name.c_str()) + t->body)) return false;
  json j = {{"shader", name + ".surface.glsl"}, {"params", json::object()}};
  for (auto& [k, v] : t->extra.items()) j[k] = v;
  return saveJson(outPath, j);
}

void poll() {
  double t = nowSeconds();
  if (t < g_nextPoll) return;
  g_nextPoll = t + 0.3;
  for (auto& m : g_mats)
    if (fileMTime(m.info.abs) != m.mtime) {
      readMaterial(m);
      KLOG("material %s reloaded", m.info.path.c_str());
    }
  for (auto& [k, p] : g_progs) {
    if (!p->tried) continue;
    for (size_t i = 0; i < p->sh.files.size(); i++)
      if (fileMTime(p->sh.files[i]) != p->sh.mtimes[i]) {
        compile(*p);
        break;
      }
  }
}

Shader* program(u32 h) {
  if (!h || h > g_mats.size()) return nullptr;
  Mat& m = g_mats[h - 1];
  Prog* p = m.info.shaderAbs.empty() ? nullptr : progOf(m.info.shaderAbs);
  if (!p) return nullptr;
  if (!p->tried) compile(*p);
  return p->sh.prog ? &p->sh : nullptr;
}

void bind(u32 h, Shader& s, unsigned whiteTex) {
  if (!h || h > g_mats.size()) return;
  Mat& m = g_mats[h - 1];
  Prog* p = progOf(m.info.shaderAbs);
  if (!p) return;
  s.set("uAlphaClip", m.info.alphaClip);
  int unit = 20;   // 20..31: material textures (0-4 the model's, 8-9 shadows, 11-15 sky, 18-19 voxels)
  for (auto& q : p->params) {
    const json& v = m.info.values.contains(q.name) ? m.info.values[q.name] : q.def;
    GLint loc = s.loc(q.name.c_str());
    if (loc < 0) continue;   // (declared but unused: the compiler dropped it)
    auto f = [&](int i) { return v.is_array() && (int)v.size() > i && v[i].is_number() ? v[i].get<float>() : v.is_number() ? v.get<float>() : 0.0f; };
    if (q.type == "float") glProgramUniform1f(s.prog, loc, f(0));
    else if (q.type == "int") glProgramUniform1i(s.prog, loc, v.is_number() ? v.get<int>() : 0);
    else if (q.type == "bool") glProgramUniform1i(s.prog, loc, v.is_boolean() ? v.get<bool>() : v.is_number() ? v.get<int>() != 0 : 0);
    else if (q.type == "vec2") glProgramUniform2f(s.prog, loc, f(0), f(1));
    else if (q.type == "vec3") glProgramUniform3f(s.prog, loc, f(0), f(1), f(2));
    else if (q.type == "vec4") glProgramUniform4f(s.prog, loc, f(0), f(1), f(2), f(3));
    else if (q.type == "sampler2D" && unit < 32) {
      std::string path = v.is_string() ? v.get<std::string>() : "";
      auto it = m.tex.find(q.name);
      if (it == m.tex.end() && !path.empty()) it = m.tex.emplace(q.name, assets().texture(resolve(path), !q.linear)).first;
      GLuint id = it != m.tex.end() && it->second && it->second->id ? it->second->id : whiteTex;
      glBindTextureUnit(unit, id);
      glProgramUniform1i(s.prog, loc, unit++);
    }
  }
}

}  // namespace kosmos::matassets
