// twod_template.cpp: the "2d" project template and the 2D benchmark.
//  - build2DWorld draws the placeholder art procedurally (no third-party art): a 16 px tileset with 16-variant
//    autotiles (grass, dirt, stone), bricks, planks, ores, glowing torches and crystals, background walls and a
//    matching normal map; an explorer character as an Aseprite-format atlas (idle, run, jump, fall); a crate with a
//    normal map, bridge planks, a lantern, sky/mountain/hill/cloud layers. Then it builds a small level: hills, a cave
//    with torches, a ravine with a rope bridge (revolute joints), a hanging lantern (distance joint), stacked crates,
//    platforms, a brick tower, parallax backgrounds, a Camera2D following a Platformer2D player who can dig.
//  - twod.bench [tiles] [sprites]: fills a tilemap and spawns animated sprites to measure the 2D path.
#include <stb_image_write.h>

#include <algorithm>

#include "app.h"
#include "twod.h"

namespace kosmos {

namespace {

// ---- a tiny canvas --------------------------------------------------------------------------------------------------
struct Img {
  int w = 0, h = 0;
  std::vector<u8> px;
  Img(int w_, int h_) : w(w_), h(h_), px((size_t)w_ * h_ * 4, 0) {}
  void set(int x, int y, vec4 c) {
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    u8* p = &px[((size_t)y * w + x) * 4];
    for (int i = 0; i < 4; i++) p[i] = (u8)std::clamp((int)std::lround(c[i] * 255), 0, 255);
  }
  vec4 get(int x, int y) const {
    if (x < 0 || y < 0 || x >= w || y >= h) return vec4(0);
    const u8* p = &px[((size_t)y * w + x) * 4];
    return vec4(p[0], p[1], p[2], p[3]) / 255.0f;
  }
  void rect(int x0, int y0, int x1, int y1, vec4 c) {   // inclusive
    for (int y = y0; y <= y1; y++)
      for (int x = x0; x <= x1; x++) set(x, y, c);
  }
  void circle(float cx, float cy, float r, vec4 c) {
    for (int y = (int)(cy - r - 1); y <= (int)(cy + r + 1); y++)
      for (int x = (int)(cx - r - 1); x <= (int)(cx + r + 1); x++)
        if ((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy) <= r * r) set(x, y, c);
  }
  bool save(const std::string& path) const {
    writeFile(path, "");   // makes the folder
    return stbi_write_png(path.c_str(), w, h, 4, px.data(), w * 4) != 0;
  }
};

float hash2(int x, int y, int seed) { return (float)((hash64((u64)(u32)x * 73856093ULL ^ (u64)(u32)y * 19349663ULL ^ (u64)seed * 83492791ULL) >> 11) * (1.0 / 9007199254740992.0)); }
vec4 rgb(int r, int g, int b, int a = 255) { return vec4(r, g, b, a) / 255.0f; }
vec4 shade(vec4 c, float k) { return vec4(glm::clamp(vec3(c) * k, vec3(0), vec3(1)), c.a); }

// outline every opaque shape with a 1 px dark line (classic pixel-art read at small sizes)
void outline(Img& im, int x0, int y0, int w, int h, vec4 col) {
  std::vector<u8> solid((size_t)w * h);
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) solid[y * w + x] = im.get(x0 + x, y0 + y).a > 0.5f;
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      if (solid[y * w + x]) continue;
      bool n = false;
      for (auto [dx, dy] : {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
        int xx = x + dx, yy = y + dy;
        if (xx >= 0 && yy >= 0 && xx < w && yy < h && solid[yy * w + xx]) n = true;
      }
      if (n) im.set(x0 + x, y0 + y, col);
    }
}

// ---- the tileset ----------------------------------------------------------------------------------------------------
constexpr int T = 16;      // tile pixels
constexpr int COLS = 16;   // atlas columns
enum Mat { Grass, Dirt, Stone };

// one autotile variant: material body, open sides bevelled; grass on an open top. mask: 1 N, 2 E, 4 S, 8 W (same = set)
void drawAuto(Img& im, Img& nm, int cell, Mat m, int mask) {
  int ox = (cell % COLS) * T, oy = (cell / COLS) * T;
  bool openN = !(mask & 1), openE = !(mask & 2), openS = !(mask & 4), openW = !(mask & 8);
  vec4 base = m == Stone ? rgb(112, 112, 122) : rgb(124, 84, 52);
  std::vector<float> height(T * T, 0);
  for (int y = 0; y < T; y++)
    for (int x = 0; x < T; x++) {
      // distance to an open side (image y grows downward: row 0 is the top = north)
      int d = 99;
      if (openN) d = std::min(d, y);
      if (openS) d = std::min(d, T - 1 - y);
      if (openW) d = std::min(d, x);
      if (openE) d = std::min(d, T - 1 - x);
      // round outer corners
      bool cut = (openN && openW && x + y < 2) || (openN && openE && (T - 1 - x) + y < 2) || (openS && openW && x + (T - 1 - y) < 2) ||
                 (openS && openE && (T - 1 - x) + (T - 1 - y) < 2);
      if (cut) continue;
      float n = hash2(x + cell * 31, y, m * 7 + 1);
      vec4 c = base;
      if (m == Stone) {   // blocky stones with dark cracks
        int bx = (x + ((y / 5) % 2) * 3) / 6, by = y / 5;
        float k = 0.85f + 0.25f * hash2(bx, by, 9);
        c = shade(base, k + (n - 0.5f) * 0.1f);
        if (y % 5 == 4 || (x + ((y / 5) % 2) * 3) % 6 == 5) c = shade(base, 0.62f);
      } else {
        c = shade(base, 0.86f + n * 0.24f);
        if (hash2(x, y, cell + 5) > 0.93f) c = rgb(150, 112, 72);   // pebbles
        if (hash2(x, y, cell + 11) > 0.95f) c = rgb(92, 60, 38);
      }
      if (d == 0) c = shade(c, 0.55f);
      else if (d == 1) c = shade(c, 0.8f);
      float hgt = std::min(1.0f, d / 3.0f);
      if (m == Grass && openN && y <= 3 + (int)(hash2(x, 0, cell) * 2.0f)) {   // grass on top
        c = y == 0 ? rgb(78, 160, 64) : shade(rgb(92, 182, 72), 0.92f + hash2(x, y, 3) * 0.16f);
        if (y == 0 && hash2(x, 1, cell) > 0.6f) c = rgb(134, 210, 96);
        hgt = std::min(1.0f, 0.4f + d / 3.0f);
      } else if (m == Grass && (openW || openE) && openN && y <= 6 && d <= 1) {
        c = rgb(78, 150, 60);   // a little grass down the side
      }
      height[y * T + x] = hgt + (n - 0.5f) * 0.15f;
      im.set(ox + x, oy + y, c);
    }
  // normals from the height field (y up in the world = up in the image)
  for (int y = 0; y < T; y++)
    for (int x = 0; x < T; x++) {
      if (im.get(ox + x, oy + y).a < 0.5f) continue;
      auto H = [&](int xx, int yy) { return height[std::clamp(yy, 0, T - 1) * T + std::clamp(xx, 0, T - 1)]; };
      float dx = H(x + 1, y) - H(x - 1, y), dyImg = H(x, y + 1) - H(x, y - 1);
      vec3 n = glm::normalize(vec3(-dx * 1.6f, dyImg * 1.6f, 1.0f));
      nm.set(ox + x, oy + y, vec4(n * 0.5f + 0.5f, 1));
    }
}

void flatNormal(Img& nm, int cell, const std::function<float(int, int)>& height) {
  int ox = (cell % COLS) * T, oy = (cell / COLS) * T;
  for (int y = 0; y < T; y++)
    for (int x = 0; x < T; x++) {
      auto H = [&](int xx, int yy) { return height(std::clamp(xx, 0, T - 1), std::clamp(yy, 0, T - 1)); };
      vec3 n = glm::normalize(vec3(-(H(x + 1, y) - H(x - 1, y)) * 1.6f, (H(x, y + 1) - H(x, y - 1)) * 1.6f, 1.0f));
      nm.set(ox + x, oy + y, vec4(n * 0.5f + 0.5f, 1));
    }
}

void drawSimpleTiles(Img& im, Img& nm) {
  auto at = [&](int cell, int x, int y, vec4 c) { im.set((cell % COLS) * T + x, (cell / COLS) * T + y, c); };
  // 48 brick
  for (int y = 0; y < T; y++)
    for (int x = 0; x < T; x++) {
      int row = y / 4, off = (row % 2) * 4;
      bool mortar = y % 4 == 3 || (x + off) % 8 == 7;
      at(48, x, y, mortar ? rgb(70, 60, 58) : shade(rgb(160, 72, 56), 0.88f + hash2(x / 8, row, 2) * 0.2f + hash2(x, y, 3) * 0.06f));
    }
  flatNormal(nm, 48, [](int x, int y) { int off = ((y / 4) % 2) * 4; return (y % 4 == 3 || (x + off) % 8 == 7) ? 0.0f : 1.0f; });
  // 49 planks (a platform: top half)
  for (int y = 0; y < T; y++)
    for (int x = 0; x < T; x++) {
      int r = y % 8, off = (y / 8) * 5;
      at(49, x, y, r == 0 ? rgb(196, 146, 88) : r == 7 ? rgb(92, 60, 34) : ((x + off) % 10 == 0 && r == 3) ? rgb(80, 54, 30) : shade(rgb(160, 110, 62), 0.9f + hash2(x, y, 4) * 0.15f));
    }
  flatNormal(nm, 49, [](int, int y) { return (y % 8 == 0 || y % 8 == 7) ? 0.3f : 1.0f; });
  // 50 torch (a light source; no collision)
  for (int y = 6; y < T; y++) at(50, 7, y, rgb(110, 72, 40)), at(50, 8, y, rgb(140, 96, 54));
  for (int y = 1; y < 7; y++)
    for (int x = 5; x < 11; x++) {
      float d = glm::length(vec2(x - 7.5f, (y - 4.5f) * 0.8f));
      if (d < 2.8f) at(50, x, y, d < 1.2f ? rgb(255, 250, 200) : d < 2.0f ? rgb(255, 196, 64) : rgb(236, 110, 40));
    }
  flatNormal(nm, 50, [](int, int) { return 0.5f; });
  // 51 gold ore, 52 crystal (glows): stone with inclusions
  for (int cell : {51, 52})
    for (int y = 0; y < T; y++)
      for (int x = 0; x < T; x++) {
        float n = hash2(x, y, cell);
        vec4 c = shade(rgb(108, 106, 116), 0.85f + n * 0.25f);
        float blob = hash2(x / 3, y / 3, cell * 3);
        if (blob > 0.62f) c = cell == 51 ? shade(rgb(232, 190, 64), 0.85f + n * 0.3f) : shade(rgb(96, 210, 255), 0.85f + n * 0.3f);
        at(cell, x, y, c);
      }
  flatNormal(nm, 51, [](int x, int y) { return hash2(x / 3, y / 3, 153) > 0.62f ? 1.0f : 0.5f; });
  flatNormal(nm, 52, [](int x, int y) { return hash2(x / 3, y / 3, 156) > 0.62f ? 1.0f : 0.5f; });
  // 53 sand, 54 log, 55 leaves, 56 metal
  for (int y = 0; y < T; y++)
    for (int x = 0; x < T; x++) {
      at(53, x, y, shade(rgb(222, 198, 132), 0.9f + hash2(x, y, 53) * 0.15f));
      at(54, x, y, (x == 0 || x == 15) ? rgb(70, 46, 26) : shade(rgb(122, 82, 46), 0.85f + 0.2f * (x % 4 == 1) + hash2(x, y, 54) * 0.08f));
      if (hash2(x, y, 55) > 0.12f) at(55, x, y, shade(rgb(62, 140, 60), 0.75f + hash2(x, y, 56) * 0.4f));
      bool rivet = (x == 2 || x == 13) && (y == 2 || y == 13);
      at(56, x, y, rivet ? rgb(220, 224, 230) : (x == 0 || y == 0) ? rgb(190, 196, 206) : (x == 15 || y == 15) ? rgb(84, 88, 98) : shade(rgb(150, 156, 168), 0.95f + hash2(x, y, 57) * 0.08f));
    }
  flatNormal(nm, 53, [](int x, int y) { return hash2(x, y, 99) * 0.3f; });
  flatNormal(nm, 54, [](int x, int) { return x % 4 == 1 ? 1.0f : 0.6f; });
  flatNormal(nm, 55, [](int x, int y) { return hash2(x, y, 56); });
  flatNormal(nm, 56, [](int x, int y) { return (x == 0 || y == 0 || x == 15 || y == 15) ? 0.2f : ((x == 2 || x == 13) && (y == 2 || y == 13)) ? 1.4f : 1.0f; });
  // 64.. background walls: darker, flat
  const vec4 walls[4] = {rgb(70, 48, 34), rgb(62, 62, 70), rgb(88, 46, 40), rgb(84, 60, 38)};
  for (int i = 0; i < 4; i++)
    for (int y = 0; y < T; y++)
      for (int x = 0; x < T; x++) {
        vec4 c = shade(walls[i], 0.85f + hash2(x, y, 64 + i) * 0.25f);
        if (i == 1 && (y % 5 == 4 || (x + ((y / 5) % 2) * 3) % 6 == 5)) c = shade(walls[i], 0.7f);
        if (i == 2 && (y % 4 == 3 || (x + ((y / 4) % 2) * 4) % 8 == 7)) c = shade(walls[i], 0.65f);
        if (i == 3 && x % 5 == 0) c = shade(walls[i], 0.7f);
        at(64 + i, x, y, c);
      }
  for (int i = 0; i < 4; i++) flatNormal(nm, 64 + i, [i](int x, int y) { return hash2(x, y, 70 + i) * 0.4f; });
}

json autotileDef(int id, const char* name, int row, std::vector<int> connects) {
  json frames = json::array();
  for (int m = 0; m < 16; m++) frames.push_back(row * COLS + m);
  json d = {{"id", id}, {"name", name}, {"solid", true}, {"autotile", "cardinal"}, {"frame", row * COLS}, {"frames", frames}};
  if (!connects.empty()) d["connects"] = connects;
  return d;
}

void writeTileset(const std::string& dir) {
  Img im(COLS * T, 5 * T), nm(COLS * T, 5 * T);
  for (int m = 0; m < 16; m++) {
    drawAuto(im, nm, m, Grass, m);
    drawAuto(im, nm, 16 + m, Stone, m);
    drawAuto(im, nm, 32 + m, Dirt, m);
  }
  drawSimpleTiles(im, nm);
  for (int y = 0; y < nm.h; y++)   // flat normals where there is no tile (keeps filtering clean)
    for (int x = 0; x < nm.w; x++)
      if (nm.get(x, y).a == 0) nm.set(x, y, vec4(0.5f, 0.5f, 1, 1));
  im.save(dir + "/tiles.png");
  nm.save(dir + "/tiles_n.png");
  json tiles = json::array();
  tiles.push_back(autotileDef(1, "grass", 0, {2, 3, 5, 6}));
  tiles.push_back(autotileDef(2, "dirt", 2, {1, 3, 5, 6}));
  tiles.push_back(autotileDef(3, "stone", 1, {1, 2, 5, 6}));
  tiles.push_back({{"id", 4}, {"name", "brick"}, {"frame", 48}, {"solid", true}});
  tiles.push_back({{"id", 5}, {"name", "gold ore"}, {"frame", 51}, {"solid", true}});
  tiles.push_back({{"id", 6}, {"name", "crystal"}, {"frame", 52}, {"solid", true}, {"light", {0.35, 0.8, 1.0, 5}}});
  tiles.push_back({{"id", 7}, {"name", "planks"}, {"frame", 49}, {"solid", true}, {"friction", 0.8}});
  tiles.push_back({{"id", 8}, {"name", "torch"}, {"frame", 50}, {"solid", false}, {"light", {1.0, 0.62, 0.28, 7}}});
  tiles.push_back({{"id", 9}, {"name", "sand"}, {"frame", 53}, {"solid", true}});
  tiles.push_back({{"id", 10}, {"name", "log"}, {"frame", 54}, {"solid", false}});
  tiles.push_back({{"id", 11}, {"name", "leaves"}, {"frame", 55}, {"solid", false}});
  tiles.push_back({{"id", 12}, {"name", "metal"}, {"frame", 56}, {"solid", true}, {"friction", 0.3}});
  tiles.push_back({{"id", 20}, {"name", "dirt wall"}, {"frame", 64}, {"solid", false}});
  tiles.push_back({{"id", 21}, {"name", "stone wall"}, {"frame", 65}, {"solid", false}});
  tiles.push_back({{"id", 22}, {"name", "brick wall"}, {"frame", 66}, {"solid", false}});
  tiles.push_back({{"id", 23}, {"name", "wood wall"}, {"frame", 67}, {"solid", false}});
  saveJson(dir + "/tiles.tileset.json", json{{"format", "kosmos.tileset/1"}, {"image", "tiles.png"}, {"normalImage", "tiles_n.png"}, {"tileSize", {T, T}}, {"tiles", tiles}});
}

// ---- the explorer (an original character): 16x24 frames, Aseprite JSON ---------------------------------------------
// pose: body bob, front/back leg (x offset, lift), arm swing; 12 frames: idle 0-3, run 4-9, jump 10, fall 11
void drawHero(Img& im, int fx, int bob, int legA, int liftA, int legB, int liftB, int arm, bool armsUp) {
  int ox = fx * 16;
  vec4 suit = rgb(232, 118, 44), suitDark = rgb(176, 78, 30), helmet = rgb(236, 240, 244), helmetShade = rgb(186, 194, 206);
  vec4 visor = rgb(52, 196, 200), visorHi = rgb(196, 250, 246), pack = rgb(120, 128, 140), boot = rgb(58, 48, 54), belt = rgb(90, 58, 40);
  int b = bob;
  // back leg, back arm (behind the body)
  im.rect(ox + 6 + legB, 17 + b - liftB, ox + 7 + legB, 21 - liftB, suitDark);
  im.rect(ox + 5 + legB, 22 - liftB, ox + 7 + legB, 22 - liftB, boot);
  if (armsUp) im.rect(ox + 5, 7 + b, ox + 5, 11 + b, suitDark);
  else im.rect(ox + 6 - arm, 12 + b, ox + 6 - arm, 15 + b, suitDark);
  // backpack and body
  im.rect(ox + 3, 11 + b, ox + 5, 16 + b, pack);
  im.rect(ox + 3, 11 + b, ox + 3, 16 + b, shade(pack, 0.8f));
  im.rect(ox + 5, 11 + b, ox + 11, 17 + b, suit);
  im.rect(ox + 5, 16 + b, ox + 11, 16 + b, belt);
  im.rect(ox + 10, 12 + b, ox + 11, 14 + b, shade(suit, 1.12f));
  // helmet with visor (it faces right)
  im.circle(ox + 8.5f, 6.5f + b, 5.0f, helmet);
  im.rect(ox + 4, 8 + b, ox + 6, 10 + b, helmetShade);
  im.rect(ox + 8, 4 + b, ox + 12, 7 + b, visor);
  im.set(ox + 11, 4 + b, visorHi);
  im.set(ox + 12, 5 + b, visorHi);
  im.rect(ox + 7, 10 + b, ox + 10, 10 + b, helmetShade);
  // front leg and arm
  im.rect(ox + 9 + legA, 17 + b - liftA, ox + 10 + legA, 21 - liftA, suit);
  im.rect(ox + 9 + legA, 22 - liftA, ox + 11 + legA, 22 - liftA, boot);
  if (armsUp) im.rect(ox + 11, 7 + b, ox + 12, 11 + b, suit);
  else {
    im.rect(ox + 8 + arm, 12 + b, ox + 9 + arm, 15 + b, suit);
    im.set(ox + 8 + arm, 16 + b, rgb(240, 200, 170));
  }
  outline(im, ox, 0, 16, 24, rgb(36, 28, 40));
}

void writeHero(const std::string& dir) {
  Img im(16 * 12, 24);
  // idle: breathing
  drawHero(im, 0, 0, 0, 0, 0, 0, 0, false);
  drawHero(im, 1, 0, 0, 0, 0, 0, 0, false);
  drawHero(im, 2, 1, 0, 0, 0, 0, 0, false);
  drawHero(im, 3, 1, 0, 0, 0, 0, 0, false);
  // run: legs scissor, arms swing, body bobs
  const int legA[6] = {2, 1, -1, -2, -1, 1}, liftA[6] = {0, 2, 2, 0, 0, 0}, legB[6] = {-2, -1, 1, 2, 1, -1}, liftB[6] = {0, 0, 0, 0, 2, 2};
  const int arm[6] = {-1, 0, 1, 1, 0, -1}, bob[6] = {0, 1, 1, 0, 1, 1};
  for (int i = 0; i < 6; i++) drawHero(im, 4 + i, bob[i], legA[i], liftA[i], legB[i], liftB[i], arm[i], false);
  drawHero(im, 10, 0, 1, 3, -1, 1, 0, true);   // jump
  drawHero(im, 11, 0, 2, 0, -2, 1, 0, true);   // fall
  im.save(dir + "/hero.png");
  nlohmann::ordered_json frames = nlohmann::ordered_json::object();
  const int dur[12] = {260, 260, 260, 260, 90, 90, 90, 90, 90, 90, 100, 100};
  for (int i = 0; i < 12; i++)
    frames["hero " + std::to_string(i) + ".aseprite"] = {{"frame", {{"x", i * 16}, {"y", 0}, {"w", 16}, {"h", 24}}}, {"rotated", false}, {"trimmed", false},
                                                          {"spriteSourceSize", {{"x", 0}, {"y", 0}, {"w", 16}, {"h", 24}}}, {"sourceSize", {{"w", 16}, {"h", 24}}}, {"duration", dur[i]}};
  nlohmann::ordered_json tags = nlohmann::ordered_json::array();
  tags.push_back({{"name", "idle"}, {"from", 0}, {"to", 3}, {"direction", "pingpong"}});
  tags.push_back({{"name", "run"}, {"from", 4}, {"to", 9}, {"direction", "forward"}});
  tags.push_back({{"name", "jump"}, {"from", 10}, {"to", 10}, {"direction", "forward"}});
  tags.push_back({{"name", "fall"}, {"from", 11}, {"to", 11}, {"direction", "forward"}});
  nlohmann::ordered_json j = {{"frames", frames},
                              {"meta", {{"app", "Kosmos 2D template (drawn procedurally)"}, {"image", "hero.png"}, {"format", "RGBA8888"}, {"size", {{"w", 192}, {"h", 24}}}, {"scale", "1"}, {"frameTags", tags}}}};
  writeFile(dir + "/hero.json", j.dump(1));
}

void writeProps(const std::string& dir) {
  // crate + normal map
  Img c(16, 16), cn(16, 16);
  std::vector<float> h(256, 0);
  for (int y = 0; y < 16; y++)
    for (int x = 0; x < 16; x++) {
      bool frame = x < 2 || y < 2 || x > 13 || y > 13, brace = std::abs(x - y) <= 1 || std::abs(x - (15 - y)) <= 1;
      vec4 col = frame ? rgb(150, 98, 50) : brace ? rgb(170, 118, 64) : shade(rgb(124, 84, 46), 0.9f + (y % 4 == 0 ? -0.15f : 0.0f) + hash2(x, y, 7) * 0.1f);
      if ((x == 1 || x == 14) && (y == 1 || y == 14)) col = rgb(200, 200, 210);
      c.set(x, y, col);
      h[y * 16 + x] = frame ? 1.0f : brace ? 0.8f : (y % 4 == 0 ? 0.3f : 0.5f);
    }
  for (int y = 0; y < 16; y++)
    for (int x = 0; x < 16; x++) {
      auto H = [&](int xx, int yy) { return h[std::clamp(yy, 0, 15) * 16 + std::clamp(xx, 0, 15)]; };
      vec3 n = glm::normalize(vec3(-(H(x + 1, y) - H(x - 1, y)) * 1.5f, (H(x, y + 1) - H(x, y - 1)) * 1.5f, 1));
      cn.set(x, y, vec4(n * 0.5f + 0.5f, 1));
    }
  outline(c, 0, 0, 16, 16, rgb(60, 36, 20));
  c.save(dir + "/crate.png");
  cn.save(dir + "/crate_n.png");
  // bridge plank 16x4
  Img p(16, 4);
  for (int y = 0; y < 4; y++)
    for (int x = 0; x < 16; x++) p.set(x, y, y == 0 ? rgb(190, 140, 84) : y == 3 ? rgb(84, 56, 32) : shade(rgb(150, 104, 58), 0.9f + hash2(x, y, 9) * 0.15f));
  p.set(1, 1, rgb(60, 60, 66));
  p.set(14, 1, rgb(60, 60, 66));
  p.save(dir + "/plank.png");
  // lantern 8x10 (glows)
  Img l(8, 10);
  l.rect(3, 0, 4, 1, rgb(70, 70, 80));
  l.rect(1, 2, 6, 2, rgb(90, 90, 100));
  l.rect(1, 3, 6, 8, rgb(255, 214, 120));
  l.rect(3, 4, 4, 6, rgb(255, 250, 220));
  l.rect(1, 9, 6, 9, rgb(90, 90, 100));
  l.rect(1, 3, 1, 8, rgb(110, 110, 120));
  l.rect(6, 3, 6, 8, rgb(110, 110, 120));
  l.save(dir + "/lantern.png");
  // sky gradient
  Img sky(4, 64);
  for (int y = 0; y < 64; y++) {
    float t = y / 63.0f;
    vec3 col = glm::mix(vec3(0.33f, 0.55f, 0.85f), vec3(0.78f, 0.88f, 0.96f), t * t);
    for (int x = 0; x < 4; x++) sky.set(x, y, vec4(col, 1));
  }
  sky.save(dir + "/sky.png");
  // mountains and hills: silhouettes that tile horizontally
  auto layer = [&](const char* name, int w, int hgt, vec3 col, vec3 top, float base, float amp, int seed) {
    Img m(w, hgt);
    for (int x = 0; x < w; x++) {
      float t = x / (float)w * (float)TAU;
      float s = base + amp * (0.55f * std::sin(t * 2 + seed) + 0.3f * std::sin(t * 5 + seed * 2.1f) + 0.15f * std::sin(t * 11 + seed * 0.7f));
      int top0 = (int)(hgt - s);
      for (int y = std::max(0, top0); y < hgt; y++) {
        vec3 c = glm::mix(top, col, std::min(1.0f, (y - top0) / 6.0f));
        if (s > base + amp * 0.45f && y - top0 < (s - base - amp * 0.45f) * 0.6f) c = glm::mix(vec3(0.9f, 0.93f, 0.97f), c, 0.25f);   // snow on the peaks
        c *= 0.92f + 0.08f * hash2(x / 3, y / 3, seed);
        m.set(x, y, vec4(c, 1));
      }
    }
    m.save(dir + "/" + name);
  };
  layer("mountains.png", 256, 128, vec3(0.36f, 0.44f, 0.62f), vec3(0.5f, 0.58f, 0.74f), 52, 30, 1);
  layer("hills.png", 256, 96, vec3(0.2f, 0.4f, 0.32f), vec3(0.34f, 0.56f, 0.38f), 44, 16, 4);
  // a cloud
  Img cl(48, 20);
  for (auto [cx, cy, r] : {std::tuple{12.f, 12.f, 7.f}, {22.f, 9.f, 9.f}, {33.f, 12.f, 7.f}, {26.f, 14.f, 6.f}}) cl.circle(cx, cy, r, rgb(250, 252, 255));
  for (int x = 0; x < 48; x++)
    for (int y = 14; y < 20; y++)
      if (cl.get(x, y).a > 0) cl.set(x, y, rgb(222, 230, 242));
  cl.save(dir + "/cloud.png");
}

// ---- the level ------------------------------------------------------------------------------------------------------
int surfaceAt(int x) {
  if (x >= -4 && x <= 10) return 0;   // a flat start
  return (int)std::lround(2.2 * std::sin(x * 0.16) + 1.6 * std::sin(x * 0.051 + 1.3) - 0.6);
}

Entity* spriteEntity(Scene& sc, const char* name, const std::string& tex, dvec3 pos, float ppu, int layer, u32 parent = 0) {
  Entity* e = sc.create(name, parent);
  e->pos = pos;
  Sprite* s = sc.add<Sprite>(e);
  s->texture = tex;
  s->pixelsPerUnit = ppu;
  s->layer = layer;
  return e;
}

}  // namespace

