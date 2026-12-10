// store_ui.cpp (parity2): what players and developers see of the store (store.h):
//  - the toast when an achievement unlocks (or shows progress): data/ui/shell/achievement.rml, player 1's screen,
//    one at a time, queued while nothing is playing (project.json "store": {"toast": false} turns it off, e.g. when a
//    platform shows its own);
//  - the shell's Achievements page (data/ui/shell/achievements.rml, controller "achievements", `shell.open achievements`);
//    the title and pause menus show its button when the project defines achievements (model var store.hasAchievements);
//  - the editor's "Achievements" panel: unlock/lock by hand, stats, cloud, presence.
#include <imgui.h>

#include <ctime>
#include <deque>

#include "app.h"
#include "store.h"
#include "ui.h"
#include "ui_internal.h"

namespace kosmos::store {
namespace {

const char* kToastDoc = "ui/shell/achievement.rml";
const char* kPageDoc = "ui/shell/achievements.rml";

struct Toast { std::string name, desc, icon, line; double pct; bool done; };
struct UiState {
  std::deque<Toast> queue;
  double showUntil = 0;
  bool showing = false;
  bool hasAch = false;
  bool pushed = false;
};
UiState& U() {
  static UiState u;
  return u;
}

bool toastsOn() { return engine().project.value("store", json::object()).value("toast", true); }

std::string when(i64 t) {
  if (!t) return "";
  char b[64];
  time_t tt = (time_t)t;
  std::tm tm{};
#if defined(_WIN32)
  localtime_s(&tm, &tt);
#else
  localtime_r(&tt, &tm);
#endif
  strftime(b, sizeof b, "%Y-%m-%d %H:%M", &tm);
  return b;
}

json pageModel() {
  json list = json::array();
  int done = 0, n = 0;
  for (auto& a : achievements()) {
    n++;
    done += a.unlocked;
    bool secret = a.hidden && !a.unlocked;
    double pct = a.goal > 0 ? std::min(1.0, a.progress / a.goal) : (a.unlocked ? 1.0 : 0.0);
    list.push_back({{"id", a.id},
                    {"name", secret ? ui::tr("store.hidden_name") : a.name},
                    {"desc", secret ? ui::tr("store.hidden_desc") : a.description},
                    {"icon", secret ? "" : a.icon},
                    {"unlocked", a.unlocked},
                    {"when", when(a.unlockedAt)},
                    {"hasGoal", a.goal > 0 && !a.unlocked && !secret},
                    {"pct", strf("%d%%", (int)std::lround(pct * 100))},
                    {"count", strf("%g / %g", std::floor(a.progress), a.goal)}});
  }
  return {{"list", list}, {"done", done}, {"total", n}, {"empty", n == 0},
          {"summary", ui::tr("store.summary", json{{"done", done}, {"total", n}, {"pct", n ? done * 100 / n : 0}})}};
}

void toastFrame() {
  UiState& u = U();
  Engine& en = engine();
  if (en.server || !en.playing()) return;
  double now = nowSeconds();
  if (u.showing && now > u.showUntil) {
    ui::close(kToastDoc, 0);
    u.showing = false;
    u.showUntil = now + 0.35;   // a gap between two toasts
  }
  if (!u.showing && !u.queue.empty() && now > u.showUntil) {
    Toast t = u.queue.front();
    u.queue.pop_front();
    ui::setVar("achtoast", {{"name", t.name}, {"desc", t.desc}, {"icon", t.icon}, {"line", t.line}, {"done", t.done},
                            {"pct", strf("%d%%", (int)std::lround(t.pct * 100))}}, 0);
    if (ui::open(kToastDoc, 0)) {
      u.showing = true;
      u.showUntil = now + (t.done ? 4.5 : 2.5);
    }
  }
}

void panel() {
  ImGui::Text("Backend: %s   Account: %s", backendName().c_str(), userName().c_str());
  ImGui::TextDisabled("Definitions: data/achievements.json (hot-reloads). Saved in the user folder: store/<project>/local.json");
  auto list = achievements();
  if (list.empty()) ImGui::TextWrapped("This project has no achievements yet. Add data/achievements.json (see Help > Manual > Achievements, leaderboards and stores).");
  if (!list.empty() && ImGui::BeginTable("ach", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Unlocked", ImGuiTableColumnFlags_WidthFixed, 70);
    ImGui::TableSetupColumn("Id");
    ImGui::TableSetupColumn("Name");
    ImGui::TableSetupColumn("Progress");
    ImGui::TableHeadersRow();
    for (auto& a : list) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      bool on = a.unlocked;
      ImGui::PushID(a.id.c_str());
      if (ImGui::Checkbox("##u", &on)) on ? (void)unlock(a.id) : (void)lock(a.id);
      ImGui::PopID();
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(a.id.c_str());
      ImGui::TableNextColumn();
      ImGui::Text("%s%s", a.name.c_str(), a.hidden ? " (hidden)" : "");
      if (!a.description.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", a.description.c_str());
      ImGui::TableNextColumn();
      if (a.goal > 0) ImGui::Text("%g / %g (%s)", a.progress, a.goal, a.stat.c_str());
    }
    ImGui::EndTable();
  }
  auto st = stats();
  if (!st.empty() && ImGui::CollapsingHeader("Stats", ImGuiTreeNodeFlags_DefaultOpen))
    for (auto& s : st) {
      double v = s.value;
      ImGui::SetNextItemWidth(160);
      if (ImGui::InputDouble(s.name.c_str(), &v, 1, 10, s.isFloat ? "%.3f" : "%.0f", ImGuiInputTextFlags_EnterReturnsTrue)) setStat(s.name, v);
    }
  if (ImGui::CollapsingHeader("Cloud saves and presence")) {
    bool c = cloudEnabled();
    if (ImGui::Checkbox("Sync save slots to the cloud", &c)) setCloud(c);
    ImGui::SameLine();
    if (ImGui::Button("Sync now")) {
      json r = cloudSync();
      ui::notify(r.contains("error") ? r["error"].get<std::string>() : strf("Cloud: %d up, %d down", r.value("up", 0), r.value("down", 0)), 3, 0);
    }
    for (auto& [k, v] : presence()) ImGui::BulletText("%s = %s", k.c_str(), v.c_str());
  }
  if (ImGui::Button("Reset all (testing)")) resetAll();
  ImGui::SameLine();
  if (ImGui::Button("Show page") && engine().playing()) ui::openShell("achievements", 0);
}

}  // namespace

void uiUnlocked(const Achievement& a) {
  if (!toastsOn() || engine().server) return;
  U().queue.push_back({a.name, a.description, a.icon, ui::tr("store.unlocked"), 1.0, true});
}
void uiProgress(const Achievement& a, double cur, double max) {
  if (!toastsOn() || engine().server || max <= 0) return;
  // only at quarters, or a single step from the goal: a counter that ticks every kill does not flood the screen
  int q0 = (int)std::floor(std::max(0.0, cur - 1) / max * 4), q1 = (int)std::floor(cur / max * 4);
  if (q1 == q0 && cur < max - 0.5) return;
  if (U().queue.size() > 3) return;
  U().queue.push_back({a.name, a.description, a.icon, ui::tr("store.progress", json{{"cur", (int)cur}, {"max", (int)max}}), cur / max, false});
}
void uiChanged() {
  bool has = !achievements().empty();
  if (has != U().hasAch || !U().pushed) ui::setVar("store", {{"hasAchievements", has}}, -1);   // the title/pause button
  U().hasAch = has;
  U().pushed = true;
  if (engine().server) return;
  for (int p = 0; p < 4; p++)
    if (ui::isOpen(kPageDoc, p)) ui::setVar("ach", pageModel(), p);
}

void registerStoreUi() {
  Engine& en = engine();
  if (en.server) return;
  uii::registerController("achievements", {nullptr, [](uii::Doc* d) { ui::setVar("ach", pageModel(), std::max(0, uii::docPlayer(d))); }, nullptr});
  editorAddPanel("Achievements", panel, "Game");
  en.addUpdateHook([](double) {
    static bool wasPlaying = false;
    bool p = engine().playing();
    if (p && !wasPlaying) U().showing = false;
    wasPlaying = p;
    toastFrame();
  });
}

}  // namespace kosmos::store
