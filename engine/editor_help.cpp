// editor_help.cpp: the Help menu and the Help panel.
//  - Manual: docs/manual/*.md (and a project's docs/*.md) drawn by a small markdown renderer. It handles headings,
//    paragraphs, - and 1. lists, > tips, ``` code, | tables |, ---, and inline **bold**, *italic*, `code` and
//    [links](page.md or https://...). The inline spans follow DokuQuest launcher/news.cpp (the owner's code).
//  - Reference: generated live from the running engine, searchable. It lists:
//      * component types and their fields (type, range, default, description);
//      * behaviours and their settings;
//      * console/live-API commands;
//      * input actions;
//      * the Luau API (the top of engine/script.h).
//  - Commands: help.open <page|search>, help.reference [query] (JSON, for agents and the MCP adapter),
//    help.manual [page] (the page's markdown).
#include <SDL.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <filesystem>

#include "editor_internal.h"

namespace kosmos {

namespace {
struct Page {
  std::string key, title, path;
};
std::vector<Page> g_pages;
double g_pagesAt = -100;
std::string g_page = "getting-started";   // what the Manual shows
std::string g_text;                       // its markdown
std::string g_textFor;
int g_tab = 0;                            // 0 manual, 1 reference
std::string g_refQuery;
bool g_focus = false;

void loadPages() {
  if (nowSeconds() - g_pagesAt < 2) return;
  g_pagesAt = nowSeconds();
  g_pages.clear();
  auto scan = [](const std::string& dir) {
    for (auto& f : listDir(dir)) {
      if (!f.ends_with(".md")) continue;
      Page p;
      p.key = f.substr(0, f.size() - 3);
      p.path = dir + "/" + f;
      std::string t;
      readFile(p.path, t);
      size_t h = t.find("# ");
      p.title = h == std::string::npos ? p.key : t.substr(h + 2, t.find('\n', h) - h - 2);
      g_pages.push_back(p);
    }
  };
  scan(paths::root() + "/docs/manual");
  if (!paths::project().empty()) scan(paths::projectFile("docs"));
  // (parity2) tutorials after the first page, then the systems a person meets, in the order they meet them
  static const char* order[] = {"getting-started",       "tutorial-walkaround",   "tutorial-driving",       "tutorial-space",  "tutorial-platformer",
                                "tutorial-rpg",          "editor-basics",         "scenes-and-entities",    "prefabs",         "game-types",
                                "scripting-luau",        "luau-api",              "input-actions",          "game-ui",         "audio",
                                "physics-and-vehicles",  "animation-and-timelines", "ai-and-navigation",    "networking",      "saving-games",
                                "achievements-and-stores", "exporting",           "working-with-ai",        "troubleshooting"};
  auto rank = [](const std::string& k) {
    for (int i = 0; i < (int)std::size(order); i++)
      if (k == order[i]) return i;
    return 100;
  };
  std::stable_sort(g_pages.begin(), g_pages.end(), [&](const Page& a, const Page& b) { return rank(a.key) < rank(b.key); });
}
const Page* findPage(const std::string& key) {
  loadPages();
  for (auto& p : g_pages)
    if (p.key == key || p.title == key) return &p;
  return nullptr;
}

// ---- markdown --------------------------------------------------------------------------------------------------------
enum : u8 { S_PLAIN = 0, S_BOLD = 1, S_ITALIC = 2, S_CODE = 4, S_LINK = 8 };
struct Span {
  std::string text, link;
  u8 style = 0;
};
std::vector<Span> parseInline(const std::string& s) {
  std::vector<Span> out;
  u8 st = 0;
  std::string cur;
  auto flush = [&] {
    if (!cur.empty()) out.push_back({cur, "", st});
    cur.clear();
  };
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '`') {
      flush();
      st ^= S_CODE;
      continue;
    }
    if (!(st & S_CODE) && s[i] == '[') {   // [text](target)
      size_t close = s.find("](", i), end = close == std::string::npos ? close : s.find(')', close);
      if (close != std::string::npos && end != std::string::npos) {
        flush();
        out.push_back({s.substr(i + 1, close - i - 1), s.substr(close + 2, end - close - 2), (u8)(st | S_LINK)});
        i = end;
        continue;
      }
    }
    if (!(st & S_CODE) && s[i] == '*') {
      flush();
      if (i + 1 < s.size() && s[i + 1] == '*') {
        st ^= S_BOLD;
        i++;
      } else st ^= S_ITALIC;
      continue;
    }
    cur += s[i];
  }
  flush();
  return out;
}

