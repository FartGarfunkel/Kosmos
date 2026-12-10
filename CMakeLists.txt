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
add_subdirectory(third_party)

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
  add_compile_definitions(NOMINMAX _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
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
  PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,imgui>" glad Jolt box2d enet miniz miniupnpc kosmos_miniaudio recastnav luau luau_analysis SDL2::SDL2-static rmlui freetype)
target_include_directories(kosmos_engine PUBLIC
  third_party/imgui third_party/imgui/backends third_party/imgui/misc/cpp third_party/imguizmo/src third_party/glad/include
  $<TARGET_PROPERTY:SDL2::SDL2-static,INTERFACE_INCLUDE_DIRECTORIES>)
if(WIN32)
  target_link_libraries(kosmos_engine PUBLIC ws2_32)
endif()
target_link_libraries(kosmos_engine PRIVATE behaviortree_cpp)   # gameplay kits: AI brains (engine/kit_ai.cpp)
target_include_directories(kosmos_engine SYSTEM PRIVATE third_party/httplib)   # cpp-httplib (MIT): engine/http.cpp (parity1)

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
set(KOSMOS_GAME_TARGETS "")
foreach(dir ${KOSMOS_PROJECT_DIRS})
  file(GLOB_RECURSE psrc CONFIGURE_DEPENDS "${dir}/game/*.cpp")
  if(psrc)
    get_filename_component(pname "${dir}" NAME)
    add_library(game_${pname} SHARED ${psrc})
    target_compile_options(game_${pname} PRIVATE ${KOSMOS_WARN})
    target_link_libraries(game_${pname} PRIVATE kosmos_engine)
    list(APPEND KOSMOS_GAME_TARGETS game_${pname})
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
  set_target_properties(kosmos PROPERTIES WIN32_EXECUTABLE ON)
  target_link_libraries(kosmos PRIVATE SDL2::SDL2main)
endif()

# install / package: the program, its libraries and the data folders next to them
install(TARGETS kosmos kosmos_engine ${KOSMOS_GAME_TARGETS} RUNTIME DESTINATION . LIBRARY DESTINATION .)
install(DIRECTORY data assets shaders projects DESTINATION .)
