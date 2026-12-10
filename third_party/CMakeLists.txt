# Vendored dependencies. Everything is in the tree; a clean checkout fetches nothing.
# Versions and licences: third_party/VERSIONS.md. Everything is built PIC because the engine is a shared library.

# SDL2 (window, GL context, input, gamepads)
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST OFF CACHE BOOL "" FORCE)
set(SDL2_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
set(SDL_STATIC_PIC ON CACHE BOOL "" FORCE)
set(SDL_PIPEWIRE OFF CACHE BOOL "" FORCE)   # the vendored SDL2's pipewire code does not build against new system pipewire
add_subdirectory(SDL2 EXCLUDE_FROM_ALL)

# glad: OpenGL 4.6 core loader (generated)
add_library(glad STATIC glad/src/gl.c)
target_include_directories(glad PUBLIC glad/include)

# Dear ImGui (docking branch) + SDL2/OpenGL3 backends + ImGuizmo
set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/imgui)
add_library(imgui STATIC
  ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/imgui_demo.cpp ${IMGUI_DIR}/misc/cpp/imgui_stdlib.cpp
  ${IMGUI_DIR}/backends/imgui_impl_sdl2.cpp ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
  imguizmo/src/ImGuizmo.cpp)
target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends ${IMGUI_DIR}/misc/cpp imguizmo/src)
target_link_libraries(imgui PUBLIC SDL2::SDL2-static glad)
set_property(SOURCE ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp APPEND PROPERTY COMPILE_DEFINITIONS IMGUI_IMPL_OPENGL_LOADER_CUSTOM)
if(MSVC)
  set_property(SOURCE ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp APPEND PROPERTY COMPILE_OPTIONS "/FIglad/gl.h")
else()
  set_property(SOURCE ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp APPEND PROPERTY COMPILE_OPTIONS "-include" "glad/gl.h")
  target_compile_options(imgui PRIVATE -w)
endif()

# ENet (UDP transport for multiplayer)
add_library(enet STATIC enet/callbacks.c enet/compress.c enet/host.c enet/list.c enet/packet.c enet/peer.c enet/protocol.c enet/unix.c enet/win32.c)
target_include_directories(enet PUBLIC enet/include)
if(WIN32)
  target_link_libraries(enet PUBLIC ws2_32 winmm)
else()
  target_compile_definitions(enet PRIVATE HAS_SOCKLEN_T=1 HAS_POLL=1 HAS_FCNTL=1 HAS_MSGHDR_FLAGS=1 HAS_GETADDRINFO=1 HAS_GETNAMEINFO=1 HAS_INET_PTON=1 HAS_INET_NTOP=1)
endif()

# miniupnpc 2.3.5 (BSD-3): asks the home router to forward the host's port (UPnP IGD), engine/net_util.cpp
add_library(miniupnpc STATIC miniupnpc/src/addr_is_reserved.c miniupnpc/src/connecthostport.c miniupnpc/src/igd_desc_parse.c
  miniupnpc/src/minisoap.c miniupnpc/src/minissdpc.c miniupnpc/src/miniupnpc.c miniupnpc/src/miniwget.c miniupnpc/src/minixml.c
  miniupnpc/src/portlistingparse.c miniupnpc/src/receivedata.c miniupnpc/src/upnpcommands.c miniupnpc/src/upnpdev.c
  miniupnpc/src/upnperrors.c miniupnpc/src/upnpreplyparse.c)
# its version header (its own build generates it): a generic client name, nothing about the user or the machine
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/miniupnpc_gen/miniupnpcstrings.h "#ifndef MINIUPNPCSTRINGS_H_INCLUDED\n#define MINIUPNPCSTRINGS_H_INCLUDED\n#define OS_STRING \"Game/1.0\"\n#define MINIUPNPC_VERSION_STRING \"2.3.5\"\n#define UPNP_VERSION_MAJOR 1\n#define UPNP_VERSION_MINOR 1\n#define UPNP_VERSION_STRING \"UPnP/1.1\"\n#endif\n")
target_include_directories(miniupnpc PUBLIC miniupnpc/include PRIVATE miniupnpc/src ${CMAKE_CURRENT_BINARY_DIR}/miniupnpc_gen)
target_compile_definitions(miniupnpc PUBLIC MINIUPNP_STATICLIB)
if(WIN32)
  target_compile_definitions(miniupnpc PRIVATE _WIN32_WINNT=0x0601 MINIUPNPC_SET_SOCKET_TIMEOUT _CRT_SECURE_NO_WARNINGS _WINSOCK_DEPRECATED_NO_WARNINGS)
  target_link_libraries(miniupnpc PUBLIC ws2_32 iphlpapi)
else()
  target_compile_definitions(miniupnpc PRIVATE MINIUPNPC_SET_SOCKET_TIMEOUT MINIUPNPC_GET_SRC_ADDR _BSD_SOURCE _DEFAULT_SOURCE)
  if(NOT APPLE)
    target_compile_definitions(miniupnpc PRIVATE _XOPEN_SOURCE=600)
  endif()
  target_compile_options(miniupnpc PRIVATE -w)