void openLink(const std::string& link) {
  if (link.rfind("http", 0) == 0) {
    SDL_OpenURL(link.c_str());
    return;
  }
  std::string k = link;
  if (size_t h = k.find('#'); h != std::string::npos) k = k.substr(0, h);
  if (k.ends_with(".md")) k = k.substr(0, k.size() - 3);
  k = k.substr(k.find_last_of('/') + 1);
  if (findPage(k)) {
    g_page = k;
    g_tab = 0;
  } else if (k.rfind("ref:", 0) == 0) {
    g_refQuery = k.substr(4);
    g_tab = 1;
  }
}

// words of one paragraph, wrapped by hand so inline styles can mix
void drawSpans(const std::vector<Span>& spans) {
  Engine& en = engine();
  float startX = ImGui::GetCursorPosX();
  float right = startX + ImGui::GetContentRegionAvail().x - 4;
  bool first = true, space = false;
  for (auto& sp : spans) {
    const std::string& s = sp.text;
    size_t p = 0;
    while (p < s.size()) {
      if (s[p] == ' ') {
        space = true;
        p++;
        continue;
      }
      size_t e = s.find(' ', p);
      if (e == std::string::npos) e = s.size();
      std::string word = s.substr(p, e - p);
      p = e;
      bool code = sp.style & S_CODE;
      if (code) ImGui::PushFont(en.monoFont);
      float w = ImGui::CalcTextSize(word.c_str()).x, gap = space ? ImGui::CalcTextSize(" ").x : 0;
      if (!first) {
        float x = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ImGui::GetScrollX() + gap;
        if (x + w > right) ImGui::SetCursorPosX(startX);   // a new line
        else ImGui::SameLine(0, gap);
      }
      ImVec4 col = sp.style & S_LINK ? ImVec4(0.45f, 0.75f, 1, 1) : sp.style & S_BOLD ? ImVec4(1, 0.95f, 0.8f, 1) : code ? ImVec4(0.75f, 0.92f, 0.75f, 1)
                   : sp.style & S_ITALIC ? ImVec4(0.8f, 0.85f, 0.95f, 1) : ImGui::GetStyle().Colors[ImGuiCol_Text];
      if (code) {
        ImVec2 a = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(a.x - 2, a.y), ImVec2(a.x + w + 2, a.y + ImGui::GetTextLineHeight()), IM_COL32(40, 48, 62, 255), 3);
      }
      ImGui::TextColored(col, "%s", word.c_str());
      if (sp.style & S_LINK) {
        if (ImGui::IsItemHovered()) {
          ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
          ImGui::SetTooltip("%s", sp.link.c_str());
        }
        if (ImGui::IsItemClicked()) openLink(sp.link);
      }
      if (code) ImGui::PopFont();
      first = false;
      space = false;
    }
  }
  if (first) ImGui::NewLine();
}

void heading(const std::string& t, int level) {
  Engine& en = engine();
  ImGui::Spacing();
  ImGui::PushFont(en.bigFont);
  ImGui::SetWindowFontScale(level == 1 ? 0.62f : level == 2 ? 0.48f : 0.40f);
  ImGui::TextColored(level == 1 ? ImVec4(0.55f, 0.82f, 1, 1) : ImVec4(0.85f, 0.9f, 1, 1), "%s", t.c_str());
  ImGui::SetWindowFontScale(1);
  ImGui::PopFont();
  if (level <= 2) ImGui::Separator();
}

