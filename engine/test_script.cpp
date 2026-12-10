// test_script.cpp: scripted playtests. `test.run <file>` drives the real engine the way a person does (keys, mouse, a
// virtual gamepad, editor clicks), runs commands, checks results and takes screenshots, so a bug can be reproduced and
// a fix proved headless. After DokuQuest's client/test_script.cpp (the owner's own): steps, waits in frames,
// "TEST PASS/FAIL" lines and a final "TEST DONE passes=N fails=M".
//   {"name": "box falls", "steps": [
//      {"do": "cmd", "cmd": "play"},
//      {"wait": 120, "do": "expect", "cmd": "ent.get Box", "path": "pos.1", "op": "<", "value": 3, "label": "the box fell"},
//      {"do": "key", "key": "W", "hold": 60}, {"do": "shot", "path": "after.png", "window": true}]}
// Every step waits "wait" frames after the one before (default 1) and "secs" seconds too if given. Steps:
//   cmd {cmd}                          any console command (its error fails the test only with "must": true)
//   key {key, hold}                    a key held for frames (SDL names: W, Space, Left Shift); input.key
//   mouse {button, hold}               left/right held; look {dx, dy, frames} moves the mouse
//   pad {button, hold, id}             a virtual gamepad button (A B X Y LB RB Start Up...); it attaches on first use
//   padaxis {axis, value, hold, id}    a stick or trigger (LX LY RX RY LT RT, -1..1)
//   click {x, y, button}               an editor click (window pixels); keys {combo} (ctrl+d); type {text}
//   expect {cmd, path, op, value, tol, label}   run cmd, take the dotted path from its JSON answer, compare:
//                                      op == != > < >= <= near (tol) contains exists truthy (default ==)
//   expect {exists: entity} / {missing: entity} / {log: text} / {focus: window} / {problems: 0}
//   until {same as expect, max: seconds}   wait until it holds (fails after max)
//   shot {path, window}                a screenshot; report {cmd}: its answer into the log
// Commands: test.run <file> [wait], test.status, test.stop. With "wait" the live API answers when the test is done.
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>

#include "app.h"

