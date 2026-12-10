// shadercheck: how portable are Kosmos's shaders? Compiles every program variant the engine dumped
// (`render.shaderdump <dir>`: each stage's full source as the GL driver gets it, + manifest.json) to SPIR-V for
// Vulkan with glslang (third_party/glslang, a build tool: never linked into the engine), twice:
//   relaxed: Vulkan rules relaxed as glslang allows for GL-style GLSL (plain uniforms go into one block, bindings and
//            locations assigned automatically, gl_VertexID allowed). This is what a cross-API backend (SPIR-V ->
//            SPIRV-Cross / Tint / Diligent) would start from: a failure here is a real portability bug -> exit 1.
//   strict:  plain Vulkan GLSL. Every error here is something to change by hand before the GLSL could be Vulkan's
//            own: reported, grouped by kind, with an example file:line (docs/audit/G_backend_plan.md).
// Usage: kosmos_shadercheck <dump dir> [--json report.json] [--quiet]
// Build: ninja -C build kosmos_shadercheck (tools/run_tests.sh does it).
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Include/Types.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

using json = nlohmann::json;

static EShLanguage stageOf(const std::string& s) {
  if (s == "VERTEX") return EShLangVertex;
  if (s == "GEOMETRY") return EShLangGeometry;
  if (s == "COMPUTE") return EShLangCompute;
  return EShLangFragment;
}

struct Result {
  bool ok = true;
  size_t spirvWords = 0;
  std::vector<std::string> errors;   // "file:line: message"
  // resources the program really uses, per stage (vertex, geometry, fragment, compute): sampled textures (array
  // elements counted), storage images, storage buffers, uniform buffers (relaxed: the plain uniforms are one of them)
  int tex[4] = {}, img[4] = {}, ssbo[4] = {}, ubo[4] = {};
};
static const EShLanguage kStages[4] = {EShLangVertex, EShLangGeometry, EShLangFragment, EShLangCompute};
static const char* kStageNames[4] = {"vertex", "geometry", "fragment", "compute"};
// default limits a portable renderer can count on: WebGPU's defaults (maxSampledTexturesPerShaderStage 16,
// maxStorageTexturesPerShaderStage 4, maxStorageBuffersPerShaderStage 8, maxUniformBuffersPerShaderStage 12) and the
// minimums OpenGL ES 3.1 guarantees (16 textures per stage; storage buffers and images only in compute, 4 of each)
struct Limits { const char* name; int tex, img, ssbo, ubo; bool computeOnlyStorage; };
static const Limits kLimits[2] = {{"WebGPU defaults", 16, 4, 8, 12, false}, {"GLES 3.1 minimums", 16, 4, 4, 12, true}};

// "ERROR: 3:41: 'x' : message" -> "shaders/y.glsl:41: 'x' : message" (source-string numbers are manifest files)
static void collect(const std::string& log, const json& files, std::vector<std::string>& out) {
  std::istringstream in(log);
  std::string line;
  while (std::getline(in, line)) {
    if (line.rfind("ERROR: ", 0) != 0) continue;
    int n = 0, l = 0, off = 0;
    if (sscanf(line.c_str(), "ERROR: %d:%d: %n", &n, &l, &off) == 2 && off > 0) {
      std::string f = n >= 1 && n <= (int)files.size() ? files[n - 1].get<std::string>() : "?";
      out.push_back(f + ":" + std::to_string(l) + ": " + line.substr(off));
    } else if (line.find("compilation terminated") == std::string::npos && line.find("errors.  No code") == std::string::npos)
      out.push_back(line.substr(7));
  }
}