void drawMarkdown(const std::string& text) {
  float wrap = ImGui::GetContentRegionAvail().x - 8;
  std::vector<std::string> lines;
  size_t p = 0;
  while (p <= text.size()) {
    size_t e = text.find('\n', p);
    if (e == std::string::npos) e = text.size();
    std::string l = text.substr(p, e - p);
    if (!l.empty() && l.back() == '\r') l.pop_back();
    lines.push_back(l);
    p = e + 1;
  }
  std::string para;
  auto flushPara = [&] {
    if (para.empty()) return;
    drawSpans(parseInline(para));
    ImGui::Spacing();
    para.clear();
  };
  for (size_t i = 0; i < lines.size(); i++) {
    std::string l = lines[i];
    std::string t = l;
    t.erase(0, t.find_first_not_of(' '));
    if (t.rfind("```", 0) == 0) {   // a code block
      flushPara();
      std::string code;
      for (i++; i < lines.size() && lines[i].rfind("```", 0) != 0; i++) code += lines[i] + "\n";
      if (!code.empty()) code.pop_back();
      ImGui::PushFont(engine().monoFont);
      ImVec2 sz = ImGui::CalcTextSize(code.c_str());
      ImVec2 a = ImGui::GetCursorScreenPos();
      ImGui::GetWindowDrawList()->AddRectFilled(a, ImVec2(a.x + std::max(sz.x + 16, wrap), a.y + sz.y + 12), IM_COL32(28, 34, 46, 255), 5);
      ImGui::SetCursorScreenPos(ImVec2(a.x + 8, a.y + 6));
      ImGui::TextUnformatted(code.c_str());
      ImGui::SetCursorScreenPos(ImVec2(a.x, a.y + sz.y + 16));
      ImGui::PopFont();
      continue;
    }
    if (t.empty()) {
      flushPara();
      continue;
    }
    if (t.rfind("#", 0) == 0) {
      flushPara();
      int lv = (int)t.find_first_not_of('#');
      heading(t.substr(lv + 1), lv);
      continue;
    }
    if (t == "---" || t == "***") {
      flushPara();
      ImGui::Separator();
      continue;
    }
    if (t[0] == '|') {   // a table: header, separator, rows
      flushPara();
      std::vector<std::vector<std::string>> rows;
      for (; i < lines.size(); i++) {
        std::string r = lines[i];
        r.erase(0, r.find_first_not_of(' '));
        if (r.empty() || r[0] != '|') break;
        if (r.find("---") != std::string::npos && r.find_first_not_of("|-: ") == std::string::npos) continue;
        std::vector<std::string> cells;
        size_t q = 1;
        while (q < r.size()) {
          size_t e = r.find('|', q);
          if (e == std::string::npos) break;
          std::string c = r.substr(q, e - q);
          c.erase(0, c.find_first_not_of(' '));
          while (!c.empty() && c.back() == ' ') c.pop_back();
          cells.push_back(c);
          q = e + 1;
        }
        rows.push_back(cells);
      }
      i--;
      int cols = rows.empty() ? 0 : (int)rows[0].size();
      if (cols > 0 && ImGui::BeginTable(strf("t%zu", i).c_str(), cols, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_SizingStretchProp)) {
        for (size_t r = 0; r < rows.size(); r++) {
          ImGui::TableNextRow();
          for (int c = 0; c < cols && c < (int)rows[r].size(); c++) {
            ImGui::TableNextColumn();
            if (r == 0) ImGui::TextColored(ImVec4(0.85f, 0.9f, 1, 1), "%s", rows[r][c].c_str());
            else drawSpans(parseInline(rows[r][c]));
          }
        }
        ImGui::EndTable();
      }
      ImGui::Spacing();
      continue;
    }
    bool bullet = t.rfind("- ", 0) == 0 || t.rfind("* ", 0) == 0;
    size_t dot = t.find(". ");
    bool numbered = dot != std::string::npos && dot > 0 && dot < 4 && std::all_of(t.begin(), t.begin() + (long)dot, ::isdigit);
    if (bullet || numbered) {
      flushPara();
      int indent = (int)(l.size() - t.size()) / 2;
      std::string body = bullet ? t.substr(2) : t.substr(dot + 2);
      while (i + 1 < lines.size()) {   // continuation lines (indented, not a new item)
        std::string n = lines[i + 1], nt = n;
        nt.erase(0, nt.find_first_not_of(' '));
        if (nt.empty() || n.size() == nt.size() || nt.rfind("- ", 0) == 0 || nt.rfind("* ", 0) == 0 || std::isdigit((unsigned char)nt[0])) break;
        body += " " + nt;
        i++;
      }
      ImGui::Indent(14.0f + indent * 16.0f);
      if (bullet) ImGui::Bullet();
      else ImGui::Text("%s.", t.substr(0, dot).c_str());
      ImGui::SameLine();
      drawSpans(parseInline(body));
      ImGui::Unindent(14.0f + indent * 16.0f);
      continue;
    }
    if (t.rfind("> ", 0) == 0) {   // a tip
      flushPara();
      std::string body = t.substr(2);
      while (i + 1 < lines.size() && lines[i + 1].rfind("> ", 0) == 0) body += " " + lines[++i].substr(2);
      ImVec2 a = ImGui::GetCursorScreenPos();
      ImGui::Indent(14);
      ImGui::BeginGroup();
      drawSpans(parseInline(body));
      ImGui::EndGroup();
      ImGui::Unindent(14);
      ImVec2 b = ImGui::GetItemRectMax();
      ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(a.x + 2, a.y), ImVec2(a.x + 6, b.y), IM_COL32(255, 200, 90, 220), 2);
      ImGui::Spacing();
      continue;
    }
    para += (para.empty() ? "" : " ") + t;
  }
  flushPara();
}