void build2DWorld(Scene& sc, const std::string& projectDir) {
  std::string dir = projectDir + "/assets";
  writeTileset(dir);
  writeHero(dir);
  writeProps(dir);
  sc.clear();
  sc.name = "2D level";
  Entity* world = sc.create("World");
  sc.add<World>(world)->gravity = vec3(0, -30, 0);

  // lights: a cool ambient and a low warm sun (shows the normal maps); torches and crystals glow on their own
  Entity* amb = sc.create("Ambient Light");
  Light2D* al = sc.add<Light2D>(amb);
  al->type = Light2DType::Ambient;
  al->color = vec3(0.62f, 0.66f, 0.8f);
  al->intensity = 1;
  Entity* sun = sc.create("Sun Light");
  Light2D* sl = sc.add<Light2D>(sun);
  sl->type = Light2DType::Directional;
  sl->color = vec3(1.0f, 0.86f, 0.62f);
  sl->intensity = 0.45f;
  sl->height = 0.8f;
  sl->angle = glm::radians(-60.0);

  // backgrounds (parallax, unlit)
  Entity* bg = sc.create("Backgrounds");
  {
    Entity* e = spriteEntity(sc, "Sky", "assets/sky.png", dvec3(0, 0, -50), 1, -100, bg->id);
    e->scale = vec3(30, 1.1f, 1);
    Sprite* s = e->get<Sprite>();
    s->parallax = 0;
    s->lit = false;
    s->filter = Filter2D::Linear;
    Entity* m = spriteEntity(sc, "Mountains", "assets/mountains.png", dvec3(0, -5, -40), 8, -90, bg->id);
    m->get<Sprite>()->parallax = 0.12f, m->get<Sprite>()->repeatX = 8, m->get<Sprite>()->pivotY = 0;
    m->get<Sprite>()->lit = false;
    Entity* h = spriteEntity(sc, "Hills", "assets/hills.png", dvec3(0, -4, -30), 10, -80, bg->id);
    h->get<Sprite>()->parallax = 0.3f, h->get<Sprite>()->repeatX = 10, h->get<Sprite>()->pivotY = 0;
    h->get<Sprite>()->lit = false;
    for (int i = 0; i < 6; i++) {
      Entity* c = spriteEntity(sc, "Cloud", "assets/cloud.png", dvec3(-40 + i * 19.0, 9 + (i % 3) * 2.5, -45), 8, -95, bg->id);
      c->get<Sprite>()->parallax = 0.06f + 0.02f * (i % 3);
      c->get<Sprite>()->lit = false;
      c->get<Sprite>()->alpha = 0.9f;
    }
  }

  // tilemaps: background walls behind the ground, then the ground (collides)
  Entity* back = sc.create("Walls");
  back->pos.z = -1;
  Tilemap* walls = sc.add<Tilemap>(back);
  walls->tileset = "assets/tiles.tileset.json";
  walls->collision = false;
  walls->layer = -10;
  walls->color = vec3(0.62f);
  Entity* ground = sc.create("Ground");
  Tilemap* tm = sc.add<Tilemap>(ground);
  tm->tileset = "assets/tiles.tileset.json";
  const int X0 = -34, X1 = 96, YB = -30;
  Rng rng(7);
  for (int x = X0; x <= X1; x++) {
    int s = surfaceAt(x);
    for (int y = YB; y <= s; y++) {
      int depth = s - y;
      u16 id = depth == 0 ? 1 : depth <= 3 ? 2 : 3;
      if (id == 3 && rng.chance(0.03)) id = 5;
      tm->set(x, y, id);
      if (depth >= 1) walls->set(x, y, depth <= 4 ? 20 : 21);
    }
  }
  for (int y = YB; y <= 24; y++) tm->set(X0, y, 12), tm->set(X1, y, 12);   // level walls
  // the cave: an ellipse under the hills, reached by a shaft
  for (int y = -16; y <= -2; y++)
    for (int x = 14; x <= 40; x++) {
      double dx = (x - 27) / 12.5, dy = (y + 9.0) / 5.5;   // centre (27, -9)
      if (dx * dx + dy * dy < 1.0 + 0.15 * std::sin(x * 1.3) * std::cos(y * 0.9)) tm->set(x, y, 0);
    }
  for (int y = -6; y <= surfaceAt(16) + 1; y++) tm->set(16, y, 0), tm->set(17, y, 0);
  for (int x : {19, 24, 30, 35}) {   // torches on the cave floor
    int y = -16;
    while (y < -2 && tm->get(x, y)) y++;
    tm->set(x, y, 8);
  }
  for (int y : {-6, -9, -12}) {   // crystals in the right wall
    int x = 27;
    while (x < 45 && !tm->get(x, y)) x++;
    tm->set(x, y, 6);
  }
  // the ravine and the rope bridge
  const int RA = 54, RB = 63;
  for (int x = RA; x <= RB; x++)
    for (int y = -12; y <= 8; y++) tm->set(x, y, 0);
  int bridgeY = std::max(surfaceAt(RA - 1), surfaceAt(RB + 1));
  for (int y = surfaceAt(RA - 1) + 1; y <= bridgeY; y++) tm->set(RA - 1, y, 3);
  for (int y = surfaceAt(RB + 1) + 1; y <= bridgeY; y++) tm->set(RB + 1, y, 3);
  // floating platforms and a brick tower with a lookout
  int py = surfaceAt(-14) + 3;
  for (auto [x0, x1, y] : {std::tuple{-15, -11, py}, {-9, -6, py + 3}, {44, 48, surfaceAt(46) + 3}, {82, 86, surfaceAt(84) + 3}})
    for (int x = x0; x <= x1; x++) tm->set(x, y, 7);
  int tb = surfaceAt(72);
  for (int y = tb + 1; y <= tb + 8; y++) {
    if (y > tb + 2) tm->set(70, y, 4);   // a door on the left
    tm->set(76, y, 4);
    for (int x = 71; x <= 75; x++) walls->set(x, y, 22);
  }
  for (int x = 70; x <= 76; x++) tm->set(x, tb + 9, 7);
  tm->set(73, tb + 3, 8);
  // a tree (non-solid decoration in the ground layer)
  for (int y = surfaceAt(-20) + 1; y <= surfaceAt(-20) + 5; y++) tm->set(-20, y, 10);
  for (int y = 0; y < 4; y++)
    for (int x = -23; x <= -17; x++)
      if (std::abs(x + 20) + y < 5) tm->set(x, surfaceAt(-20) + 5 + y, 11);

  // the player: sprite atlas + animator + the built-in platformer, a lamp, a digging tool
  Entity* pl = spriteEntity(sc, "Player", "assets/hero.json", dvec3(0, 1.05, 0), 16, 10);
  pl->get<Sprite>()->pivotY = 0;
  sc.add<SpriteAnimator>(pl)->clip = "idle";
  Script* ps = sc.add<Script>(pl);
  ps->behaviour = "Platformer2D";
  ps->props = {{"local", 0}, {"speed", 7.0}, {"jumpSpeed", 14.0}};
  Body2D* pb = sc.add<Body2D>(pl);
  pb->type = Body2DType::Dynamic;
  pb->fixedRotation = true;
  pb->canSleep = false;
  Collider2D* pc = sc.add<Collider2D>(pl);
  pc->shape = Shape2D::Capsule;
  pc->size = vec3(0.3f, 0.42f, 0);
  pc->offset = vec3(0, 0.72f, 0);
  pc->friction = 0;
  Entity* lamp = sc.create("Lamp", pl->id);
  lamp->pos = dvec3(0.1, 1.0, 0);
  Light2D* ll = sc.add<Light2D>(lamp);
  ll->radius = 5;
  ll->intensity = 0.8f;
  ll->color = vec3(1.0f, 0.9f, 0.7f);
  Entity* tool = sc.create("Digger", pl->id);
  tool->pos = dvec3(0, 0.9, 0);
  Script* ds = sc.add<Script>(tool);
  ds->behaviour = "TileDigger2D";
  ds->props = {{"local", 0}, {"reach", 5.0}, {"tile", 2}, {"tilemap", (int)ground->id}};

  // crates (dynamic, normal-mapped)
  for (int i = 0; i < 6; i++) {
    int col = i < 3 ? i : i < 5 ? i - 3 : 0, row = i < 3 ? 0 : i < 5 ? 1 : 2;
    Entity* c = spriteEntity(sc, "Crate", "assets/crate.png", dvec3(6 + col * 1.02 + row * 0.5, 1.5 + row * 1.02, 0), 16, 5);
    c->get<Sprite>()->normalMap = "assets/crate_n.png";
    sc.add<Body2D>(c);
    Collider2D* cc = sc.add<Collider2D>(c);
    cc->size = vec3(0.5f, 0.5f, 0);
    cc->density = 0.6f;
  }
  // the rope bridge: planks joined by revolute joints, pinned to both sides
  double bx0 = RA, bx1 = RB + 1, by = bridgeY + 1 - 0.12;
  int n = (int)std::round((bx1 - bx0) / 1.0);
  u32 prev = 0;
  for (int i = 0; i < n; i++) {
    Entity* p = spriteEntity(sc, "Plank", "assets/plank.png", dvec3(bx0 + i + 0.5, by, 0), 16, 4);
    Body2D* b = sc.add<Body2D>(p);
    b->linearDamping = 0.2f;
    Collider2D* c = sc.add<Collider2D>(p);
    c->size = vec3(0.48f, 0.12f, 0);
    c->density = 2;
    Joint2D* j = sc.add<Joint2D>(p);
    j->type = Joint2DType::Revolute;
    j->other = (int)prev;
    j->anchor = vec3(-0.5f, 0, 0);
    if (!prev) j->otherAnchor = vec3(bx0, by, 0);
    prev = p->id;
  }
  Entity* bend = sc.create("Bridge End");
  bend->pos = dvec3(bx1, by, 0);
  sc.add<Body2D>(bend)->type = Body2DType::Static;
  Joint2D* bj = sc.add<Joint2D>(bend);
  bj->type = Joint2DType::Revolute;
  bj->other = (int)prev;
  // a lantern swinging on a chain in the cave (distance joint) with its own light
  Entity* lan = spriteEntity(sc, "Lantern", "assets/lantern.png", dvec3(27.5, -6.2, 0), 16, 6);
  lan->get<Sprite>()->emissive = 0.6f;
  sc.add<Body2D>(lan)->angularDamping = 0.5f;
  Collider2D* lc = sc.add<Collider2D>(lan);
  lc->shape = Shape2D::Circle;
  lc->size = vec3(0.25f, 0, 0);
  Joint2D* lj = sc.add<Joint2D>(lan);
  lj->type = Joint2DType::Distance;
  lj->anchor = vec3(0, 0.3f, 0);
  lj->otherAnchor = vec3(26.0f, -3.0f, 0);
  Light2D* lanL = sc.add<Light2D>(lan);
  lanL->radius = 7;
  lanL->intensity = 1.1f;
  lanL->color = vec3(1.0f, 0.75f, 0.4f);
  lanL->flicker = true;

  // the camera
  Entity* cam = sc.create("Camera");
  cam->pos = dvec3(0, 3, 10);
  Camera2D* c2 = sc.add<Camera2D>(cam);
  c2->target = (int)pl->id;
  c2->size = 14;
  c2->pixelsPerUnit = 16;
  c2->limits = true;
  c2->minX = X0 + 0.5f, c2->maxX = X1 + 0.5f, c2->minY = YB, c2->maxY = 30;
  c2->background = vec3(0.45f, 0.64f, 0.88f);
}

