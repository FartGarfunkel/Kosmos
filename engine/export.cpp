// export.cpp: standalone builds of the open project (project.export, Project > Export, `kosmos --export DIR`), for
// Linux or Windows, and the data pack they carry.
//  - the program, the engine and the project's game module from the target's build (Windows from Linux: the MinGW
//    cross build in build-win/, cmake/mingw-w64.cmake), plus the runtime DLLs next to them (libwinpthread-1.dll);
//  - stripped (strip / x86_64-w64-mingw32-strip, when one is installed);
//  - the engine's data, shaders and assets and the project (without its C++ source) in ONE file, data.pak (a zip:
//    deflate). The first start unpacks it into the player's folder (pak/<stamp>/) and runs from there; later starts
//    reuse that copy. (Not a virtual file system: every subsystem still reads loose files.) --no-pack copies them loose;
//  - licences, loose (licenses/), and a launcher: play.sh or play.bat (`kosmos --game --release`, the game's own user
//    folder). The editor is in the same program; --release turns off the live API and engine restarts.
#include <miniz.h>

#include <algorithm>
#include <cctype>
#include <filesystem>

#include "app.h"

namespace fs = std::filesystem;

namespace kosmos {

namespace {
bool isWindowsTarget(const std::string& t) {
#ifdef _WIN32
  return t != "linux";
#else
  return t == "windows";
#endif
}
// where the target's binaries are: this program's folder for the host, else a cross build next to it
std::string targetBinDir(const ExportOptions& o, bool win) {
  if (!o.binDir.empty()) return o.binDir;
#ifdef _WIN32
  bool host = win;
#else
  bool host = !win;
#endif
  if (host) return paths::exeDir();
  if (const char* e = getenv(win ? "KOSMOS_WIN_BIN" : "KOSMOS_LINUX_BIN"); e && *e) return e;
  return paths::root() + (win ? "/build-win/bin" : "/build/bin");
}
std::string libName(const std::string& base, bool win) { return win ? base + ".dll" : "lib" + base + ".so"; }

void stripFile(const std::string& file, bool win, bool program) {
#ifdef _WIN32
  std::string tool = "strip";
#else
  std::string tool = win ? "x86_64-w64-mingw32-strip" : "strip";
#endif
  std::string cmd = tool + (program ? " --strip-all " : " --strip-unneeded ") + os::shellQuote(file) + " 2>&1";
  FILE* f = os::popenRead(cmd);
  std::string out;
  if (f) {
    char b[512];
    while (fgets(b, sizeof b, f)) out += b;
  }
  if (!f || os::pcloseRead(f) != 0) KWARN("export: %s did not strip %s (%s): it stays as it is", tool.c_str(), file.c_str(), out.c_str());
}

bool skipFile(const fs::path& p) {   // editor droppings and temporaries never go into a build
  std::string n = p.filename().string();
  return n.ends_with(".tmp") || n.ends_with(".bak") || n == ".DS_Store" || n == "Thumbs.db";
}

// adds every file under dir as <prefix>/<relative path>
bool packDir(mz_zip_archive& z, const fs::path& dir, const std::string& prefix, int& files, std::string& err, const std::string& skipTop = "") {
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    fs::path rel = fs::relative(it->path(), dir, ec);
    if (!skipTop.empty() && rel.begin() != rel.end() && rel.begin()->string() == skipTop) {
      if (it->is_directory()) it.disable_recursion_pending();
      continue;
    }
    if (!it->is_regular_file() || skipFile(it->path())) continue;
    std::string name = prefix + "/" + rel.generic_string();
    if (!mz_zip_writer_add_file(&z, name.c_str(), it->path().string().c_str(), nullptr, 0, MZ_DEFAULT_LEVEL)) {
      err = "pack: couldn't add " + name;
      return false;
    }
    files++;
  }
  return true;
}
}  // namespace

bool exportProject(const std::string& outDir, std::string& err) {
  ExportOptions o;
  o.out = outDir;
  return exportProject(o, err);
}