// ---- the reference ----------------------------------------------------------------------------------------------------
const char* typeName(const Field& f, const std::string& hint) {
  if (hint.rfind("asset:", 0) == 0) return "file";
  if (hint == "entity" || hint == "entityname") return "entity";
  static const char* n[] = {"bool", "int", "float", "double", "u64", "vec3", "color", "dvec3", "text", "choice", "angle"};
  return n[(int)f.type];
}
bool containsCI(const std::string& text, const std::string& q) {   // the reference's search: every word, any case
  if (q.empty()) return true;
  auto low = [](std::string x) {
    std::transform(x.begin(), x.end(), x.begin(), ::tolower);
    return x;
  };
  std::string t = low(text), w;
  for (auto& word : splitWords(low(q)))
    if (t.find(word) == std::string::npos) return false;
  return true;
}
std::string fmtValue(const json& v) {   // 1.2 rather than 1.2000000476837158
  if (v.is_number_float()) return strf("%.4g", v.get<double>());
  if (v.is_array()) {
    std::string s = "[";
    for (size_t i = 0; i < v.size(); i++) s += (i ? ", " : "") + fmtValue(v[i]);
    return s + "]";
  }
  return v.dump();
}
std::string luaApiText() {   // the API reference at the top of engine/script.h
  static std::string cache;
  if (!cache.empty()) return cache;
  std::string src;
  if (!readFile(paths::root() + "/engine/script.h", src)) return "(engine/script.h is not here: a released build)";
  size_t p = 0;
  while (p < src.size()) {
    size_t e = src.find('\n', p);
    std::string l = src.substr(p, e == std::string::npos ? std::string::npos : e - p);
    if (l.rfind("//", 0) != 0) break;
    cache += (l.size() > 3 ? l.substr(3) : "") + "\n";
    p = e == std::string::npos ? src.size() : e + 1;
  }
  return cache;
}
}  // namespace