namespace kosmos {

namespace {
struct Run {
  bool on = false;
  std::string file, name;
  json steps;
  size_t next = 0;
  u64 due = 0;
  double dueT = 0, untilEnd = -1;
  int passes = 0, fails = 0;
  json results = json::array();
  bool padAdded = false;
  u64 logMark = 0;
};
Run R;

json at(const json& j, const std::string& path) {   // "pos.1", "components.RigidBody.size.0", "entities.0.name"
  const json* cur = &j;
  size_t p = 0;
  while (p < path.size()) {
    size_t e = path.find('.', p);
    std::string k = path.substr(p, e == std::string::npos ? std::string::npos : e - p);
    p = e == std::string::npos ? path.size() : e + 1;
    if (cur->is_array() && !k.empty() && std::all_of(k.begin(), k.end(), ::isdigit)) {
      size_t i = std::stoul(k);
      if (i >= cur->size()) return json();
      cur = &(*cur)[i];
    } else if (cur->is_object() && cur->contains(k)) cur = &(*cur)[k];
    else return json();
  }
  return *cur;
}
bool compare(const json& got, const std::string& op, const json& want, double tol) {
  if (op == "exists") return !got.is_null();
  if (op == "truthy") return !got.is_null() && got != false && got != 0 && got != "" && !(got.is_array() && got.empty());
  if (op == "contains") {
    std::string g = got.is_string() ? got.get<std::string>() : got.dump(), w = want.is_string() ? want.get<std::string>() : want.dump();
    return g.find(w) != std::string::npos;
  }
  if (got.is_number() && want.is_number()) {
    double g = got.get<double>(), w = want.get<double>();
    if (op == ">") return g > w;
    if (op == "<") return g < w;
    if (op == ">=") return g >= w;
    if (op == "<=") return g <= w;
    if (op == "!=") return std::abs(g - w) > tol;
    return std::abs(g - w) <= std::max(tol, 1e-9);   // == and near
  }
  if (got.is_array() && want.is_array() && got.size() == want.size() && (op == "near" || op == "==")) {
    for (size_t i = 0; i < got.size(); i++)
      if (!compare(got[i], "near", want[i], tol)) return false;
    return true;
  }
  return op == "!=" ? got != want : got == want;
}

// does an expect/until step hold now? (what was found goes into `got`)
bool holds(const json& st, json& got) {
  Scene& sc = engine().scene;
  if (st.contains("exists")) {
    std::string n = st["exists"];
    got = sc.find(n) ? json(n) : json();
    return sc.find(n) != nullptr;
  }
  if (st.contains("missing")) {
    got = sc.find(st["missing"]) ? json("present") : json("missing");
    return !sc.find(st["missing"]);
  }
  if (st.contains("log")) {
    std::string w = st["log"];
    for (auto& l : logSince(R.logMark, 4000))
      if (l.text.find(w) != std::string::npos) {
        got = l.text;
        return true;
      }
    got = "(not in the log)";
    return false;
  }
  if (st.contains("focus")) {
    ImGuiContext* g = ImGui::GetCurrentContext();
    got = g && g->NavWindow ? g->NavWindow->Name : "";
    return got.get<std::string>().rfind(st["focus"].get<std::string>(), 0) == 0;
  }
  if (st.contains("problems")) {
    got = runCommand("problems errors").value("errors", -1);
    return got == st["problems"];
  }
  json r = runCommand(st.value("cmd", std::string("editor.state")));
  got = st.contains("path") ? at(r, st["path"]) : r;
  return compare(got, st.value("op", std::string(st.contains("value") ? "==" : "truthy")), st.value("value", json()), st.value("tol", 0.0));
}

void record(const json& st, bool ok, const json& got) {
  std::string label = st.value("label", st.value("cmd", st.value("exists", st.value("log", std::string("expect")))));
  (ok ? R.passes : R.fails)++;
  std::string g = got.dump();
  if (g.size() > 200) g = g.substr(0, 200) + "...";
  if (ok) KLOG("TEST PASS %s", label.c_str());
  else logMsg(LogLevel::Error, "TEST FAIL %s: got %s", label.c_str(), g.c_str());
  R.results.push_back({{"label", label}, {"pass", ok}, {"got", got}});
}

std::string q(const std::string& s) { return s.find(' ') != std::string::npos ? "\"" + s + "\"" : s; }

// one step's action (expect/until are checked by the frame loop)
void act(const json& st) {
  std::string op = st.value("do", "wait");
  int hold = st.value("hold", 2);
  auto run = [&](const std::string& line) {
    json r = runCommand(line);
    if (st.value("must", false) && r.is_object() && r.contains("error")) record(json{{"label", line}}, false, r);
  };
  if (op == "cmd") run(st.value("cmd", ""));
  else if (op == "key") run("input.key " + q(st.value("key", "Space")) + " " + std::to_string(hold));
  else if (op == "mouse") run("input.mouse " + st.value("button", std::string("left")) + " " + std::to_string(hold));
  else if (op == "look") run(strf("input.look %g %g %d", st.value("dx", 0.0), st.value("dy", 0.0), st.value("frames", 1)));
  else if (op == "pad" || op == "padaxis") {
    if (!R.padAdded) {
      runCommand("input.vpad add");
      R.padAdded = true;
    }
    int id = st.value("id", 0);
    if (op == "pad") run(strf("input.vpad %d %s %d", id, st.value("button", std::string("A")).c_str(), hold));
    else run(strf("input.vpad %d axis %s %g %d", id, st.value("axis", std::string("RT")).c_str(), st.value("value", 1.0), hold));
  } else if (op == "click") run(strf("window.click %d %d %s", st.value("x", 0), st.value("y", 0), st.value("button", std::string("left")).c_str()));
  else if (op == "keys") run("window.key " + st.value("combo", std::string("escape")));
  else if (op == "type") run("window.type " + st.value("text", std::string()));
  else if (op == "shot") run("screenshot " + q(st.value("path", paths::userFile("screenshots/test.png"))) + (st.value("window", false) ? " window" : ""));
  else if (op == "report") KLOG("TEST REPORT %s", runCommand(st.value("cmd", std::string("editor.state"))).dump().substr(0, 2000).c_str());
  else if (op == "expect") {
    json got;
    record(st, holds(st, got), got);
  }
}

void finish(const char* why) {
  R.on = false;
  KLOG("TEST DONE passes=%d fails=%d%s%s", R.passes, R.fails, *why ? " " : "", why);
  if (R.padAdded) runCommand("input.vpad remove 0");
}

void frame(double) {
  if (!R.on) return;
  Engine& en = engine();
  if (R.untilEnd >= 0) {   // an "until" step waits for its condition
    const json& st = R.steps[R.next - 1];
    json got;
    bool ok = holds(st, got);
    if (!ok && nowSeconds() < R.untilEnd) return;
    record(st, ok, got);
    R.untilEnd = -1;
  }
  if (en.frame < R.due || nowSeconds() < R.dueT) return;
  if (R.next >= R.steps.size()) return finish("");
  const json& st = R.steps[R.next++];
  if (st.value("do", "") == "until") R.untilEnd = nowSeconds() + st.value("max", 10.0);
  else act(st);
  if (R.next < R.steps.size()) {
    R.due = en.frame + std::max(0, R.steps[R.next].value("wait", 1));
    R.dueT = nowSeconds() + std::max(0.0, R.steps[R.next].value("secs", 0.0));
  } else R.due = en.frame + 2;
}

json status() {
  return json{{"running", R.on}, {"name", R.name}, {"file", R.file}, {"step", R.next}, {"steps", R.steps.size()}, {"passes", R.passes}, {"fails", R.fails},
              {"results", R.results}};
}
}  // namespace

void registerTestScript() {
  engine().addUpdateHook(frame);
  registerCommand("test.run", "test.run <file.json> [wait]: a scripted playtest (keys, mouse, pad, clicks, commands, expect, until, shot); "
                              "TEST PASS/FAIL lines in the log; wait: answer when it is done",
                  [](auto& a) {
    if (a.size() < 2) return json{{"error", "test.run <file.json> [wait]"}};
    json t;
    std::string f = a[1];
    for (std::string c : {f, paths::projectFile(f), paths::projectFile("tests/" + f), paths::root() + "/" + f})
      if (fileExists(c)) {
        f = c;
        break;
      }
    if (!loadJson(f, t)) return json{{"error", "cannot read " + a[1]}};
    if (t.is_array()) t = json{{"steps", t}};
    R = Run{};
    R.on = true;
    R.file = f;
    R.name = t.value("name", f.substr(f.find_last_of('/') + 1));
    R.steps = t.value("steps", json::array());
    R.logMark = logLastId();
    R.due = engine().frame + (R.steps.empty() ? 1 : std::max(0, R.steps[0].value("wait", 1)));
    KLOG("TEST START %s (%d steps)", R.name.c_str(), (int)R.steps.size());
    if (a.size() > 2 && a[2] == "wait") return json{{"started", R.name}, {"_poll", "test.status wait"}};
    return json{{"started", R.name}, {"steps", R.steps.size()}};
  });
  registerCommand("test.status", "test.status: the running (or last) playtest: step, passes, fails, results", [](auto& a) {
    json s = status();
    if (a.size() > 1 && a[1] == "wait" && R.on) s["_poll"] = "test.status wait";
    return s;
  });
  registerCommand("test.stop", "test.stop: stop the running playtest", [](auto&) {
    if (R.on) finish("(stopped)");
    return status();
  });
}

}  // namespace kosmos