bool exportProject(const ExportOptions& o, std::string& err) {
  std::error_code ec;
  std::string proj = paths::projectName();
  if (proj.empty()) return err = "no project open", false;
  std::string outDir = o.out.empty() ? paths::root() + "/dist/" + proj + (isWindowsTarget(o.target) ? "-windows" : "") : o.out;
  bool win = isWindowsTarget(o.target);
  std::string bin = targetBinDir(o, win);
  bool hasCode = fs::exists(paths::projectFile("game"), ec);
  if (!fileExists(bin + "/" + (win ? "kosmos.exe" : "kosmos")))
    return err = std::string("no ") + (win ? "Windows" : "Linux") + " build in " + bin +
                 (win ? " (cross-build: cmake -S . -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake && ninja -C build-win)" : ""),
           false;
  fs::create_directories(outDir, ec);
  // 1. binaries (+ Windows runtime DLLs), stripped
  std::vector<std::string> files = {win ? "kosmos.exe" : "kosmos", libName("kosmos_engine", win)};
  if (hasCode) files.push_back(libName("game_" + proj, win));
  if (!win && fileExists(bin + "/libsteam_api.so")) files.push_back("libsteam_api.so");   // (parity2) a build with the Steam store
  if (win)
    for (auto& f : listDir(bin))
      if (f.ends_with(".dll") && !f.starts_with("game_") && f != "kosmos_engine.dll") files.push_back(f);
  for (auto& f : files) {
    fs::copy_file(bin + "/" + f, outDir + "/" + f, fs::copy_options::overwrite_existing, ec);
    if (ec) return err = "copy " + f + ": " + ec.message(), false;
    if (o.strip && !f.starts_with("libwinpthread") && f.find("steam_api") == std::string::npos) stripFile(outDir + "/" + f, win, f == files[0]);   // (Steam's own libraries as shipped)
  }
  // 2. data: one pack, or loose folders
  for (auto d : {"data", "shaders", "assets", "projects"}) fs::remove_all(outDir + "/" + d, ec);
  fs::remove(outDir + "/data.pak", ec);
  int packed = 0;
  if (o.pack) {
    mz_zip_archive z{};
    std::string pak = outDir + "/data.pak";
    if (!mz_zip_writer_init_file(&z, pak.c_str(), 0)) return err = "can't write " + pak, false;
    bool ok = true;
    for (auto d : {"data", "shaders", "assets"})
      if (ok) ok = packDir(z, paths::root() + "/" + d, d, packed, err);
    if (ok) ok = packDir(z, paths::project(), "projects/" + proj, packed, err, "game");
    if (ok && !mz_zip_writer_finalize_archive(&z)) ok = false, err = "pack: couldn't finish " + pak;
    mz_zip_writer_end(&z);
    if (!ok) return fs::remove(pak, ec), false;
  } else {
    for (auto d : {"data", "shaders", "assets"}) fs::copy(paths::root() + "/" + d, outDir + "/" + d, fs::copy_options::recursive, ec);
    std::string pd = outDir + "/projects/" + proj;
    fs::create_directories(pd, ec);
    for (auto& e : fs::directory_iterator(paths::project(), ec))
      if (e.path().filename() != "game") fs::copy(e.path(), pd + "/" + e.path().filename().string(), fs::copy_options::recursive, ec);
  }
  // 3. licences: the notices for code ported into Kosmos, the vendored libraries' list and each library's licence file
  std::string lic = outDir + "/licenses";
  fs::remove_all(lic, ec);
  fs::create_directories(lic, ec);
  for (auto f : {"NOTICES.md", "VERSIONS.md"}) fs::copy_file(paths::root() + "/third_party/" + f, lic + "/" + f, fs::copy_options::overwrite_existing, ec);
  int licFiles = 0;
  for (auto& lib : fs::directory_iterator(paths::root() + "/third_party", ec)) {
    if (!lib.is_directory() || lib.path().filename() == "glslang") continue;   // (a build tool: not in the game)
    for (std::string sub : {"", "/docs"})
      for (auto& f : fs::directory_iterator(lib.path().string() + sub, ec)) {
        std::string n = f.path().filename().string(), low = n;
        for (auto& c : low) c = (char)std::tolower((unsigned char)c);
        bool isLic = low.find("license") != std::string::npos || low.find("licence") != std::string::npos ||
                     low.rfind("copying", 0) == 0 || low.rfind("notice", 0) == 0 || low == "ftl.txt";
        if (!f.is_regular_file() || !isLic) continue;
        fs::create_directories(lic + "/" + lib.path().filename().string(), ec);
        fs::copy_file(f.path(), lic + "/" + lib.path().filename().string() + "/" + n, fs::copy_options::overwrite_existing, ec);
        licFiles++;
      }
  }
  if (win) {   // the MinGW runtime's licence (GCC runtime library exception; winpthreads: MIT/BSD)
    fs::create_directories(lic + "/mingw-w64", ec);
    writeFile(lic + "/mingw-w64/README.txt",
              "kosmos.exe and its DLLs are built with MinGW-w64 GCC. libstdc++ and libgcc are linked in under the GCC Runtime Library\n"
              "Exception (GPLv3 + exception: no obligations on the program). libwinpthread-1.dll is MinGW-w64 winpthreads (MIT and BSD\n"
              "licences, https://github.com/mingw-w64/mingw-w64/blob/master/mingw-w64-libraries/winpthreads/COPYING).\n");
  }
  // 4. the launcher: the game alone, with its own folder for saves and settings (not the editor's)
  std::string title = engine().project.value("name", proj), slug;
  for (char c : title) slug += std::isalnum((unsigned char)c) ? c : '-';
  fs::remove(outDir + "/play.sh", ec);
  fs::remove(outDir + "/play.bat", ec);
  if (win) {
    writeFile(outDir + "/play.bat", "@echo off\r\nrem " + title + " (built with Kosmos " KOSMOS_VERSION "; licences in licenses\\)\r\n"
                                    "cd /d \"%~dp0\"\r\nstart \"\" kosmos.exe --game --release --project " + proj +
                                    " --userdir \"%APPDATA%\\" + slug + "\" %*\r\n");
  } else {
    writeFile(outDir + "/play.sh", "#!/bin/sh\n# " + title + " (built with Kosmos " KOSMOS_VERSION "; licences in licenses/)\n"
                                   "cd \"$(dirname \"$0\")\" && exec ./kosmos --game --release --project " + proj +
                                   " --userdir \"${XDG_DATA_HOME:-$HOME/.local/share}/" + slug + "\" \"$@\"\n");
    fs::permissions(outDir + "/play.sh", fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec, fs::perm_options::add, ec);
  }
  u64 bytes = 0;
  for (auto& e : fs::recursive_directory_iterator(outDir, ec))
    if (e.is_regular_file()) bytes += e.file_size(ec);
  KLOG("exported %s for %s to %s: %.1f MB, %s; run %s (%d licence files in licenses/)", proj.c_str(), win ? "Windows" : "Linux", outDir.c_str(),
       bytes / 1048576.0, o.pack ? strf("%d files in data.pak", packed).c_str() : "loose data", win ? "play.bat" : "play.sh", licFiles);
  return true;
}

