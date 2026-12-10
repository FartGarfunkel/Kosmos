// store_steam.cpp (parity2): the Steam backend of the store (store.h), on the Steamworks SDK's flat C API
// (steam_api_flat.h) with manual callback dispatch: no SDK C++ classes are subclassed, nothing runs on Steam's threads.
//
// Built only when CMake is given the SDK: cmake -S . -B build -DKOSMOS_STEAMWORKS_SDK=/path/to/steamworks_sdk
// (the folder holding public/ and redistributable_bin/). The SDK is Valve's, under the Steamworks SDK licence: it is
// linked, never copied into this repository; libsteam_api is copied next to the program by the build.
// Without it, steamBackend() is nullptr and games use the local store.
//
// Project setup (project.json): "store": {"backend": "steam", "steam": {"appId": 480, "relaunch": false}}.
//  - appId: during development (started outside Steam) it goes to SteamAppId/SteamGameId so the client knows the game.
//  - relaunch true: a release started outside Steam asks Steam to start it (SteamAPI_RestartAppIfNecessary) and quits.
// Achievements, stats and leaderboards must also exist in the app's Steamworks settings with the same ids
// (data/achievements.json "steam" names them when they differ). Cloud: enable Steam Cloud for the app (byte quota).
// Joining: Steam's "Join game" / an accepted invite give the connect string ("--join host:port") or a lobby; a game
// started by an invite gets the connect string on its command line (net.cpp's --join) or +connect_lobby <id>.
#include "store.h"

#ifndef KOSMOS_STEAMWORKS

namespace kosmos::store {
Backend* steamBackend() { return nullptr; }
}  // namespace kosmos::store

#else

#include <steam/steam_api_flat.h>
#include <stb_image_write.h>

#include <cstdlib>
#include <functional>
#include <map>
#include <set>
#include <vector>

#include "app.h"

namespace kosmos::store {
bool boardAscending(const std::string& board);   // store.cpp

namespace {

class SteamBackend : public Backend {
 public:
  const char* name() const override { return "steam"; }

  bool start(std::string& why) override {
    json cfg = engine().project.value("store", json::object()).value("steam", json::object());
    u32 appId = cfg.value("appId", 0u);
    if (appId && cfg.value("relaunch", false) && SteamAPI_RestartAppIfNecessary(appId)) {
      why = "Steam is starting the game itself";
      engine().quit = true;
      return false;
    }
    if (appId && !getenv("SteamAppId")) {   // development: started outside Steam
      std::string id = std::to_string(appId);
#if defined(_WIN32)
      _putenv_s("SteamAppId", id.c_str());
      _putenv_s("SteamGameId", id.c_str());
#else
      setenv("SteamAppId", id.c_str(), 0);
      setenv("SteamGameId", id.c_str(), 0);
#endif
    }
    SteamErrMsg err = {};
    if (SteamAPI_InitFlat(&err) != k_ESteamAPIInitResult_OK) {
      why = std::string("Steam did not start: ") + err;
      return false;
    }
    SteamAPI_ManualDispatch_Init();
    pipe_ = SteamAPI_GetHSteamPipe();
    stats_ = SteamAPI_SteamUserStats();
    friends_ = SteamAPI_SteamFriends();
    remote_ = SteamAPI_SteamRemoteStorage();
    mm_ = SteamAPI_SteamMatchmaking();
    utils_ = SteamAPI_SteamUtils();
    user_ = SteamAPI_SteamUser();
    if (!stats_ || !friends_ || !remote_ || !mm_ || !utils_ || !user_) {
      why = "Steam interfaces missing (SDK and client versions differ?)";
      SteamAPI_Shutdown();
      return false;
    }
    me_ = SteamAPI_ISteamUser_GetSteamID(user_);
    auto& a = engine().args;   // started by a lobby invite
    for (size_t i = 1; i + 1 < a.size(); i++)
      if (a[i] == "+connect_lobby") joinLobby(a[i + 1], {});
    KLOG("store: Steam started (app %u, user %s)", SteamAPI_ISteamUtils_GetAppID(utils_), userName().c_str());
    return true;
  }
  void stop() override {
    if (lobby_) SteamAPI_ISteamMatchmaking_LeaveLobby(mm_, lobby_);
    SteamAPI_ISteamUserStats_StoreStats(stats_);
    SteamAPI_Shutdown();
  }

