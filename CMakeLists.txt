cmake_minimum_required(VERSION 3.14)
project(harald VERSION 0.2 LANGUAGES C)
# The one version of the repository: every binary reports it. Bump it here only.

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_CURRENT_SOURCE_DIR}/install" CACHE PATH "Install path" FORCE)
endif()

# HARALD_BUILD_STAMP marks a local (non-release) build: build.sh sets it and it rides at
# the end of every $VER cookie. Empty means release.
set(HARALD_BUILD_STAMP "" CACHE STRING "Local-build marker (build.sh sets it); empty = release")
string(TIMESTAMP HARALD_DATE "(%d.%m.%Y)")
if(HARALD_BUILD_STAMP)
    string(APPEND HARALD_DATE " ${HARALD_BUILD_STAMP}")
endif()

add_compile_definitions(
    HARALD_VERSION=${PROJECT_VERSION_MAJOR}
    HARALD_REVISION=${PROJECT_VERSION_MINOR}
    HARALD_DATE="${HARALD_DATE}"
)

# Dependencies: emu68-common (the module layout contract, the SFD generator, the test
# harness: Emu68Common::kv, Emu68Common::logic, emu68test). scripts/docker-build.sh mounts
# the prefix that holds it.
find_package(Emu68Common 2.9 CONFIG REQUIRED) # 2.9: DT_IsCompatible(); 2.5: byteorder.h right on either byte order

# Every build of the code is gnu23 (enum types with a fixed underlying type).
set(CMAKE_C_STANDARD 23)
set(CMAKE_C_EXTENSIONS ON)

# The core's source list and the warning set (core/sources.cmake).
include(core/sources.cmake)

# The debug log: EMU68_DEBUG_BACKEND (pistorm, serial, off) and EMU68_TIER, see emu68-common.
emu68_debug_definitions()

# Code generation of the freestanding binaries. CPU and FPU flags come from
# cmake/toolchain.cmake (M68K_CPU, M68K_FPU) and must not be repeated here.
set(HARALD_MODULE_COMPILE_OPTIONS
    -O2
    -ffreestanding
    ${HARALD_WARNINGS}
)
set(HARALD_MODULE_LINK_OPTIONS
    -nostdlib
    -nostartfiles
    -s
)

# The MUI SDK's include directory, for the Prefs program (scripts/docker-build.sh passes it).
# Empty or without libraries/mui.h: the Prefs program is left out.
set(HARALD_MUI_SDK "" CACHE PATH "MUI SDK include directory; empty = no Prefs program")

add_subdirectory(library)
add_subdirectory(transport/btuart)
add_subdirectory(tools)
add_subdirectory(hid)
add_subdirectory(audio)
add_subdirectory(agent)
add_subdirectory(prefs)
add_subdirectory(tests)
