cmake_minimum_required(VERSION 3.20)
project(Kosmos VERSION 0.1.0 LANGUAGES C CXX)
# Kosmos: engine (shared lib) + one hot-reloadable game module per project + one executable (editor / game).
# Layout and rules for contributors and AI agents: AGENTS.md. Design: docs/ARCHITECTURE.md.

set(KOSMOS_VERSION "0.1.0-dev" CACHE STRING "Version shown in the launcher and editor")
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
# every program and library lands in build/bin, and finds its neighbours there ($ORIGIN)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_BUILD_RPATH "$ORIGIN")
set(CMAKE_INSTALL_RPATH "$ORIGIN")
set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)

find_package(Threads REQUIRED)
if(MINGW)
  # (every target, Jolt included) GCC cannot align the Win64 stack to 32 bytes for AVX values (GCC bug 54412): aligned
  # vector moves of a DVec3 on the stack crashed (#GP). The assembler makes them unaligned moves (same speed today).
  add_compile_options(-Wa,-muse-unaligned-vector-move)
  add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-Wa,-mbig-obj>)   # (COFF's 32k-section limit: Luau.Analysis, the editor)
endif()
add_subdirectory(third_party)
if(WIN32)
  # Windows (MinGW-w64 cross build: cmake/mingw-w64.cmake): kosmos.exe, kosmos_engine.dll, game_<project>.dll (no "lib")
  set(CMAKE_SHARED_LIBRARY_PREFIX "")
  add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _USE_MATH_DEFINES _WIN32_WINNT=0x0A00)
endif()
if(MINGW)
  # the C++ runtime (libstdc++, libgcc) goes into every module; winpthreads stays one shared DLL (libwinpthread-1.dll,
  # copied next to the program). Nothing thread_local crosses a module boundary (emulated TLS is per module then).
  add_link_options(-static-libgcc -static-libstdc++)
  add_compile_definitions(__USE_MINGW_ANSI_STDIO=1)   # printf like on Linux (%zu, %lld), not msvcrt's
endif()

# The vendored SDL2 quietly leaves out X11/Wayland when their headers are missing; the result can only render
# offscreen (it runs, but no window ever appears). Stop here instead. (-DKOSMOS_HEADLESS_ONLY=ON for servers/CI.)
option(KOSMOS_HEADLESS_ONLY "Allow a build without X11/Wayland window support" OFF)
if(UNIX AND NOT APPLE AND NOT KOSMOS_HEADLESS_ONLY)
  set(KOSMOS_SDL_CONFIG "${CMAKE_BINARY_DIR}/third_party/SDL2/SDL_config.h.intermediate")   # written at configure time
  set(KOSMOS_SDL_WINDOWS OFF)
  foreach(f ${KOSMOS_SDL_CONFIG})
    file(STRINGS "${f}" hits REGEX "#define SDL_VIDEO_DRIVER_(X11|WAYLAND) 1")
    file(STRINGS "${f}" gl REGEX "#define SDL_VIDEO_OPENGL 1")   # desktop OpenGL (not only GLES)
    if(hits AND gl)
      set(KOSMOS_SDL_WINDOWS ON)
    endif()
  endforeach()
  if(NOT KOSMOS_SDL_WINDOWS)
    message(FATAL_ERROR "SDL2 found no X11/Wayland or desktop OpenGL development files, so Kosmos could not open a window.\n"
      "openSUSE: sudo zypper in Mesa-libGL-devel libX11-devel libXext-devel libXrandr-devel libXcursor-devel libXi-devel libXfixes-devel "
      "wayland-devel wayland-protocols-devel libxkbcommon-devel libdecor-devel Mesa-libEGL-devel libglvnd-devel\n"
      "then delete the build folder and configure again.")
  endif()
endif()

if(MSVC)
  set(KOSMOS_WARN /W3 /utf-8)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
  set(KOSMOS_WARN -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-sign-compare)
endif()

