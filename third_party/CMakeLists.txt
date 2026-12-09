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
set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE ON)
set(PROFILER_IN_DEBUG_AND_RELEASE OFF)
set(ENABLE_OBJECT_STREAM OFF)
include(${PHYSICS_REPO_ROOT}/Jolt/Jolt.cmake)
if(NOT MSVC)
  target_compile_options(Jolt PRIVATE -w)
endif()

# Recast/Detour (navigation meshes) + DetourCrowd (steering, avoidance). 64-bit poly refs: endless tiled worlds.
set(RCN_DIR ${CMAKE_CURRENT_SOURCE_DIR}/recastnavigation)
file(GLOB RCN_SRC ${RCN_DIR}/Recast/Source/*.cpp ${RCN_DIR}/Detour/Source/*.cpp ${RCN_DIR}/DetourCrowd/Source/*.cpp)
add_library(recastnav STATIC ${RCN_SRC})
target_include_directories(recastnav PUBLIC ${RCN_DIR}/Recast/Include ${RCN_DIR}/Detour/Include ${RCN_DIR}/DetourCrowd/Include)
target_compile_definitions(recastnav PUBLIC DT_POLYREF64=1)
if(NOT MSVC)
  target_compile_options(recastnav PRIVATE -w)
endif()

# header-only libraries: glm, nlohmann json, stb, miniaudio, FastNoiseLite
add_library(kosmos_headers INTERFACE)
target_include_directories(kosmos_headers SYSTEM INTERFACE glm json stb miniaudio fastnoise)
target_compile_definitions(kosmos_headers INTERFACE GLM_ENABLE_EXPERIMENTAL GLM_FORCE_DEPTH_ZERO_TO_ONE)
