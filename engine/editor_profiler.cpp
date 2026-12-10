// editor_profiler.cpp: the Profiler panel (KPROFILE scopes, core.h) and the profile.* commands.
//  - History: one stacked bar per frame (the main thread's top-level scopes), the GPU total as a line, 16.7 / 33.3 ms
//    marks. Hover a bar for its breakdown; click it to freeze the history on that frame.
//  - Breakdown: every scope of the main thread as a tree (this frame or the frozen one, the average and worst of the
//    last 120 frames, calls), the worker threads' job totals, and the GPU stages (timer queries).
//  - Capture: profile.start / profile.stop / profile.dump write every scope as Chrome trace events (open the file in
//    ui.perfetto.dev or chrome://tracing) with a per-scope summary; profile.summary answers averages as JSON.
#include <imgui.h>

#include <algorithm>
#include <map>

#include "editor_internal.h"

namespace kosmos {

static ImU32 scopeColor(int id) {
  u64 h = hash64((u64)id * 2654435761ULL + 17);
  float hue = (h % 1000) / 1000.0f;
  ImVec4 c;
  ImGui::ColorConvertHSVtoRGB(hue, 0.55f, 0.9f, c.x, c.y, c.z);
  return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, 1));
}
static double gpuTotal(const profiler::Frame& f) {
  double s = 0;
  for (auto& g : f.gpu) s += g.second;
  return s;
}