static Result compileProgram(const json& prog, const std::string& dir, bool relaxed) {
  Result r;
  glslang::TProgram program;
  std::vector<std::unique_ptr<glslang::TShader>> shaders;
  std::vector<std::string> texts;
  std::vector<EShLanguage> langs;
  EShMessages msg = (EShMessages)(EShMsgSpvRules | EShMsgVulkanRules);
  for (auto& [stage, file] : prog["stages"].items()) {
    std::ifstream f(dir + "/" + file.get<std::string>(), std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    texts.push_back(ss.str());
    EShLanguage lang = stageOf(stage);
    auto sh = std::make_unique<glslang::TShader>(lang);
    const char* src = texts.back().c_str();
    sh->setStrings(&src, 1);
    sh->setEnvInput(glslang::EShSourceGlsl, lang, glslang::EShClientVulkan, 100);
    sh->setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_2);
    sh->setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_5);
    if (relaxed) {
      sh->setEnvInputVulkanRulesRelaxed();
      sh->setAutoMapBindings(true);
      sh->setAutoMapLocations(true);
    }
    if (!sh->parse(GetDefaultResources(), 450, false, msg)) {
      r.ok = false;
      collect(sh->getInfoLog(), prog.value("files", json::array()), r.errors);
    }
    program.addShader(sh.get());
    langs.push_back(lang);
    shaders.push_back(std::move(sh));
  }
  if (!r.ok) return r;
  if (!program.link(msg) || !program.mapIO()) {
    r.ok = false;
    collect(program.getInfoLog(), prog.value("files", json::array()), r.errors);
    if (r.errors.empty()) r.errors.push_back(std::string("link: ") + program.getInfoLog());
    return r;
  }
  if (relaxed && program.buildReflection(EShReflectionSeparateBuffers)) {
    auto count = [&](const glslang::TObjectReflection& o, int* per, int n) {
      for (int k = 0; k < 4; k++)
        if (o.stages & (1 << kStages[k])) per[k] += n;
    };
    for (int i = 0; i < program.getNumUniformVariables(); i++) {
      const glslang::TObjectReflection& u = program.getUniform(i);
      const glslang::TType* t = u.getType();
      if (!t || t->getBasicType() != glslang::EbtSampler) continue;
      int n = std::max(1, u.size);
      if (t->getSampler().isImage()) count(u, r.img, n);
      else count(u, r.tex, n);
    }
    for (int i = 0; i < program.getNumBufferBlocks(); i++) count(program.getBufferBlock(i), r.ssbo, 1);
    for (int i = 0; i < program.getNumUniformBlocks(); i++) count(program.getUniformBlock(i), r.ubo, 1);
  }
  for (EShLanguage l : langs) {
    std::vector<unsigned int> spirv;
    glslang::SpvOptions opt;
    opt.validate = false;
    glslang::GlslangToSpv(*program.getIntermediate(l), spirv, &opt);
    r.spirvWords += spirv.size();
    if (spirv.empty()) r.ok = false, r.errors.push_back("no SPIR-V for a stage");
  }
  return r;
}