  void frame() override {
    SteamAPI_ManualDispatch_RunFrame(pipe_);
    CallbackMsg_t msg;
    while (SteamAPI_ManualDispatch_GetNextCallback(pipe_, &msg)) {
      handle(msg);
      SteamAPI_ManualDispatch_FreeLastCallback(pipe_);
    }
  }

  // ---- achievements and stats ----
  void unlocked(const Achievement& a) override { SteamAPI_ISteamUserStats_SetAchievement(stats_, a.platformId.c_str()); }
  void locked(const Achievement& a) override { SteamAPI_ISteamUserStats_ClearAchievement(stats_, a.platformId.c_str()); }
  void progress(const Achievement& a, double cur, double max) override {
    SteamAPI_ISteamUserStats_IndicateAchievementProgress(stats_, a.platformId.c_str(), (uint32)std::max(0.0, cur), (uint32)std::max(1.0, max));
  }
  void stat(const Stat& s) override {
    bool ok = s.isFloat ? SteamAPI_ISteamUserStats_SetStatFloat(stats_, s.platformId.c_str(), (float)s.value)
                        : SteamAPI_ISteamUserStats_SetStatInt32(stats_, s.platformId.c_str(), (int32)s.value);
    if (!ok && warned_.insert(s.platformId).second) KWARN("store: Steam has no stat '%s' (add it in the app's Steamworks settings)", s.platformId.c_str());
  }
  void commit() override { SteamAPI_ISteamUserStats_StoreStats(stats_); }
  void pull(std::map<std::string, bool>& out) override {
    uint32 n = SteamAPI_ISteamUserStats_GetNumAchievements(stats_);
    for (uint32 i = 0; i < n; i++) {
      const char* id = SteamAPI_ISteamUserStats_GetAchievementName(stats_, i);
      bool got = false;
      if (id && SteamAPI_ISteamUserStats_GetAchievement(stats_, id, &got)) out[id] = got;
    }
  }
  std::string achievementIcon(const Achievement& a) override {
    int img = SteamAPI_ISteamUserStats_GetAchievementIcon(stats_, a.platformId.c_str());
    uint32 w = 0, h = 0;
    if (!img || !SteamAPI_ISteamUtils_GetImageSize(utils_, img, &w, &h) || !w || !h) return "";   // (not downloaded yet: asked again later)
    std::vector<uint8> px((size_t)w * h * 4);
    if (!SteamAPI_ISteamUtils_GetImageRGBA(utils_, img, px.data(), (int)px.size())) return "";
    std::string path = paths::userFile("store/" + paths::projectName() + "/icons/" + a.id + (a.unlocked ? "" : "_locked") + ".png");
    writeFile(path, "");   // (makes the folder)
    return stbi_write_png(path.c_str(), (int)w, (int)h, 4, px.data(), (int)w * 4) ? path : "";
  }