json helpReference(const std::string& q) {
  auto hit = [&](const std::string& s) { return containsCI(s, q); };
  json comps = json::array();
  for (auto& t : componentTypes()) {
    json fields = json::array();
    const json& defs = fieldDefaults(t.name);
    bool any = hit(t.name) || hit(t.help);
    for (auto& f : t.fields) {
      std::string hint = fieldHint(t.name.c_str(), f);
      json fj{{"name", f.name}, {"type", typeName(f, hint)}, {"tip", f.tip}, {"group", f.group}};
      if (f.max > f.min) fj["range"] = {f.min, f.max};
      if (!f.enumNames.empty()) fj["choices"] = f.enumNames;
      if (!hint.empty()) fj["hint"] = hint;
      if (defs.contains(f.name)) fj["default"] = defs[f.name];
      if (any || hit(f.name) || hit(f.tip)) fields.push_back(fj);
    }
    if (any || !fields.empty()) comps.push_back({{"name", t.name}, {"category", t.category}, {"help", t.help}, {"fields", fields}});
  }
  json behs = json::array();
  for (auto& b : behaviours()) {
    json props = json::array();
    for (auto& p : b.props) props.push_back({{"name", p.name}, {"type", p.type}, {"default", p.def}, {"tip", p.tip}, {"min", p.min}, {"max", p.max}});
    if (hit(b.name) || hit(b.help)) behs.push_back({{"name", b.name}, {"help", b.help}, {"props", props}});
  }
  json cmds = json::array();
  for (auto& c : commands())
    if (hit(c.name) || hit(c.help)) cmds.push_back({{"name", c.name}, {"help", c.help}});
  json acts = json::array();
  for (auto& [name, list] : actions().bindings().items())
    if (hit(name)) acts.push_back({{"name", name}, {"bindings", list}});
  return json{{"components", comps}, {"behaviours", behs}, {"commands", cmds}, {"actions", acts}};
}