// ---- the pack at run time ------------------------------------------------------------------------------------------------
// data.pak next to the program: unpacked once into <user>/pak/<size>-<mtime>/ (a finished copy has .complete); older
// copies are removed. Returns the folder to use as the root, or "" (no pack, or it could not be unpacked).
std::string paths::mountPack(const std::string& pak, const std::string& userDir) {
  std::error_code ec;
  if (!fs::exists(pak, ec)) return "";
  std::string stamp = strf("%llx-%llx", (unsigned long long)fs::file_size(pak, ec), (unsigned long long)fileMTime(pak));
  fs::path base = fs::path(userDir) / "pak", dir = base / stamp;
  if (fs::exists(dir / ".complete", ec)) return dir.string();
  for (auto& e : fs::directory_iterator(base, ec)) fs::remove_all(e.path(), ec);   // (an older version of the game)
  mz_zip_archive z{};
  if (!mz_zip_reader_init_file(&z, pak.c_str(), 0)) return "";
  bool ok = true;
  int n = (int)mz_zip_reader_get_num_files(&z);
  for (int i = 0; i < n && ok; i++) {
    mz_zip_archive_file_stat st;
    if (!mz_zip_reader_file_stat(&z, i, &st) || st.m_is_directory) continue;
    std::string name = st.m_filename;
    if (name.find("..") != std::string::npos || name.starts_with("/")) continue;   // (never outside the folder)
    fs::path to = dir / fs::path(name);
    fs::create_directories(to.parent_path(), ec);
    ok = mz_zip_reader_extract_to_file(&z, i, to.string().c_str(), 0);
  }
  mz_zip_reader_end(&z);
  if (!ok) return "";
  writeFile((dir / ".complete").string(), stamp);
  return dir.string();
}

}  // namespace kosmos