// "'uViewProj' : non-opaque uniforms outside a block : not allowed when using GLSL for Vulkan" -> the kind of problem
// (identifiers in quotes become _; descriptive quoted text such as 'non-opaque uniforms outside a block' stays)
static std::string kindOf(const std::string& e) {
  size_t c = e.find(": ");
  std::string m = c == std::string::npos ? e : e.substr(c + 2);
  m = std::regex_replace(m, std::regex("'[A-Za-z_][A-Za-z0-9_.\\[\\]]*'"), "'_'");
  m = std::regex_replace(m, std::regex("[0-9]+"), "N");
  while (!m.empty() && m.back() == ' ') m.pop_back();
  return m;
}
// errors that only follow from an earlier one (the compiler stopped inside an #ifdef)
static bool followOn(const std::string& e) {
  return e.find("missing #endif") != std::string::npos || e.find("compilation terminated") != std::string::npos;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: kosmos_shadercheck <render.shaderdump folder> [--json report.json] [--quiet]\n");
    return 2;
  }
  std::string dir = argv[1], jsonOut;
  bool quiet = false;
  for (int i = 2; i < argc; i++) {
    if (!strcmp(argv[i], "--json") && i + 1 < argc) jsonOut = argv[++i];
    else if (!strcmp(argv[i], "--quiet")) quiet = true;
  }
  std::ifstream mf(dir + "/manifest.json");
  if (!mf) {
    fprintf(stderr, "shadercheck: no %s/manifest.json (make one with: kctl render.shaderdump <folder>)\n", dir.c_str());
    return 2;
  }
  json manifest = json::parse(mf);
  glslang::InitializeProcess();
  int fails = 0, strictClean = 0, programs = 0;
  size_t words = 0;
  std::map<std::string, std::pair<int, std::string>> kinds;   // kind -> (variants, an example)
  std::vector<std::string> over[2];                           // variants over kLimits[i], with what
  int most[4][4] = {};                                        // highest count per resource kind and stage
  json report = json::array();
  for (auto& p : manifest) {
    if (p.contains("error") || p["stages"].empty()) continue;
    programs++;
    std::string label = p["name"].get<std::string>() + (p["defs"].get<std::string>().empty() ? "" : ":" + p["defs"].get<std::string>());
    Result rel = compileProgram(p, dir, true), str = compileProgram(p, dir, false);
    words += rel.spirvWords;
    if (!rel.ok) {
      fails++;
      printf("FAIL  %s (relaxed Vulkan rules)\n", label.c_str());
      for (size_t i = 0; i < rel.errors.size() && i < 6; i++) printf("        %s\n", rel.errors[i].c_str());
    } else if (!quiet) printf("ok    %s (%zu SPIR-V words)%s\n", label.c_str(), rel.spirvWords, str.ok ? ", strict Vulkan too" : "");
    if (str.ok) strictClean++;
    json res = json::object();
    for (int k = 0; k < 4; k++) {
      int v[4] = {rel.tex[k], rel.img[k], rel.ssbo[k], rel.ubo[k]};
      for (int q = 0; q < 4; q++) most[q][k] = std::max(most[q][k], v[q]);
      if (v[0] + v[1] + v[2] + v[3]) res[kStageNames[k]] = {{"textures", v[0]}, {"images", v[1]}, {"storageBuffers", v[2]}, {"uniformBuffers", v[3]}};
      for (int L = 0; L < 2; L++) {
        const Limits& lim = kLimits[L];
        bool storageOff = lim.computeOnlyStorage && kStages[k] != EShLangCompute;
        std::string why;
        if (v[0] > lim.tex) why += std::to_string(v[0]) + " textures ";
        if (v[1] > (storageOff ? 0 : lim.img)) why += std::to_string(v[1]) + " storage images ";
        if (v[2] > (storageOff ? 0 : lim.ssbo)) why += std::to_string(v[2]) + " storage buffers ";
        if (v[3] > lim.ubo) why += std::to_string(v[3]) + " uniform buffers ";
        if (!why.empty()) over[L].push_back(label + " (" + kStageNames[k] + ": " + why.substr(0, why.size() - 1) + ")");
      }
    }
    std::map<std::string, std::string> mine;
    for (auto& e : str.errors)
      if (!followOn(e)) mine.emplace(kindOf(e), e);
    for (auto& [k, ex] : mine) {
      auto& kk = kinds[k];
      if (!kk.first++) kk.second = ex;
    }
    report.push_back({{"program", label}, {"relaxed", rel.ok}, {"strict", str.ok}, {"relaxedErrors", rel.errors}, {"strictErrors", str.errors}, {"spirvWords", rel.spirvWords}, {"resources", res}});
  }
  glslang::FinalizeProcess();
  printf("\nshadercheck: %d program variants; %d compile to SPIR-V with relaxed Vulkan rules, %d with strict ones (%zu KB of SPIR-V)\n",
         programs, programs - fails, strictClean, words * 4 / 1024);
  if (!kinds.empty()) {
    std::vector<std::pair<int, std::string>> order;
    for (auto& [k, v] : kinds) order.push_back({v.first, k});
    std::sort(order.rbegin(), order.rend());
    printf("strict Vulkan GLSL would need (variants: kind; example):\n");
    for (auto& [n, k] : order) printf("  %3d: %s\n       e.g. %s\n", n, k.c_str(), kinds[k].second.c_str());
  }
  printf("most used in one stage of one program: textures %d (fragment) / %d (compute), storage images %d (compute), "
         "storage buffers %d (vertex) / %d (fragment) / %d (compute), uniform buffers %d\n",
         most[0][2], most[0][3], most[1][3], most[2][0], most[2][2], most[2][3], std::max({most[3][0], most[3][2], most[3][3]}));
  for (int L = 0; L < 2; L++) {
    printf("over the %s: %zu variant stage(s)\n", kLimits[L].name, over[L].size());
    for (size_t i = 0; i < over[L].size() && (!quiet || i < 12); i++) printf("  %s\n", over[L][i].c_str());
    if (quiet && over[L].size() > 12) printf("  ... (%zu more; --json has them all)\n", over[L].size() - 12);
  }
  if (!jsonOut.empty()) {
    std::ofstream o(jsonOut);
    o << json{{"programs", programs}, {"relaxedFailures", fails}, {"strictClean", strictClean}, {"overWebGPU", over[0]}, {"overGLES31", over[1]}, {"variants", report}}.dump(1);
  }
  return fails ? 1 : 0;
}
