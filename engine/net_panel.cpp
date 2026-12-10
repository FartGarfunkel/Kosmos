// net_panel.cpp: the Network editor panel: host / join / LAN games, players, the net graph (RTT, bandwidth, loss,
// prediction corrections, entities in scope), per-client numbers on the server, network simulation, chat.
#include <enet/enet.h>
#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>

#include "net_internal.h"

namespace kosmos::net {

// one line of the net graph: the last 30 s, newest on the right, its current value and range in the overlay
static void graphLine(const char* label, const float* ring, int at, const char* unit, ImVec4 col) {
  constexpr int N = State::Graph::N;
  float v[N];
  int n = std::min(at, N);
  float mx = 0;
  for (int i = 0; i < n; i++) {
    v[i] = ring[(at - n + i + N * 4) % N];
    mx = std::max(mx, v[i]);
  }
  float cur = n ? v[n - 1] : 0.f;
  char over[96];
  snprintf(over, sizeof over, "%s %.1f %s (max %.1f)", label, cur, unit, mx);
  ImGui::PushStyleColor(ImGuiCol_PlotLines, col);
  ImGui::PlotLines("##g", v, std::max(n, 1), 0, over, 0.f, std::max(mx * 1.15f, 1.f), ImVec2(-1, 38));
  ImGui::PopStyleColor();
}

static void netGraph() {
  State& st = S();
  auto& g = st.graph;
  ImGui::PushID("graph");
  ImGui::PushID(0), graphLine("RTT", g.rtt, g.at, "ms", ImVec4(0.4f, 0.8f, 1, 1)), ImGui::PopID();
  ImGui::PushID(1), graphLine("up", g.up, g.at, "KB/s", ImVec4(1, 0.7f, 0.3f, 1)), ImGui::PopID();
  ImGui::PushID(2), graphLine("down", g.down, g.at, "KB/s", ImVec4(0.5f, 1, 0.5f, 1)), ImGui::PopID();
  ImGui::PushID(3), graphLine("loss", g.loss, g.at, "%", ImVec4(1, 0.4f, 0.4f, 1)), ImGui::PopID();
  if (st.role == NetRole::Client) {
    ImGui::PushID(4), graphLine("corrections", g.corr, g.at, "/s", ImVec4(1, 1, 0.4f, 1)), ImGui::PopID();
    ImGui::PushID(5), graphLine("prediction error", g.err, g.at, "mm", ImVec4(0.9f, 0.6f, 1, 1)), ImGui::PopID();
  }
  ImGui::PushID(6), graphLine(isServer() ? "in scope (mean)" : "replicated", g.scope, g.at, "", ImVec4(0.7f, 0.7f, 0.7f, 1)), ImGui::PopID();
  ImGui::PopID();
}

static void connectionLog() {
  auto log = routerLog();
  if (log.empty()) return;
  if (ImGui::TreeNodeEx("Connection log", ImGuiTreeNodeFlags_DefaultOpen)) {
    for (auto& l : log) ImGui::TextWrapped("%s", l.c_str());
    ImGui::TreePop();
  }
}

static void firewallHelp(int port) {
#ifdef _WIN32
  ImGui::TextDisabled("Windows Firewall may keep friends out (or an antivirus's firewall).");
  if (ImGui::SmallButton("Let Kosmos through Windows Firewall (Windows asks once)")) firewallOpen(port);
  return;
#endif
  if (!firewalldRunning()) return;
  ImGui::TextColored(ImVec4(1, 0.8f, 0.4f, 1), "The firewall (firewalld) keeps other computers out until port %d is opened:", port);
  std::string cmd = firewallCommand(port);
  ImGui::TextWrapped("%s", cmd.c_str());
  if (ImGui::SmallButton("Copy")) ImGui::SetClipboardText(cmd.c_str());
  ImGui::SameLine();
  if (ImGui::SmallButton("Open the firewall (asks for your password)")) firewallOpen(port);
}

void drawPanel() {
  State& st = S();
  static HostOptions ho;
  static JoinOptions jo = [] {
    JoinOptions o;
    o.address = "127.0.0.1";
    return o;
  }();
  static std::string lanAddr;
  static double lanAddrAt = -100;
  ImGui::SetNextItemWidth(180);
  if (ImGui::InputText("Your name", &st.name)) settings()["playerName"] = st.name;
  if (!st.lastError.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", st.lastError.c_str());
  if (st.role == NetRole::Off) {
    ImGui::SeparatorText("Host");
    ImGui::SetNextItemWidth(120);
    ImGui::InputInt("Port (UDP and TCP)", &ho.port);
    ImGui::Checkbox("Ask the router to let friends in (UPnP)", &ho.upnp);
    ImGui::SameLine();
    ImGui::Checkbox("TCP too", &ho.tcp);
    ImGui::SetNextItemWidth(160);
    ImGui::InputText("Password", &ho.password, ImGuiInputTextFlags_Password);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80);
    ImGui::InputInt("Max players", &ho.maxPlayers);
    ho.maxPlayers = std::clamp(ho.maxPlayers, 1, MAX_PEERS - 1);
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##motd", "Message of the day", &ho.motd);
    if (ImGui::Button("Host this scene", ImVec2(-1, 0))) host(ho);
    firewallHelp(ho.port);
    if (ImGui::SmallButton("Find my internet address")) findPublicAddress();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Asks api.ipify.org (an outside service) once, only when you click");
    if (std::string v = vpnAdvice(ho.port); !v.empty()) ImGui::TextColored(ImVec4(1, 0.8f, 0.4f, 1), "%s", v.c_str());
    ImGui::SeparatorText("Join");
    ImGui::SetNextItemWidth(-80);
    ImGui::InputText("##addr", &jo.address);
    ImGui::SameLine();
    if (ImGui::Button("Join", ImVec2(-1, 0))) join(jo);
    ImGui::SetNextItemWidth(160);
    ImGui::InputText("Server password", &jo.password, ImGuiInputTextFlags_Password);
    ImGui::SameLine();
    ImGui::Checkbox("TCP only", &jo.tcpOnly);
    ImGui::SameLine();
    ImGui::Checkbox("(test: UDP lost)", &jo.testUdpLost);
    ImGui::SeparatorText("On this network");
    auto games = lanGames();
    if (games.empty()) {
      ImGui::TextDisabled("(listening for games...)");
      if (firewalldRunning())
        ImGui::TextDisabled("Nothing showing up? The firewall may block LAN discovery (UDP %d): the firewall button above opens it too.", NET_DISCOVERY_PORT);
    }
    for (auto& g : games) {
      ImGui::PushID((g.address + std::to_string(g.port)).c_str());
      if (ImGui::SmallButton("Join")) {
        JoinOptions o = jo;
        o.address = strf("%s:%d", g.address.c_str(), g.port);
        join(o);
      }
      ImGui::SameLine();
      ImGui::Text("%s%s  (%s, %d/%d players%s)  %s:%d", g.password ? "[locked] " : "", g.name.c_str(), g.host.c_str(), g.players, g.maxPlayers,
                  g.dedicated ? ", server" : "", g.address.c_str(), g.port);
      if (!g.motd.empty()) ImGui::TextDisabled("   %s", g.motd.c_str());
      ImGui::PopID();
    }
    connectionLog();
  } else {
    if (st.role == NetRole::Host) {
      if (nowSeconds() - lanAddrAt > 10) lanAddr = localAddress(), lanAddrAt = nowSeconds();
      ImGui::Text("Hosting '%s' on port %d (UDP%s)%s", st.sessionName.c_str(), st.port, st.tcp ? " and TCP" : "", st.hostOpts.password.empty() ? "" : ", password");
      if (!lanAddr.empty()) ImGui::TextDisabled("others on this network join %s:%d", lanAddr.c_str(), st.port);
      firewallHelp(st.port);
      connectionLog();
    } else {
      JoinProgress jp = joinProgress();
      if (st.cstate < 3 || (jp.total > 0 && jp.done < jp.total)) {
        ImGui::ProgressBar(jp.fraction, ImVec2(-1, 0), jp.text.c_str());
        connectionLog();
      }
      static const char* cs[] = {"connecting to", "saying hello to", "loading the world from", "playing on"};
      ImGui::Text("%s %s  (peer %d%s)", cs[std::clamp(st.cstate, 0, 3)], st.address.c_str(), st.me, jp.overTcp ? ", over TCP" : "");
      ImGui::Text("RTT %.0f ms (ENet %u ms)", st.rtt, st.server ? st.server->roundTripTime : 0u);
    }
    if (ImGui::Button(isServer() ? "Stop hosting" : "Leave", ImVec2(-1, 0))) {
      leave();
      return;
    }
    ImGui::SeparatorText("Players");
    if (ImGui::BeginTable("players", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
      for (auto& p : players()) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(p.name.c_str());
        ImGui::TableNextColumn();
        ImGui::Text(p.peer ? "peer %d" : "server", p.peer);
        ImGui::TableNextColumn();
        ImGui::Text("%.0f ms", p.ping);
        ImGui::TableNextColumn();
        if (isServer() && p.peer && p.local == 0) {
          ImGui::PushID(p.peer);
          if (ImGui::SmallButton("Kick")) kick(std::to_string(p.peer));
          ImGui::PopID();
        }
      }
      ImGui::EndTable();
    }
    ImGui::SeparatorText("Net graph");
    netGraph();
    if (isServer() && !st.peers.empty() && ImGui::BeginTable("clients", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("client");
      ImGui::TableSetupColumn("RTT ms");
      ImGui::TableSetupColumn("loss %");
      ImGui::TableSetupColumn("out KB/s");
      ImGui::TableSetupColumn("in KB/s");
      ImGui::TableSetupColumn("in scope");
      ImGui::TableSetupColumn("waiting");
      ImGui::TableHeadersRow();
      for (auto& p : st.peers) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(p.name.c_str());
        ImGui::TableNextColumn();
        ImGui::Text("%.0f", p.rtt);
        ImGui::TableNextColumn();
        ImGui::Text("%.1f", p.loss * 100.0);
        ImGui::TableNextColumn();
        ImGui::Text("%.1f", p.outRate / 1024.0);
        ImGui::TableNextColumn();
        ImGui::Text("%.1f", p.inRate / 1024.0);
        ImGui::TableNextColumn();
        ImGui::Text("%d", p.inScope);
        ImGui::TableNextColumn();
        ImGui::Text("%d", p.pending);
      }
      ImGui::EndTable();
    }
    ImGui::Text("ENet up %.1f KB/s down %.1f KB/s   snapshots %.0f Hz, commands %.0f Hz (%s movement)", st.upRate / 1024.0, st.downRate / 1024.0,
                st.rate, st.tickRate, st.serverMove ? "server" : "client");
    ImGui::Text("replicated entities %d   snapshot ~%.0f B, %.1f records", replicatedCount(), st.snapBytes, st.snapEnts);
    ImGui::Text("interpolation delay %.0f ms   edits in %llu / out %llu", meanDelay() * 1000.0, (unsigned long long)st.editsIn, (unsigned long long)st.editsOut);
    if (isServer()) ImGui::Text("server tick %.2f ms (max %.2f), interest management %.2f ms", st.tickMs, st.tickMsMax, st.scopeMs);
    if (st.corrections || st.rejected) ImGui::Text("corrections %llu   rejected %llu", (unsigned long long)st.corrections, (unsigned long long)st.rejected);
  }
  ImGui::SeparatorText("Simulate a bad network");
  float lag = (float)st.sim.lag, jit = (float)st.sim.jitter, loss = (float)st.sim.loss * 100.f;
  bool ch = false;
  ImGui::SetNextItemWidth(110);
  ch |= ImGui::DragFloat("lag ms", &lag, 1, 0, 2000, "%.0f");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(110);
  ch |= ImGui::DragFloat("jitter ms", &jit, 1, 0, 1000, "%.0f");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(110);
  ch |= ImGui::DragFloat("loss %", &loss, 0.1f, 0, 100, "%.1f");
  if (ch) simulate(lag, jit, loss / 100.0);
  if (st.role == NetRole::Off) return;
  if (!st.chat.empty()) {
    ImGui::SeparatorText("Chat");
    for (size_t i = st.chat.size() > 8 ? st.chat.size() - 8 : 0; i < st.chat.size(); i++) ImGui::TextWrapped("%s", st.chat[i].c_str());
  }
  static std::string say;
  ImGui::SetNextItemWidth(-1);
  if (ImGui::InputText("##say", &say, ImGuiInputTextFlags_EnterReturnsTrue) && !say.empty()) {
    runCommand("net.say " + say);
    say.clear();
  }
}

}  // namespace kosmos::net
