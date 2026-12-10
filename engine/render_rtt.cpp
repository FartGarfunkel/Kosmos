// render_rtt.cpp: render-to-texture (render.h renderTarget*). A Camera with a target name (scene_camera.cpp) is
// rendered into its own view at its own size and rate, and the picture is copied into a named texture "rt:<name>" that
// stays the same GL texture while its size does: models show it on their materials (MeshRenderer.texture), UI
// documents in <img src="rt:<name>"/> (security monitors, minimaps, picture-in-picture, a mirror's picture, portals).
// The texture is stored top row first like every loaded image (so glTF UVs and UI images show it upright); a mirror
// camera flips it left to right.
#include <unordered_map>

#include <stb_image_write.h>

#include "assets.h"
#include "render_impl.h"

namespace kosmos {

namespace {
struct Rtt {
  ViewTarget view;
  GLuint tex = 0, fbo = 0;
  ivec2 size{0};
  double last = -1e30;
  u64 lastFrame = 0;
  std::shared_ptr<Texture> ref;   // the same texture for models (Texture::id follows tex)
  int renders = 0;
};
std::unordered_map<std::string, Rtt>& R() {
  static std::unordered_map<std::string, Rtt> m;
  return m;
}
bool gInside = false;
}  // namespace

static Rtt& ensure(const std::string& name, ivec2 size) {
  Rtt& t = R()[name];
  size = glm::clamp(size, ivec2(16), ivec2(4096));
  if (t.size != size || !t.tex) {
    if (t.tex) glDeleteTextures(1, &t.tex);
    if (!t.fbo) glCreateFramebuffers(1, &t.fbo);
    glCreateTextures(GL_TEXTURE_2D, 1, &t.tex);
    int levels = 1 + (int)std::floor(std::log2((float)std::max(size.x, size.y)));
    // display-encoded like the view's output (the blit copies bytes as they are); sampling decodes it like any colour
    // texture. UI images take an RGBA8 view of it (ui_render.cpp), the raw bytes RmlUi expects.
    glTextureStorage2D(t.tex, levels, GL_SRGB8_ALPHA8, size.x, size.y);
    glTextureParameteri(t.tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(t.tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(t.tex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(t.tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glNamedFramebufferTexture(t.fbo, GL_COLOR_ATTACHMENT0, t.tex, 0);
    float black[4] = {0, 0, 0, 1};
    glClearNamedFramebufferfv(t.fbo, GL_COLOR, 0, black);
    t.size = size;
    t.last = -1e30;
  }
  if (!t.ref) {
    t.ref = std::make_shared<Texture>();
    t.ref->path = "rt:" + name;
    t.ref->srgb = true;
  }
  t.ref->id = t.tex;   // (the Texture never owns it: renderTargetsShutdown zeroes id before refs go)
  t.ref->size = size;
  t.ref->state = AssetState::Ready;
  return t;
}

bool renderTargetDue(const std::string& name, double rateHz, double now) {
  auto it = R().find(name);
  if (it == R().end() || !it->second.tex) return true;
  return rateHz <= 0 || now - it->second.last >= 1.0 / rateHz - 1e-4;
}

void renderTargetRender(const std::string& name, const Camera& cam, ivec2 size, bool mirror, const FrameScene& fs, const RenderSettings& rs) {
  if (gInside || name.empty()) return;   // (no target is drawn from inside another's)
  gInside = true;
  Rtt& t = ensure(name, size);
  t.view.resize(t.size);
  RenderSettings rsv = rs;
  rsv.giDrive = false;   // (the GI stays round the player's camera)
  renderer().render(t.view, cam, fs, rsv);
  // into the named texture: top row first (as loaded images), left-right swapped for a mirror
  int x0 = mirror ? t.size.x : 0, x1 = mirror ? 0 : t.size.x;
  glBlitNamedFramebuffer(t.view.outFbo, t.fbo, 0, 0, t.size.x, t.size.y, x0, t.size.y, x1, 0, GL_COLOR_BUFFER_BIT, GL_LINEAR);
  glGenerateTextureMipmap(t.tex);
  t.last = nowSeconds();
  t.renders++;
  gInside = false;
}

std::shared_ptr<Texture> renderTargetTexture(const std::string& name) {
  auto it = R().find(name);
  if (it == R().end()) {   // (asked before its camera drew: a black placeholder of the default size)
    if (!renderer().ready() || gInside) return nullptr;
    return ensure(name, ivec2(512, 288)).ref;
  }
  return it->second.ref;
}

json renderTargetStats() {
  json j = json::object();
  for (auto& [n, t] : R()) j[n] = json{{"size", {t.size.x, t.size.y}}, {"renders", t.renders}, {"tex", t.tex}};
  return j;
}

static bool saveTarget(const std::string& name, const std::string& file) {
  auto it = R().find(name);
  if (it == R().end() || !it->second.tex) return false;
  Rtt& t = it->second;
  std::vector<u8> px((size_t)t.size.x * t.size.y * 4);
  glGetTextureImage(t.tex, 0, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)px.size(), px.data());
  for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
  writeFile(file, "");
  return stbi_write_png(file.c_str(), t.size.x, t.size.y, 4, px.data(), t.size.x * 4) != 0;   // (stored top row first)
}
void renderTargetsRegisterCommands();
void renderTargetsRegisterCommands() {
  registerCommand("render.targets", "render.targets [save <name> <file.png>]: render-to-texture targets (rt:<name>); save writes one's picture",
                                            [](auto& a) {
                                              if (a.size() >= 4 && a[1] == "save") return saveTarget(a[2], a[3]) ? json{{"saved", a[3]}} : json{{"error", "no such target"}};
                                              return renderTargetStats();
                                            });
}

void renderTargetsShutdown() {
  for (auto& [n, t] : R()) {
    t.view.destroy();
    if (t.tex) glDeleteTextures(1, &t.tex);
    if (t.fbo) glDeleteFramebuffers(1, &t.fbo);
    if (t.ref) t.ref->id = 0;
  }
  R().clear();
}

}  // namespace kosmos