  // ---- leaderboards ----
  bool submitScore(const std::string& board, i64 score, bool keepBest, ScoresFn fn) override {
    findBoard(board, [this, board, score, keepBest, fn](SteamLeaderboard_t h) {
      if (!h) return fail(fn, board, "no such leaderboard on Steam");
      SteamAPICall_t c = SteamAPI_ISteamUserStats_UploadLeaderboardScore(stats_, h, keepBest ? k_ELeaderboardUploadScoreMethodKeepBest : k_ELeaderboardUploadScoreMethodForceUpdate,
                                                                         (int32)score, nullptr, 0);
      expect<LeaderboardScoreUploaded_t>(c, [this, board, fn](LeaderboardScoreUploaded_t* r) {
        Scores s;
        s.board = board;
        s.ok = r && r->m_bSuccess;
        if (!s.ok) s.error = "upload failed";
        else s.entries.push_back({r->m_nGlobalRankNew, r->m_nScore, userName(), std::to_string(me_), true});
        if (fn) fn(s);
      });
    });
    return true;
  }
  bool fetchScores(const std::string& board, Range r, int count, ScoresFn fn) override {
    findBoard(board, [this, board, r, count, fn](SteamLeaderboard_t h) {
      if (!h) return fail(fn, board, "no such leaderboard on Steam");
      ELeaderboardDataRequest req = r == Range::AroundMe ? k_ELeaderboardDataRequestGlobalAroundUser
                                    : r == Range::Friends ? k_ELeaderboardDataRequestFriends : k_ELeaderboardDataRequestGlobal;
      int a = r == Range::AroundMe ? -count / 2 : 1, b = r == Range::AroundMe ? count / 2 : count;
      if (r == Range::Friends) a = b = 0;
      SteamAPICall_t c = SteamAPI_ISteamUserStats_DownloadLeaderboardEntries(stats_, h, req, a, b);
      expect<LeaderboardScoresDownloaded_t>(c, [this, board, count, fn](LeaderboardScoresDownloaded_t* d) {
        Scores s;
        s.board = board;
        s.ok = d != nullptr;
        if (!d) s.error = "download failed";
        for (int i = 0; d && i < d->m_cEntryCount && i < std::max(count, 1); i++) {
          LeaderboardEntry_t e;
          if (!SteamAPI_ISteamUserStats_GetDownloadedLeaderboardEntry(stats_, d->m_hSteamLeaderboardEntries, i, &e, nullptr, 0)) continue;
          uint64 id = e.m_steamIDUser.ConvertToUint64();
          const char* n = SteamAPI_ISteamFriends_GetFriendPersonaName(friends_, id);
          s.entries.push_back({e.m_nGlobalRank, e.m_nScore, n ? n : "", std::to_string(id), id == me_});
        }
        if (fn) fn(s);
      });
    });
    return true;
  }

  // ---- cloud ----
  bool cloudAvailable() override {
    return SteamAPI_ISteamRemoteStorage_IsCloudEnabledForAccount(remote_) && SteamAPI_ISteamRemoteStorage_IsCloudEnabledForApp(remote_);
  }
  bool cloudList(std::map<std::string, std::pair<i64, size_t>>& out) override {
    int32 n = SteamAPI_ISteamRemoteStorage_GetFileCount(remote_);
    for (int32 i = 0; i < n; i++) {
      int32 size = 0;
      const char* f = SteamAPI_ISteamRemoteStorage_GetFileNameAndSize(remote_, i, &size);
      if (f) out[f] = {SteamAPI_ISteamRemoteStorage_GetFileTimestamp(remote_, f), (size_t)size};
    }
    return true;
  }
  bool cloudRead(const std::string& n, std::string& data) override {
    int32 size = SteamAPI_ISteamRemoteStorage_GetFileSize(remote_, n.c_str());
    if (size <= 0 && !SteamAPI_ISteamRemoteStorage_FileExists(remote_, n.c_str())) return false;
    data.resize((size_t)std::max(0, size));
    return SteamAPI_ISteamRemoteStorage_FileRead(remote_, n.c_str(), data.data(), size) == size;
  }
  bool cloudWrite(const std::string& n, const std::string& data) override {
    return SteamAPI_ISteamRemoteStorage_FileWrite(remote_, n.c_str(), data.data(), (int32)data.size());
  }
  bool cloudRemove(const std::string& n) override { return SteamAPI_ISteamRemoteStorage_FileDelete(remote_, n.c_str()); }