# ---- engine: everything in engine/ except main.cpp -------------------------------------------------------------
file(GLOB KOSMOS_ENGINE_SRC CONFIGURE_DEPENDS engine/*.cpp)
list(FILTER KOSMOS_ENGINE_SRC EXCLUDE REGEX ".*/engine/main\\.cpp$")
add_library(kosmos_engine SHARED ${KOSMOS_ENGINE_SRC})
target_compile_features(kosmos_engine PUBLIC cxx_std_20)
target_include_directories(kosmos_engine PUBLIC engine)
target_compile_definitions(kosmos_engine PUBLIC KOSMOS_VERSION="${KOSMOS_VERSION}")
target_compile_options(kosmos_engine PRIVATE ${KOSMOS_WARN})
# ImGui (whole), SDL2, Jolt, glad live inside the engine library ONCE: the game module uses the engine's copies (its
# own static copy of ImGui would have no context). Their headers are public, their code is private.
target_link_libraries(kosmos_engine PUBLIC kosmos_headers Threads::Threads ${CMAKE_DL_LIBS}
  PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,imgui>" glad Jolt box2d enet miniz miniupnpc kosmos_miniaudio recastnav luau luau_analysis SDL2::SDL2-static rmlui freetype rmlui_harfbuzz sheenbidi mbedtls_all)  # (parity1: rmlui_harfbuzz, sheenbidi, mbedtls_all)
target_include_directories(kosmos_engine PUBLIC
  third_party/imgui third_party/imgui/backends third_party/imgui/misc/cpp third_party/imguizmo/src third_party/glad/include
  $<TARGET_PROPERTY:SDL2::SDL2-static,INTERFACE_INCLUDE_DIRECTORIES>)
if(WIN32)
  target_link_libraries(kosmos_engine PUBLIC ws2_32 PRIVATE iphlpapi comdlg32)
endif()
if(WIN32 AND NOT MSVC)
  # <enet/enet.h> brings in windows.h, whose near/far macros break ordinary variable names: a wrapper takes them away
  file(WRITE ${CMAKE_BINARY_DIR}/win_compat/enet/enet.h
    "// generated by CMakeLists.txt (Windows): the real enet.h without windows.h's near/far macros\n#pragma once\n#include_next <enet/enet.h>\n#undef near\n#undef far\n")
  target_include_directories(kosmos_engine BEFORE PRIVATE ${CMAKE_BINARY_DIR}/win_compat)
endif()
if(MINGW)
  # a DLL exports at most 65535 names: game modules see the engine, ImGui and SDL; the other libraries stay inside
  target_link_options(kosmos_engine PRIVATE -Wl,--export-all-symbols
    "-Wl,--exclude-libs,libJolt.a:libbox2d.a:librmlui.a:libfreetype.a:libluau.a:libluau_analysis.a:librecastnav.a:libbehaviortree_cpp.a:libminiz.a:libminiupnpc.a:libenet.a:libkosmos_miniaudio.a"
    "-Wl,--exclude-libs,libgcc.a:libgcc_eh.a:libstdc++.a:libsupc++.a")   # (each module has its own C++ runtime)
endif()
target_link_libraries(kosmos_engine PRIVATE behaviortree_cpp meshoptimizer)   # gameplay kits: AI brains (engine/kit_ai.cpp)
target_include_directories(kosmos_engine SYSTEM PRIVATE third_party/httplib)   # cpp-httplib (MIT): engine/http.cpp (parity1)
target_link_libraries(kosmos_engine PRIVATE ufbx pl_mpeg)   # (polishA) FBX/OBJ import, video
target_link_libraries(kosmos_engine PRIVATE bc7enc tinyexr)   # (polishB) compressed model textures, .exr skies
if(MINGW)   # (polishA) these stay inside the engine DLL too
  target_link_options(kosmos_engine PRIVATE "-Wl,--exclude-libs,libufbx.a:libpl_mpeg.a:libmeshoptimizer.a:libbc7enc.a:libtinyexr.a")
endif()

# (parity2) Steam backend of the store (engine/store_steam.cpp): only with Valve's Steamworks SDK, which can't be
# vendored. -DKOSMOS_STEAMWORKS_SDK=<folder with public/steam and redistributable_bin>; libsteam_api is copied to bin/.
set(KOSMOS_STEAMWORKS_SDK "" CACHE PATH "Steamworks SDK folder (empty: no Steam backend; games use the local store)")
if(KOSMOS_STEAMWORKS_SDK)
  if(WIN32)
    set(_steam_lib "${KOSMOS_STEAMWORKS_SDK}/redistributable_bin/win64/steam_api64.lib")
    set(_steam_bin "${KOSMOS_STEAMWORKS_SDK}/redistributable_bin/win64/steam_api64.dll")
  elseif(APPLE)
    set(_steam_lib "${KOSMOS_STEAMWORKS_SDK}/redistributable_bin/osx/libsteam_api.dylib")
    set(_steam_bin "${_steam_lib}")
  else()
    set(_steam_lib "${KOSMOS_STEAMWORKS_SDK}/redistributable_bin/linux64/libsteam_api.so")
    set(_steam_bin "${_steam_lib}")
  endif()
  if(NOT EXISTS "${KOSMOS_STEAMWORKS_SDK}/public/steam/steam_api_flat.h" OR NOT EXISTS "${_steam_lib}")
    message(FATAL_ERROR "KOSMOS_STEAMWORKS_SDK=${KOSMOS_STEAMWORKS_SDK}: no public/steam/steam_api_flat.h or ${_steam_lib}")
  endif()
  target_include_directories(kosmos_engine SYSTEM PRIVATE "${KOSMOS_STEAMWORKS_SDK}/public")
  target_compile_definitions(kosmos_engine PRIVATE KOSMOS_STEAMWORKS=1)
  target_link_libraries(kosmos_engine PRIVATE "${_steam_lib}")
  add_custom_command(TARGET kosmos_engine POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_steam_bin}" "$<TARGET_FILE_DIR:kosmos_engine>")
  install(FILES "${_steam_bin}" DESTINATION .)
  message(STATUS "Kosmos: Steam backend ON (${KOSMOS_STEAMWORKS_SDK})")
endif()

# ---- game projects: projects/<name>/game/*.cpp -> libgame_<name>.so, hot-swapped by the editor while it runs -------
file(GLOB KOSMOS_PROJECT_DIRS LIST_DIRECTORIES true CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/projects/*")
# (polishC) projects outside the engine folder: KOSMOS_EXTRA_PROJECTS (;-separated folders), and the build folder's
# kosmos_projects.txt (one folder a line: the editor adds an external project there when it builds its game module)
set(KOSMOS_EXTRA_PROJECTS "" CACHE STRING "More project folders (outside projects/) whose game/*.cpp are built too")
set(KOSMOS_EXTERNAL_DIRS ${KOSMOS_EXTRA_PROJECTS})
if(EXISTS "${CMAKE_BINARY_DIR}/kosmos_projects.txt")
  file(STRINGS "${CMAKE_BINARY_DIR}/kosmos_projects.txt" _kosmos_listed)
  list(APPEND KOSMOS_EXTERNAL_DIRS ${_kosmos_listed})
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_BINARY_DIR}/kosmos_projects.txt")
endif()
set(KOSMOS_GAME_TARGETS "")
foreach(dir ${KOSMOS_PROJECT_DIRS} ${KOSMOS_EXTERNAL_DIRS})
  if(NOT IS_DIRECTORY "${dir}")
    continue()
  endif()
  file(GLOB_RECURSE psrc CONFIGURE_DEPENDS "${dir}/game/*.cpp")
  if(psrc)
    get_filename_component(pname "${dir}" NAME)
    if(TARGET game_${pname})   # (two projects in folders of the same name: the first one is built)
      message(WARNING "game module game_${pname} already comes from another project: ${dir} is not built")
      continue()
    endif()
    add_library(game_${pname} SHARED ${psrc})
    target_compile_options(game_${pname} PRIVATE ${KOSMOS_WARN})
    target_link_libraries(game_${pname} PRIVATE kosmos_engine)
    list(FIND KOSMOS_PROJECT_DIRS "${dir}" _kosmos_inside)
    if(_kosmos_inside GREATER -1)   # (an external project's code never stops the engine's own build)
      list(APPEND KOSMOS_GAME_TARGETS game_${pname})
    endif()
  endif()
endforeach()

# ---- the one program ------------------------------------------------------------------------------------------------
add_executable(kosmos engine/main.cpp)
target_link_libraries(kosmos PRIVATE kosmos_engine)
if(KOSMOS_GAME_TARGETS)
  add_dependencies(kosmos ${KOSMOS_GAME_TARGETS})
endif()
if(UNIX AND NOT APPLE)
  target_link_options(kosmos PRIVATE -rdynamic)   # names in crash backtraces
endif()
if(WIN32)
  # (no SDL2main: main.cpp has a plain main(); the console subsystem would open a console window for every player)
  set_target_properties(kosmos PROPERTIES WIN32_EXECUTABLE ON)
  target_sources(kosmos PRIVATE engine/kosmos.rc)   # the manifest: UTF-8 code page, DPI aware, Windows 10/11
  target_compile_definitions(kosmos PRIVATE SDL_MAIN_HANDLED)
  # the shared winpthreads runtime next to the program (and in exports)
  execute_process(COMMAND ${CMAKE_CXX_COMPILER} -print-file-name=libwinpthread-1.dll OUTPUT_VARIABLE KOSMOS_WINPTHREAD_HINT OUTPUT_STRIP_TRAILING_WHITESPACE)
  get_filename_component(KOSMOS_WINPTHREAD_HINT "${KOSMOS_WINPTHREAD_HINT}" DIRECTORY)
  find_file(KOSMOS_WINPTHREAD_DLL libwinpthread-1.dll PATHS ${KOSMOS_WINPTHREAD_HINT} /usr/${KOSMOS_MINGW_PREFIX}/sys-root/mingw/bin
    /usr/${KOSMOS_MINGW_PREFIX}/lib /usr/${KOSMOS_MINGW_PREFIX}/bin ENV PATH NO_CMAKE_FIND_ROOT_PATH)   # (openSUSE, Ubuntu, MSYS2)
  if(KOSMOS_WINPTHREAD_DLL)
    add_custom_command(TARGET kosmos POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different ${KOSMOS_WINPTHREAD_DLL} $<TARGET_FILE_DIR:kosmos>)
  endif()
endif()

if(WIN32 AND CMAKE_HOST_WIN32)   # (native Windows builds) see cmake/move_aside.cmake
  foreach(t kosmos_engine kosmos)
    add_custom_command(TARGET ${t} PRE_LINK COMMAND ${CMAKE_COMMAND} -DFILE=$<TARGET_FILE:${t}> -P ${CMAKE_SOURCE_DIR}/cmake/move_aside.cmake)
  endforeach()
endif()

# (platform) shader portability check: every variant to SPIR-V with glslang (a build tool; tools/run_tests.sh, CI)
if(TARGET kosmos_glslang)
  add_executable(kosmos_shadercheck EXCLUDE_FROM_ALL tools/shadercheck.cpp)
  target_link_libraries(kosmos_shadercheck PRIVATE kosmos_glslang kosmos_headers)
  target_compile_options(kosmos_shadercheck PRIVATE ${KOSMOS_WARN})
endif()

# install / package: the program, its libraries and the data folders next to them
install(TARGETS kosmos kosmos_engine ${KOSMOS_GAME_TARGETS} RUNTIME DESTINATION . LIBRARY DESTINATION .)
install(DIRECTORY data assets shaders projects DESTINATION .)