static void panelReference() {
  ImGui::SetNextItemWidth(-1);
  if (g_focus) {
    ImGui::SetKeyboardFocusHere();
    g_focus = false;
  }
  ImGui::InputTextWithHint("##refq", "search components, fields, behaviours, commands, Luau API...", &g_refQuery);
  ImGui::BeginChild("ref");
  std::string q = g_refQuery;
  auto hit = [&](const std::string& s) { return containsCI(s, q); };
  bool open = !q.empty();
  if (open) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
  if (ImGui::CollapsingHeader("Components (what entities are made of)")) {
    for (auto& t : componentTypes()) {
      bool tm = hit(t.name) || hit(t.help);
      bool fm = std::any_of(t.fields.begin(), t.fields.end(), [&](const Field& f) { return hit(f.name) || hit(f.tip); });
      if (!tm && !fm) continue;
      if (open) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
      if (!ImGui::TreeNode(t.name.c_str(), "%s   (%s)", t.name.c_str(), t.category.c_str())) continue;
      ImGui::TextWrapped("%s", t.help.c_str());
      const json& defs = fieldDefaults(t.name);
      if (ImGui::BeginTable("f", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        for (auto& f : t.fields) {
          if (!tm && !hit(f.name) && !hit(f.tip)) continue;
          std::string hint = fieldHint(t.name.c_str(), f);
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::TextColored(ImVec4(0.6f, 0.85f, 1, 1), "%s", f.name.c_str());
          ImGui::TableNextColumn();
          ImGui::TextDisabled("%s", typeName(f, hint));
          ImGui::TableNextColumn();
          std::string extra = defs.contains(f.name) ? "default " + fmtValue(defs[f.name]) : "";
          if (f.max > f.min) extra += strf("  range %g..%g", f.min, f.max);
          ImGui::TextDisabled("%s", extra.substr(0, 60).c_str());
          ImGui::TableNextColumn();
          std::string tip = f.tip;
          if (!f.enumNames.empty()) {
            tip += tip.empty() ? "" : "  ";
            for (size_t i = 0; i < f.enumNames.size(); i++) tip += (i ? " | " : "") + f.enumNames[i];
          }
          ImGui::TextWrapped("%s", tip.c_str());
        }
        ImGui::EndTable();
      }
      ImGui::TreePop();
    }
  }
  if (open) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
  if (ImGui::CollapsingHeader("Behaviours (what entities do: Script component)")) {
    for (auto& b : behaviours()) {
      if (!hit(b.name) && !hit(b.help)) continue;
      if (open) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
      if (!ImGui::TreeNode(b.name.c_str())) continue;
      ImGui::TextWrapped("%s", b.help.c_str());
      for (auto& p : b.props) ImGui::BulletText("%s = %s   %s", p.name.c_str(), fmtValue(p.def).c_str(), p.tip.c_str());
      ImGui::TreePop();
    }
    ImGui::TextDisabled("Luau scripts are behaviours too: \"lua:scripts/name.lua\" (see Scripting in Luau).");
  }
  if (open) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
  if (ImGui::CollapsingHeader("Commands (console, command palette, live API for AI agents)")) {
    if (ImGui::BeginTable("cmds", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
      for (auto& c : commands()) {
        if (!hit(c.name) && !hit(c.help)) continue;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::PushFont(engine().monoFont);
        if (ImGui::Selectable(c.name.c_str())) openPalette("> " + c.name + " ");
        ImGui::PopFont();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("click: run it from the command palette");
        ImGui::TableNextColumn();
        ImGui::TextWrapped("%s", c.help.c_str());
      }
      ImGui::EndTable();
    }
  }
  if (open) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
  if (ImGui::CollapsingHeader("Input actions (data/input.json, Input panel)")) {
    for (auto& [name, list] : actions().bindings().items()) {
      if (!hit(name)) continue;
      std::string b;
      for (auto& x : list) b += (b.empty() ? "" : ", ") + x.get<std::string>();
      ImGui::BulletText("%s:  %s", name.c_str(), b.c_str());
    }
  }
  std::string lua = luaApiText();
  if (hit(lua)) {
    if (open) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
    if (ImGui::CollapsingHeader("Luau scripting API")) {
      ImGui::PushFont(engine().monoFont);
      if (q.empty()) ImGui::TextUnformatted(lua.c_str());
      else {   // the lines that mention it
        size_t p = 0;
        while (p < lua.size()) {
          size_t e = lua.find('\n', p);
          std::string l = lua.substr(p, e == std::string::npos ? std::string::npos : e - p);
          if (containsCI(l, q)) ImGui::TextUnformatted(l.c_str());
          p = e == std::string::npos ? lua.size() : e + 1;
        }
      }
      ImGui::PopFont();
    }
  }
  ImGui::EndChild();
}

static void panelManual() {
  loadPages();
  if (g_textFor != g_page) {
    g_textFor = g_page;
    g_text.clear();
    if (const Page* p = findPage(g_page)) readFile(p->path, g_text);
    else g_text = "# Not found\n\nNo manual page `" + g_page + "`.";
  }
  ImGui::BeginChild("pages", ImVec2(190, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
  for (auto& p : g_pages)
    if (ImGui::Selectable(p.title.c_str(), p.key == g_page)) g_page = p.key;
  ImGui::EndChild();
  ImGui::SameLine();
  ImGui::BeginChild("page", ImVec2(0, 0), ImGuiChildFlags_None);
  drawMarkdown(g_text);
  ImGui::EndChild();
}

void panelHelp() {
  if (!E.showHelp) return;
  dockFirstTime("Help", "Console");
  if (ImGui::Begin("Help", &E.showHelp)) {
    noteHelpOpened();
    if (ImGui::BeginTabBar("helptabs")) {
      if (ImGui::BeginTabItem("Manual", nullptr, g_tab == 0 ? ImGuiTabItemFlags_SetSelected : 0)) {
        if (g_tab == 0) g_tab = -1;
        panelManual();
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem("Reference", nullptr, g_tab == 1 ? ImGuiTabItemFlags_SetSelected : 0)) {
        if (g_tab == 1) g_tab = -1;
        panelReference();
        ImGui::EndTabItem();
      }
      ImGui::EndTabBar();
    }
  }
  ImGui::End();
}

void helpOpen(const std::string& what) {   // a manual page, or "ref:<search>" for the reference
  E.showHelp = true;
  if (what.rfind("ref:", 0) == 0 || what == "reference") {
    g_tab = 1;
    g_refQuery = what.size() > 4 && what != "reference" ? what.substr(4) : "";
    g_focus = true;
  } else {
    g_tab = 0;
    if (!what.empty()) g_page = what;
  }
  ImGui::SetWindowFocus("Help");
}

void helpMenu() {
  if (!ImGui::BeginMenu("Help")) return;
  if (ImGui::MenuItem("Getting Started", nullptr, E.showGettingStarted)) {
    E.showGettingStarted = true;
    ImGui::SetWindowFocus("Getting Started");
  }
  loadPages();
  if (ImGui::BeginMenu("Manual")) {
    for (auto& p : g_pages)
      if (ImGui::MenuItem(p.title.c_str())) helpOpen(p.key);
    ImGui::EndMenu();
  }
  if (ImGui::MenuItem("Reference (components, commands, scripting)")) helpOpen("reference");
  if (ImGui::MenuItem("Keyboard shortcuts")) helpOpen("editor-basics");
  ImGui::Separator();
  if (ImGui::MenuItem("Problems", nullptr, E.showProblems)) {
    E.showProblems = true;
    ImGui::SetWindowFocus("Problems");
  }
  if (ImGui::MenuItem("Undo history", nullptr, E.showHistory)) {
    E.showHistory = true;
    ImGui::SetWindowFocus("History");
  }
  if (ImGui::MenuItem("Open the crash reports folder")) SDL_OpenURL(("file://" + paths::userFile("crash")).c_str());
  ImGui::Separator();
  ImGui::TextDisabled("Kosmos %s", KOSMOS_VERSION);
  ImGui::EndMenu();
}

void registerHelpCommands() {
  registerCommand("help.open", "help.open [page | ref:<search> | reference]: show the Help panel (a manual page, or the reference searched)", [](auto& a) {
    helpOpen(a.size() > 1 ? a[1] : "");
    loadPages();
    json pages = json::array();
    for (auto& p : g_pages) pages.push_back(p.key);
    return json{{"page", g_page}, {"pages", pages}, {"_deferFrames", 2}};
  });
  registerCommand("help.reference", "help.reference [search]: the generated reference as JSON (components and fields with defaults, behaviours and "
                                    "settings, commands, input actions)",
                  [](auto& a) {
    std::string q;
    for (size_t i = 1; i < a.size(); i++) q += (i > 1 ? " " : "") + a[i];
    return helpReference(q);
  });
  registerCommand("help.manual", "help.manual [page]: a manual page's text (markdown); no page: the list", [](auto& a) {
    loadPages();
    if (a.size() < 2) {
      json r = json::array();
      for (auto& p : g_pages) r.push_back({{"page", p.key}, {"title", p.title}});
      return r;
    }
    const Page* p = findPage(a[1]);
    std::string t;
    if (!p || !readFile(p->path, t)) return json{{"error", "no page " + a[1]}};
    return json(t);
  });
  registerCommand("help.lua", "help.lua: the Luau scripting API (the reference at the top of engine/script.h)", [](auto&) { return json(luaApiText()); });
}

}  // namespace kosmos