  // ---- people ----
  void presence(const std::string& k, const std::string& v) override { SteamAPI_ISteamFriends_SetRichPresence(friends_, k.c_str(), v.empty() ? nullptr : v.c_str()); }
  void clearPresence() override { SteamAPI_ISteamFriends_ClearRichPresence(friends_); }
  std::string userName() override {
    const char* n = SteamAPI_ISteamFriends_GetPersonaName(friends_);
    return n ? n : "";
  }
  bool friends(std::vector<Friend>& out) override {
    int n = SteamAPI_ISteamFriends_GetFriendCount(friends_, k_EFriendFlagImmediate);
    uint32 app = SteamAPI_ISteamUtils_GetAppID(utils_);
    for (int i = 0; i < n; i++) {
      uint64 id = SteamAPI_ISteamFriends_GetFriendByIndex(friends_, i, k_EFriendFlagImmediate);
      Friend f;
      f.id = std::to_string(id);
      const char* nm = SteamAPI_ISteamFriends_GetFriendPersonaName(friends_, id);
      f.name = nm ? nm : "";
      f.online = SteamAPI_ISteamFriends_GetFriendPersonaState(friends_, id) != k_EPersonaStateOffline;
      FriendGameInfo_t g;
      f.playing = SteamAPI_ISteamFriends_GetFriendGamePlayed(friends_, id, &g) && g.m_gameID.AppID() == app;
      out.push_back(f);
    }
    return true;
  }
  bool invite(const std::string& friendId, const std::string& connect) override {
    uint64 id = std::strtoull(friendId.c_str(), nullptr, 10);
    if (lobby_) return SteamAPI_ISteamMatchmaking_InviteUserToLobby(mm_, lobby_, id);
    return SteamAPI_ISteamFriends_InviteUserToGame(friends_, id, connect.c_str());
  }
  bool inviteDialog() override {
    if (lobby_) SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog(friends_, lobby_);
    else SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialogConnectString(friends_, connectString().c_str());
    return true;
  }
  bool lobbies(LobbiesFn fn) override {
    SteamAPICall_t c = SteamAPI_ISteamMatchmaking_RequestLobbyList(mm_);
    expect<LobbyMatchList_t>(c, [this, fn](LobbyMatchList_t* r) {
      std::vector<Lobby> out;
      for (uint32 i = 0; r && i < r->m_nLobbiesMatching; i++) out.push_back(describe(SteamAPI_ISteamMatchmaking_GetLobbyByIndex(mm_, (int)i)));
      if (fn) fn(r != nullptr, out, r ? "" : "lobby list failed");
    });
    return true;
  }
  bool createLobby(int max, bool isPublic, LobbyFn fn) override {
    SteamAPICall_t c = SteamAPI_ISteamMatchmaking_CreateLobby(mm_, isPublic ? k_ELobbyTypePublic : k_ELobbyTypeFriendsOnly, std::max(2, max));
    expect<LobbyCreated_t>(c, [this, fn](LobbyCreated_t* r) {
      if (!r || r->m_eResult != k_EResultOK) {
        if (fn) fn(false, {}, "Steam could not make the lobby");
        return;
      }
      lobby_ = r->m_ulSteamIDLobby;
      std::string game = engine().project.value("name", paths::projectName());
      SteamAPI_ISteamMatchmaking_SetLobbyData(mm_, lobby_, "name", game.c_str());
      SteamAPI_ISteamMatchmaking_SetLobbyData(mm_, lobby_, "owner", userName().c_str());
      SteamAPI_ISteamMatchmaking_SetLobbyData(mm_, lobby_, "connect", connectString().c_str());
      if (fn) fn(true, describe(lobby_), "");
    });
    return true;
  }
  bool joinLobby(const std::string& id, LobbyFn fn) override {
    SteamAPICall_t c = SteamAPI_ISteamMatchmaking_JoinLobby(mm_, std::strtoull(id.c_str(), nullptr, 10));
    expect<LobbyEnter_t>(c, [this, fn](LobbyEnter_t* r) {
      bool ok = r && r->m_EChatRoomEnterResponse == k_EChatRoomEnterResponseSuccess;
      if (!ok) {
        if (fn) fn(false, {}, "could not enter the lobby");
        return;
      }
      lobby_ = r->m_ulSteamIDLobby;
      Lobby l = describe(lobby_);
      if (!l.connect.empty()) requestJoin(l.connect);   // the lobby's host game
      if (fn) fn(true, l, "");
    });
    return true;
  }
  void leaveLobby() override {
    if (lobby_) SteamAPI_ISteamMatchmaking_LeaveLobby(mm_, lobby_);
    lobby_ = 0;
  }