// ---- benchmark ------------------------------------------------------------------------------------------------------
void registerTwoDTemplate() {
  registerCommand("twod.bench", "twod.bench [tiles=100000] [sprites=10000] | twod.bench clear: a tilemap and animated sprites to measure the 2D path", [](auto& a) {
    Scene& sc = engine().scene;
    for (auto& [id, e] : sc.entities())
      if (e->name == "Bench") {
        editorPushUndo("twod.bench clear");
        sc.destroy(id);
        break;
      }
    if (a.size() > 1 && a[1] == "clear") return json("cleared");
    int tiles = a.size() > 1 ? std::stoi(a[1]) : 100000, sprites = a.size() > 2 ? std::stoi(a[2]) : 10000;
    std::string tset, atlas;
    for (auto& [id, e] : sc.entities()) {
      if (Tilemap* t = e->get<Tilemap>(); t && tset.empty()) tset = t->tileset;
      if (Sprite* s = e->get<Sprite>(); s && s->texture.ends_with(".json") && atlas.empty()) atlas = s->texture;
    }
    if (tset.empty()) return json{{"error", "needs a tilemap with a tileset in the scene (the 2d template has one)"}};
    editorPushUndo("twod.bench");
    Entity* root = sc.create("Bench");
    root->pos = dvec3(0, 60, 0);
    Entity* te = sc.create("Bench Tiles", root->id);
    Tilemap* tm = sc.add<Tilemap>(te);
    tm->tileset = tset;
    tm->collision = false;
    tm->layer = 20;
    tm->resolve();
    int w = std::max(1, (int)std::sqrt(tiles * 1.6)), h = (tiles + w - 1) / w;
    Rng r(42);
    const u16 ids[] = {1, 2, 3, 4, 5, 7, 9, 12};
    int placed = 0;
    for (int y = 0; y < h && placed < tiles; y++)
      for (int x = 0; x < w && placed < tiles; x++, placed++) tm->set(x - w / 2, y, ids[r.next() % 8]);
    for (int i = 0; i < sprites; i++) {
      Entity* e = sc.create("S", root->id);
      e->pos = dvec3(r.range(-w * 0.5, w * 0.5), r.range(0, h), 0.1);
      Sprite* s = sc.add<Sprite>(e);
      s->texture = atlas.empty() ? "assets/crate.png" : atlas;
      s->layer = 21;
      s->flipX = r.chance(0.5);
      if (!atlas.empty()) {
        SpriteAnimator* an = sc.add<SpriteAnimator>(e);
        an->clip = r.chance(0.5) ? "run" : "idle";
        an->time = (float)r.uniform();
      }
    }
    return json{{"tiles", tm->tileCount()}, {"sprites", sprites}, {"width", w}, {"height", h}, {"center", {0, 60 + h * 0.5}}};
  });
}

}  // namespace kosmos