endif()

# miniz (zlib-compatible compression for saves)
add_library(miniz STATIC miniz/miniz.c miniz/miniz_tdef.c miniz/miniz_tinfl.c miniz/miniz_zip.c)
target_include_directories(miniz PUBLIC miniz ${CMAKE_CURRENT_BINARY_DIR}/miniz_export)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/miniz_export/miniz_export.h "#pragma once\n#define MINIZ_EXPORT\n")
target_compile_definitions(miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES=1)

# Jolt Physics: double precision positions (planet/solar-system scale), AVX2
set(PHYSICS_REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/jolt)
set(DOUBLE_PRECISION ON)
set(USE_ASSERTS OFF)
set(GENERATE_DEBUG_SYMBOLS OFF)
set(INTERPROCEDURAL_OPTIMIZATION OFF)
set(FLOATING_POINT_EXCEPTIONS_ENABLED OFF)
set(CPP_EXCEPTIONS_ENABLED ON)
set(CPP_RTTI_ENABLED ON)
set(OBJECT_LAYER_BITS 16)
set(USE_SSE4_1 ON)
set(USE_SSE4_2 ON)
set(USE_AVX ON)
set(USE_AVX2 ON)
set(USE_AVX512 OFF)
set(USE_LZCNT ON)
set(USE_TZCNT ON)
set(USE_F16C ON)
set(USE_FMADD ON)
set(DEBUG_RENDERER_IN_DISTRIBUTION ON)   # all configs (RelWithDebInfo, our default, is not in Jolt's "debug and release" list): physics.debug
set(PROFILER_IN_DEBUG_AND_RELEASE OFF)
set(ENABLE_OBJECT_STREAM OFF)
include(${PHYSICS_REPO_ROOT}/Jolt/Jolt.cmake)
if(NOT MSVC)
  target_compile_options(Jolt PRIVATE -w)
endif()

# miniaudio (audio device + WAV/MP3/FLAC decoders) with stb_vorbis (Ogg Vorbis): the implementation in one C file
add_library(kosmos_miniaudio STATIC miniaudio/miniaudio_impl.c)
target_include_directories(kosmos_miniaudio PUBLIC miniaudio)
target_link_libraries(kosmos_miniaudio PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
if(NOT MSVC)
  target_compile_options(kosmos_miniaudio PRIVATE -w)
endif()
if(UNIX)
  target_link_libraries(kosmos_miniaudio PUBLIC m)
endif()

# FreeType 2.15.0 (FTL): font rasterising for the game UI. Its own CMake, every optional dependency off (no zlib, png...)
foreach(dep ZLIB BZIP2 PNG HARFBUZZ BROTLI)
  set(FT_DISABLE_${dep} ON CACHE BOOL "" FORCE)
endforeach()
set(SKIP_INSTALL_ALL ON CACHE BOOL "" FORCE)
add_subdirectory(freetype EXCLUDE_FROM_ALL)
if(NOT MSVC)
  target_compile_options(freetype PRIVATE -w)
endif()

# RmlUi 6.3 (MIT): player-facing UI (HTML/CSS-like .rml/.rcss documents, data bindings), engine/ui*.cpp. Core with the
# FreeType font engine, the visual debugger, and the OpenGL 3 renderer backend (patched: see VERSIONS.md).
file(GLOB RMLUI_SRC CONFIGURE_DEPENDS rmlui/Source/Core/*.cpp rmlui/Source/Core/Elements/*.cpp rmlui/Source/Core/Layout/*.cpp
  rmlui/Source/Core/FontEngineDefault/*.cpp rmlui/Source/Debugger/*.cpp)
add_library(rmlui STATIC ${RMLUI_SRC} rmlui/Backends/RmlUi_Renderer_GL3.cpp)
target_compile_features(rmlui PUBLIC cxx_std_17)
target_include_directories(rmlui SYSTEM PUBLIC rmlui/Include rmlui/Backends)
target_compile_definitions(rmlui PUBLIC RMLUI_STATIC_LIB
  PRIVATE RMLUI_FONT_ENGINE_FREETYPE RMLUI_VERSION="6.3" "RMLUI_GL3_CUSTOM_LOADER=<glad/gl.h>")
target_link_libraries(rmlui PRIVATE freetype glad)
if(NOT MSVC)
  target_compile_options(rmlui PRIVATE -w)
endif()

# header-only libraries: glm, nlohmann json, stb, miniaudio, FastNoiseLite, cgltf
add_library(kosmos_headers INTERFACE)
target_include_directories(kosmos_headers SYSTEM INTERFACE glm json stb miniaudio fastnoise cgltf)
target_compile_definitions(kosmos_headers INTERFACE GLM_ENABLE_EXPERIMENTAL GLM_FORCE_DEPTH_ZERO_TO_ONE)