 private:
  struct Pending {
    int expected = 0;
    std::function<void(void*)> fn;   // nullptr data: failed
  };
  HSteamPipe pipe_ = 0;
  ISteamUserStats* stats_ = nullptr;
  ISteamFriends* friends_ = nullptr;
  ISteamRemoteStorage* remote_ = nullptr;
  ISteamMatchmaking* mm_ = nullptr;
  ISteamUtils* utils_ = nullptr;
  ISteamUser* user_ = nullptr;
  uint64 me_ = 0, lobby_ = 0;
  std::map<SteamAPICall_t, Pending> calls_;
  std::map<std::string, SteamLeaderboard_t> boards_;
  std::set<std::string> warned_;

  template <class T>
  void expect(SteamAPICall_t c, std::function<void(T*)> fn) {
    if (c == k_uAPICallInvalid) {
      fn(nullptr);
      return;
    }
    calls_[c] = {T::k_iCallback, [fn](void* d) { fn((T*)d); }};
  }
  void handle(const CallbackMsg_t& m) {
    if (m.m_iCallback == SteamAPICallCompleted_t::k_iCallback) {
      auto* done = (SteamAPICallCompleted_t*)m.m_pubParam;
      auto it = calls_.find(done->m_hAsyncCall);
      if (it == calls_.end()) return;
      Pending p = std::move(it->second);
      calls_.erase(it);
      std::vector<uint8> buf(done->m_cubParam);
      bool failed = true;
      bool got = SteamAPI_ManualDispatch_GetAPICallResult(pipe_, done->m_hAsyncCall, buf.data(), (int)buf.size(), p.expected, &failed);
      p.fn(got && !failed ? buf.data() : nullptr);
      return;
    }
    if (m.m_iCallback == GameRichPresenceJoinRequested_t::k_iCallback) {   // "Join game" on a friend / an accepted invite
      auto* r = (GameRichPresenceJoinRequested_t*)m.m_pubParam;
      requestJoin(r->m_rgchConnect);
    } else if (m.m_iCallback == GameLobbyJoinRequested_t::k_iCallback) {
      auto* r = (GameLobbyJoinRequested_t*)m.m_pubParam;
      joinLobby(std::to_string(r->m_steamIDLobby.ConvertToUint64()), {});
    }
  }
  void findBoard(const std::string& board, std::function<void(SteamLeaderboard_t)> fn) {
    auto it = boards_.find(board);
    if (it != boards_.end()) return fn(it->second);
    SteamAPICall_t c = SteamAPI_ISteamUserStats_FindOrCreateLeaderboard(stats_, board.c_str(),
                                                                        boardAscending(board) ? k_ELeaderboardSortMethodAscending : k_ELeaderboardSortMethodDescending,
                                                                        k_ELeaderboardDisplayTypeNumeric);
    expect<LeaderboardFindResult_t>(c, [this, board, fn](LeaderboardFindResult_t* r) {
      SteamLeaderboard_t h = r && r->m_bLeaderboardFound ? r->m_hSteamLeaderboard : 0;
      if (h) boards_[board] = h;
      fn(h);
    });
  }
  static void fail(const ScoresFn& fn, const std::string& board, const char* why) {
    Scores s;
    s.board = board;
    s.error = why;
    if (fn) fn(s);
  }
  Lobby describe(uint64 id) {
    Lobby l;
    l.id = std::to_string(id);
    auto data = [&](const char* k) {
      const char* v = SteamAPI_ISteamMatchmaking_GetLobbyData(mm_, id, k);
      return std::string(v ? v : "");
    };
    l.name = data("name");
    l.owner = data("owner");
    l.connect = data("connect");
    l.members = SteamAPI_ISteamMatchmaking_GetNumLobbyMembers(mm_, id);
    l.max = SteamAPI_ISteamMatchmaking_GetLobbyMemberLimit(mm_, id);
    return l;
  }
};

}  // namespace

Backend* steamBackend() { return new SteamBackend(); }
}  // namespace kosmos::store

#endif
