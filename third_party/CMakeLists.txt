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

# meshoptimizer (model LOD generation: simplify; engine/assets_lod.cpp)
file(GLOB MESHOPT_SRC meshoptimizer/*.cpp)
add_library(meshoptimizer STATIC ${MESHOPT_SRC})
target_include_directories(meshoptimizer SYSTEM PUBLIC meshoptimizer)
set_target_properties(meshoptimizer PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(NOT MSVC)
  target_compile_options(meshoptimizer PRIVATE -w)
endif()

# bc7enc + rgbcx (model textures block-compressed: BC7, BC5, BC4; engine/assets_texcomp.cpp)
add_library(bc7enc STATIC bc7enc/bc7enc.c bc7enc/rgbcx.cpp)
target_include_directories(bc7enc SYSTEM PUBLIC bc7enc)
set_target_properties(bc7enc PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(NOT MSVC)
  target_compile_options(bc7enc PRIVATE -w -O2)
endif()

# tinyexr v1.0.9 (.exr HDRI skies; engine/render_sky.cpp), on miniz below
add_library(tinyexr STATIC tinyexr/tinyexr.cc)
target_include_directories(tinyexr SYSTEM PUBLIC tinyexr)
set_target_properties(tinyexr PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(NOT MSVC)
  target_compile_options(tinyexr PRIVATE -w -O2)
endif()

# miniz (zlib-compatible compression for saves)
add_library(miniz STATIC miniz/miniz.c miniz/miniz_tdef.c miniz/miniz_tinfl.c miniz/miniz_zip.c)
target_include_directories(miniz PUBLIC miniz ${CMAKE_CURRENT_BINARY_DIR}/miniz_export)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/miniz_export/miniz_export.h "#pragma once\n#define MINIZ_EXPORT\n")
target_compile_definitions(miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES=1)
target_link_libraries(tinyexr PRIVATE miniz)   # (tinyexr above)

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

# Box2D v3.2.0 (MIT): 2D physics (engine/twod_physics.cpp; no Box2D types outside it)
file(GLOB BOX2D_SRC CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/box2d/src/*.c)
add_library(box2d STATIC ${BOX2D_SRC})
target_include_directories(box2d PUBLIC box2d/include PRIVATE box2d/src)
set_target_properties(box2d PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED YES C_EXTENSIONS YES C_VISIBILITY_PRESET hidden)
if(NOT MSVC)
  target_compile_options(box2d PRIVATE -w -ffp-contract=off)
endif()
if(UNIX AND NOT APPLE)
  target_link_libraries(box2d PUBLIC m)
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

# (parity1) HarfBuzz 15.2.0 (MIT): text shaping for the game UI (complex scripts, right-to-left); amalgamated, with FreeType.
add_library(harfbuzz STATIC harfbuzz/src/harfbuzz.cc)
target_include_directories(harfbuzz SYSTEM PUBLIC harfbuzz/src)
target_compile_definitions(harfbuzz PRIVATE HAVE_FREETYPE=1)
target_link_libraries(harfbuzz PRIVATE freetype)
# (parity1) SheenBidi 3.1.0 (Apache-2.0): the Unicode bidirectional algorithm (mixed left-to-right / right-to-left lines)
add_library(sheenbidi STATIC sheenbidi/Source/SheenBidi.c)
target_include_directories(sheenbidi SYSTEM PUBLIC sheenbidi/Headers PRIVATE sheenbidi/Source)
target_compile_definitions(sheenbidi PRIVATE SB_CONFIG_UNITY)
# (parity1) RmlUi's HarfBuzz font engine (RmlUi 6.3 Samples/basic/harfbuzz, MIT; patched: bidi runs, see VERSIONS.md)
file(GLOB RMLUI_HB_SRC CONFIGURE_DEPENDS rmlui_harfbuzz/*.cpp)
add_library(rmlui_harfbuzz STATIC ${RMLUI_HB_SRC})
target_include_directories(rmlui_harfbuzz SYSTEM PUBLIC rmlui_harfbuzz rmlui/Source/Core)   # (its headers use RmlUi internals)
target_compile_definitions(rmlui_harfbuzz PRIVATE RMLUI_FONT_ENGINE_FREETYPE)
target_link_libraries(rmlui_harfbuzz PUBLIC rmlui PRIVATE harfbuzz sheenbidi freetype)
if(NOT MSVC)
  foreach(t harfbuzz sheenbidi rmlui_harfbuzz)
    target_compile_options(${t} PRIVATE -w)
  endforeach()
endif()
# (parity1) Mbed TLS 3.6.8 LTS (Apache-2.0): HTTPS for engine/http.cpp (cpp-httplib's mbedTLS backend)
file(GLOB MBEDTLS_SRC mbedtls/library/*.c)
add_library(mbedtls_all STATIC ${MBEDTLS_SRC})
target_include_directories(mbedtls_all SYSTEM PUBLIC mbedtls/include mbedtls)
target_compile_definitions(mbedtls_all PUBLIC "MBEDTLS_USER_CONFIG_FILE=\"kosmos_mbedtls_config.h\"")
find_package(Threads REQUIRED)
target_link_libraries(mbedtls_all PUBLIC Threads::Threads)
if(WIN32)
  target_link_libraries(mbedtls_all PUBLIC bcrypt crypt32)
endif()
if(NOT MSVC)
  target_compile_options(mbedtls_all PRIVATE -w)
endif()

# header-only libraries: glm, nlohmann json, stb, miniaudio, FastNoiseLite, cgltf
# Recast/Detour (navigation meshes) + DetourCrowd (steering, avoidance). 64-bit poly refs: endless tiled worlds.
set(RCN_DIR ${CMAKE_CURRENT_SOURCE_DIR}/recastnavigation)
file(GLOB RCN_SRC ${RCN_DIR}/Recast/Source/*.cpp ${RCN_DIR}/Detour/Source/*.cpp ${RCN_DIR}/DetourCrowd/Source/*.cpp)
add_library(recastnav STATIC ${RCN_SRC})
target_include_directories(recastnav PUBLIC ${RCN_DIR}/Recast/Include ${RCN_DIR}/Detour/Include ${RCN_DIR}/DetourCrowd/Include)
target_compile_definitions(recastnav PUBLIC DT_POLYREF64=1)
if(NOT MSVC)
  target_compile_options(recastnav PRIVATE -w)
endif()

# ufbx 0.24 (MIT / public domain; FBX and OBJ import, engine/import_fbx.cpp), pl_mpeg (MIT; MPEG-1 video + MP2
# audio, engine/video.cpp). (meshoptimizer above also decodes EXT_meshopt_compression in glTF.)
add_library(ufbx STATIC ufbx/ufbx.c)
target_include_directories(ufbx PUBLIC ufbx)
add_library(pl_mpeg STATIC pl_mpeg/pl_mpeg_impl.c)
target_include_directories(pl_mpeg PUBLIC pl_mpeg)
if(NOT MSVC)
  target_compile_options(ufbx PRIVATE -w)
  target_compile_options(pl_mpeg PRIVATE -w)
endif()

# header-only libraries: glm, nlohmann json, stb, miniaudio, FastNoiseLite
add_library(kosmos_headers INTERFACE)
target_include_directories(kosmos_headers SYSTEM INTERFACE glm json stb miniaudio fastnoise cgltf)
target_compile_definitions(kosmos_headers INTERFACE GLM_ENABLE_EXPERIMENTAL GLM_FORCE_DEPTH_ZERO_TO_ONE)

# Luau 0.749 (MIT; scripting, engine/script*.cpp): parser + compiler + VM, no type checker, no native codegen.
# Vectors are double precision (LUA_VECTOR_DOUBLE) like every transform in Kosmos. C++ exceptions carry script errors.
file(GLOB LUAU_SRC luau/Common/src/*.cpp luau/Ast/src/*.cpp luau/Bytecode/src/*.cpp luau/Compiler/src/*.cpp luau/VM/src/*.cpp)
add_library(luau STATIC ${LUAU_SRC})
target_compile_features(luau PUBLIC cxx_std_17)
target_include_directories(luau PUBLIC luau/Common/include luau/Ast/include luau/Bytecode/include luau/Compiler/include luau/VM/include)
target_compile_definitions(luau PUBLIC LUA_VECTOR_DOUBLE=1)
if(NOT MSVC)
  target_compile_options(luau PRIVATE -w -fno-math-errno)
endif()
# Luau.Analysis + Luau.Config (the same release, 0.749): type checking scripts against the engine's API definitions
# (engine/script_types.cpp). Optimised in every build type (the checker is large and only ever debugged upstream).
file(GLOB LUAU_ANALYSIS_SRC luau/Analysis/src/*.cpp luau/Config/src/*.cpp)
add_library(luau_analysis STATIC ${LUAU_ANALYSIS_SRC})
target_compile_features(luau_analysis PUBLIC cxx_std_17)
target_include_directories(luau_analysis PUBLIC luau/Analysis/include luau/Config/include)
target_link_libraries(luau_analysis PUBLIC luau)
if(NOT MSVC)
  target_compile_options(luau_analysis PRIVATE -w -O2 -g0)
endif()

# BehaviorTree.CPP 4.11.1 (MIT): behaviour trees for AI brains (engine/kit_ai.cpp). Library only: no Groot2/ZeroMQ
# publisher, SQLite, flatbuffers or minitrace loggers. Uses Kosmos's nlohmann json (BTCPP_SYSTEM_JSON); tinyxml2 (zlib)
# and minicoro (MIT-0 / public domain) come with it in 3rdparty/.
set(BTCPP_DIR ${CMAKE_CURRENT_SOURCE_DIR}/behaviortree_cpp)
file(GLOB BTCPP_SRC ${BTCPP_DIR}/src/*.cpp ${BTCPP_DIR}/src/actions/*.cpp ${BTCPP_DIR}/src/decorators/*.cpp
  ${BTCPP_DIR}/src/controls/*.cpp ${BTCPP_DIR}/src/loggers/*.cpp)
list(FILTER BTCPP_SRC EXCLUDE REGEX ".*/shared_library_(UNIX|WIN)\\.cpp$")
if(WIN32)
  list(APPEND BTCPP_SRC ${BTCPP_DIR}/src/shared_library_WIN.cpp)
else()
  list(APPEND BTCPP_SRC ${BTCPP_DIR}/src/shared_library_UNIX.cpp)
endif()
file(READ "${BTCPP_DIR}/src/btcpp4_schematron.sch" BTCPP_SCHEMATRON_TEMPLATE)
configure_file("${BTCPP_DIR}/src/schematron_template.h.in" "${CMAKE_CURRENT_BINARY_DIR}/btcpp_generated/schematron_template.gen.h" @ONLY)
add_library(behaviortree_cpp STATIC ${BTCPP_SRC} ${BTCPP_DIR}/3rdparty/tinyxml2/tinyxml2.cpp)
if(WIN32 AND CMAKE_HOST_UNIX)   # (platform) cross builds: its <Windows.h> is windows.h in MinGW's case-sensitive headers
  file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/win_case/Windows.h "#include <windows.h>\n")
  target_include_directories(behaviortree_cpp PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/win_case)