void panelProfiler() {
  if (!E.showProfiler) return;
  if (ImGui::Begin("Profiler", &E.showProfiler)) {
    static bool frozen = false;
    static std::vector<profiler::Frame> snap;
    static int sel = -1;   // index into the shown frames (-1: the latest)
    const std::vector<profiler::Frame>& live = profiler::history();
    const std::vector<profiler::Frame>& H = frozen ? snap : live;
    static json sum;
    static int sumAge = 1000;
    if (++sumAge > 15 || frozen) {   // averages over the last 120 frames, refreshed a few times a second
      sum = profiler::summary(120);
      sumAge = 0;
    }
    double avg = sum.value("frameMs", 0.0);
    ImGui::Text("%.2f ms  (%.0f fps)  worst %.2f ms", avg, sum.value("fps", 0.0), sum.value("frameMaxMs", 0.0));
    ImGui::SameLine();
    if (ImGui::SmallButton(frozen ? "Resume" : "Freeze")) {
      frozen = !frozen;
      if (frozen) snap = live;
      sel = -1;
    }
    ImGui::SameLine();
    if (!profiler::capturing()) {
      if (ImGui::SmallButton("Start capture")) profiler::captureStart();
    } else if (ImGui::SmallButton("Stop + save capture")) {
      json r = runCommand("profile.dump");
      if (r.contains("path")) toast("Profile saved: " + r["path"].get<std::string>(), 1);
    }
    if (profiler::capturing()) {
      ImGui::SameLine();
      ImGui::TextColored(ImVec4(1, 0.4f, 0.35f, 1), "recording");
    }

    // ---- history graph ----
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    float W = std::max(100.0f, ImGui::GetContentRegionAvail().x), Hgt = 110;
    ImGui::InvisibleButton("##graph", ImVec2(W, Hgt));
    bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, ImVec2(p0.x + W, p0.y + Hgt), IM_COL32(18, 21, 28, 255));
    const float barW = 3;
    int n = std::min((int)H.size(), (int)(W / barW));
    int first = (int)H.size() - n;
    double maxMs = 33.4;
    for (int i = first; i < (int)H.size(); i++) maxMs = std::max(maxMs, std::min(H[i].ms, 250.0));
    auto yOf = [&](double ms) { return p0.y + Hgt - (float)(ms / maxMs) * (Hgt - 4); };
    for (double mark : {16.67, 33.33}) {
      float y = yOf(mark);
      dl->AddLine(ImVec2(p0.x, y), ImVec2(p0.x + W, y), IM_COL32(255, 255, 255, 40));
      dl->AddText(ImVec2(p0.x + 3, y - 14), IM_COL32(255, 255, 255, 90), mark < 20 ? "60 fps" : "30 fps");
    }
    int hoverIdx = -1;
    ImVec2 mouse = ImGui::GetMousePos();
    ImVec2 prevGpu(-1, -1);
    for (int k = 0; k < n; k++) {
      const profiler::Frame& f = H[first + k];
      float x = p0.x + k * barW;
      double acc = 0, top = 0;
      for (auto& e : f.entries)
        if (e.parent < 0) {
          float y0 = yOf(acc), y1 = yOf(acc + e.ms);
          dl->AddRectFilled(ImVec2(x, y1), ImVec2(x + barW - 1, y0), scopeColor(e.id));
          acc += e.ms;
          top += e.ms;
        }
      if (f.ms > top) dl->AddRectFilled(ImVec2(x, yOf(f.ms)), ImVec2(x + barW - 1, yOf(top)), IM_COL32(110, 110, 120, 160));   // untimed
      ImVec2 g(x + barW * 0.5f, yOf(gpuTotal(f)));
      if (prevGpu.x >= 0) dl->AddLine(prevGpu, g, IM_COL32(255, 120, 200, 200), 1.5f);
      prevGpu = g;
      if (hovered && mouse.x >= x && mouse.x < x + barW) hoverIdx = first + k;
      if (first + k == sel) dl->AddRect(ImVec2(x - 1, p0.y), ImVec2(x + barW, p0.y + Hgt), IM_COL32(255, 220, 120, 255));
    }
    dl->AddText(ImVec2(p0.x + W - 150, p0.y + 3), IM_COL32(255, 120, 200, 220), "GPU (line)");
    if (hoverIdx >= 0) {
      const profiler::Frame& f = H[hoverIdx];
      ImGui::BeginTooltip();
      ImGui::Text("frame %llu: %.2f ms (GPU %.2f ms)", (unsigned long long)f.index, f.ms, gpuTotal(f));
      for (auto& e : f.entries)
        if (e.depth <= 1 && e.ms > 0.01) ImGui::Text("%*s%s  %.2f ms", e.depth * 2, "", profiler::name(e.id).c_str(), e.ms);
      ImGui::TextDisabled("click: freeze on this frame");
      ImGui::EndTooltip();
      if (ImGui::IsMouseClicked(0)) {
        if (!frozen) {
          snap = live;
          frozen = true;
        }
        sel = hoverIdx;
      }
    }
    // legend
    if (!H.empty()) {
      for (auto& e : H.back().entries)
        if (e.parent < 0) {
          ImVec2 c = ImGui::GetCursorScreenPos();
          dl->AddRectFilled(ImVec2(c.x, c.y + 4), ImVec2(c.x + 9, c.y + 13), scopeColor(e.id));
          ImGui::Dummy(ImVec2(11, 10));
          ImGui::SameLine();
          ImGui::TextDisabled("%s", profiler::name(e.id).c_str());
          ImGui::SameLine();
        }
      ImGui::NewLine();
    }

    // ---- breakdown ----
    const profiler::Frame* cur = H.empty() ? nullptr : &H[sel >= 0 && sel < (int)H.size() ? sel : H.size() - 1];
    std::map<std::string, std::pair<double, int>> curByPath;   // this frame: ms, calls per path
    if (cur) {
      std::vector<std::string> paths(cur->entries.size());
      for (size_t k = 0; k < cur->entries.size(); k++) {
        auto& e = cur->entries[k];
        paths[k] = (e.parent >= 0 ? paths[e.parent] + "/" : std::string()) + profiler::name(e.id);
        curByPath[paths[k]] = {e.ms, e.calls};
      }
    }
    double frameMs = cur ? std::max(cur->ms, 1e-6) : 1;
    ImGui::TextDisabled("%s frame %llu: %.2f ms", sel >= 0 ? "selected" : "latest", cur ? (unsigned long long)cur->index : 0ULL, cur ? cur->ms : 0.0);
    if (ImGui::BeginTable("##prof", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0, std::max(120.0f, ImGui::GetContentRegionAvail().y * 0.62f)))) {
      ImGui::TableSetupScrollFreeze(0, 1);
      ImGui::TableSetupColumn("Scope (main thread)", ImGuiTableColumnFlags_WidthStretch, 3);
      ImGui::TableSetupColumn("ms");
      ImGui::TableSetupColumn("%");
      ImGui::TableSetupColumn("calls");
      ImGui::TableSetupColumn("avg ms");
      ImGui::TableSetupColumn("max ms");
      ImGui::TableHeadersRow();
      for (auto& row : sum.value("main", json::array())) {
        std::string path = row["scope"];
        int depth = row.value("depth", 0);
        auto it = curByPath.find(path);
        double ms = it != curByPath.end() ? it->second.first : 0;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Indent(depth * 14.0f + 1);
        ImGui::TextUnformatted(path.substr(path.find_last_of('/') == std::string::npos ? 0 : path.find_last_of('/') + 1).c_str());
        ImGui::Unindent(depth * 14.0f + 1);
        ImGui::TableNextColumn();
        ImGui::Text("%.3f", ms);
        ImGui::TableNextColumn();
        ImGui::Text("%.1f", ms / frameMs * 100);
        ImGui::TableNextColumn();
        ImGui::Text("%d", it != curByPath.end() ? it->second.second : 0);
        ImGui::TableNextColumn();
        ImGui::Text("%.3f", row.value("avgMs", 0.0));
        ImGui::TableNextColumn();
        ImGui::Text("%.3f", row.value("maxMs", 0.0));
      }
      ImGui::EndTable();
    }
    if (ImGui::BeginTable("##side", 2, ImGuiTableFlags_SizingStretchSame)) {
      ImGui::TableNextColumn();
      ImGui::TextDisabled("Worker threads (per frame, all threads)");
      for (auto& w : sum.value("workers", json::array()))
        ImGui::Text("%-20s %7.2f ms  %5.1f calls", w["scope"].get<std::string>().c_str(), w.value("avgMsPerFrame", 0.0), w.value("callsPerFrame", 0.0));
      ImGui::Text("jobs queued %d on %d threads", jobs().queued(), jobs().threads());
      ImGui::TableNextColumn();
      ImGui::TextDisabled("GPU (timer queries, a few frames late)");
      if (cur)
        for (auto& [id, ms] : cur->gpu) ImGui::Text("%-24s %6.2f ms", profiler::name(id).c_str(), ms);
      ImGui::Text("%-24s %6.2f ms", "total", cur ? gpuTotal(*cur) : 0.0);
      ImGui::EndTable();
    }
  }
  ImGui::End();
}

void registerProfilerCommands() {
  registerCommand("profile.start", "start recording every profiler scope (main thread, workers, GPU stages)", [](auto&) {
    profiler::captureStart();
    return json{{"capturing", true}};
  });
  registerCommand("profile.stop", "stop recording (profile.dump writes it)", [](auto&) {
    profiler::captureStop();
    return json{{"capturing", false}};
  });
  registerCommand("profile.dump", "profile.dump [file.json]: stop and write the capture (Chrome trace events + summary; open in ui.perfetto.dev)", [](auto& a) {
    profiler::captureStop();
    std::string p = a.size() > 1 ? a[1] : paths::userFile(strf("profiles/kosmos_%llu.json", (unsigned long long)engine().frame));
    std::string err;
    if (!profiler::captureDump(p, &err)) return json{{"error", err}};
    KLOG("profile written: %s", p.c_str());
    return json{{"path", p}};
  });
  registerCommand("profile.summary", "profile.summary [frames]: average/max ms per scope over the last frames (default 120)", [](auto& a) {
    return profiler::summary(a.size() > 1 ? std::max(1, std::stoi(a[1])) : 120);
  });
}

}  // namespace kosmos
