# Cross-compile Kosmos for Windows (x86-64) from Linux with MinGW-w64 (posix thread model).
#   cmake -S . -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake && ninja -C build-win
# Run the result with Wine (tools/wine.sh) or copy build-win/bin to a Windows machine.
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(KOSMOS_MINGW_PREFIX x86_64-w64-mingw32 CACHE STRING "MinGW-w64 tool prefix")
set(CMAKE_C_COMPILER ${KOSMOS_MINGW_PREFIX}-gcc)
set(CMAKE_CXX_COMPILER ${KOSMOS_MINGW_PREFIX}-g++)
set(CMAKE_RC_COMPILER ${KOSMOS_MINGW_PREFIX}-windres)
set(CMAKE_FIND_ROOT_PATH /usr/${KOSMOS_MINGW_PREFIX} /usr/${KOSMOS_MINGW_PREFIX}/sys-root/mingw)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
# tests and tools built during configure run under Wine if one is there
find_program(KOSMOS_WINE wine)
if(KOSMOS_WINE)
  set(CMAKE_CROSSCOMPILING_EMULATOR ${KOSMOS_WINE})
endif()