endif()
target_compile_features(behaviortree_cpp PUBLIC cxx_std_17)
target_include_directories(behaviortree_cpp SYSTEM PUBLIC ${BTCPP_DIR}/include)
target_include_directories(behaviortree_cpp PRIVATE ${BTCPP_DIR}/3rdparty/tinyxml2 ${BTCPP_DIR}/3rdparty/minicoro ${CMAKE_CURRENT_BINARY_DIR}/btcpp_generated)
target_compile_definitions(behaviortree_cpp PUBLIC BTCPP_SYSTEM_JSON BTCPP_LIBRARY_VERSION="4.11.1")
target_link_libraries(behaviortree_cpp PUBLIC kosmos_headers PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
if(NOT MSVC)
  target_compile_options(behaviortree_cpp PRIVATE -w)
endif()

# glslang 16.7.0 (BSD-3-Clause / BSD-2 / MIT / Apache-2.0, LICENSE.txt; the Bison-generated parser carries the Bison
# exception): a BUILD TOOL only, never linked into the engine. tools/shadercheck.cpp compiles every shader variant to
# SPIR-V under Vulkan rules (tools/run_tests.sh, CI). GLSL front end + SPIR-V back end; no HLSL, no optimizer.
# Built on demand (EXCLUDE_FROM_ALL): ninja -C build kosmos_shadercheck
if(NOT CMAKE_CROSSCOMPILING)
  set(GLSLANG_DIR ${CMAKE_CURRENT_SOURCE_DIR}/glslang)
  file(GLOB GLSLANG_SRC ${GLSLANG_DIR}/glslang/MachineIndependent/*.cpp ${GLSLANG_DIR}/glslang/MachineIndependent/preprocessor/*.cpp
    ${GLSLANG_DIR}/glslang/GenericCodeGen/*.cpp ${GLSLANG_DIR}/SPIRV/*.cpp ${GLSLANG_DIR}/glslang/ResourceLimits/ResourceLimits.cpp)
  if(WIN32)
    list(APPEND GLSLANG_SRC ${GLSLANG_DIR}/glslang/OSDependent/Windows/ossource.cpp)
  else()
    list(APPEND GLSLANG_SRC ${GLSLANG_DIR}/glslang/OSDependent/Unix/ossource.cpp)
  endif()
  add_library(kosmos_glslang STATIC EXCLUDE_FROM_ALL ${GLSLANG_SRC})
  file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/glslang_gen/glslang/build_info.h "#pragma once\n#define GLSLANG_VERSION_MAJOR 16\n#define GLSLANG_VERSION_MINOR 7\n#define GLSLANG_VERSION_PATCH 0\n#define GLSLANG_VERSION_FLAVOR \"\"\n")
  target_include_directories(kosmos_glslang PUBLIC ${GLSLANG_DIR} ${CMAKE_CURRENT_BINARY_DIR}/glslang_gen)
  target_compile_features(kosmos_glslang PUBLIC cxx_std_17)
  target_link_libraries(kosmos_glslang PUBLIC Threads::Threads)
  if(NOT MSVC)
    target_compile_options(kosmos_glslang PRIVATE -w)
  endif()
endif()
