# SPDX-License-Identifier: MPL-2.0
#
# The native build of the logic programs (tests/README.md): the core and the programs of
# tests/logic for the development host, with the host's sanitizers. tests/run.sh builds it
# into tests/.host. The harness's grammar and step loop are compiled from the submodule;
# its fake exec is left out, as the core makes no operating-system calls, and debugline.c stands
# in for Emu68's debug log.

cmake_minimum_required(VERSION 3.14)
project(harald_host LANGUAGES C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_EXTENSIONS ON)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(EMU68 ${ROOT}/external/emu68-common)
include(${ROOT}/core/sources.cmake)
include(${ROOT}/hid/sources.cmake)
include(${ROOT}/external/hid-parser/sources.cmake)
include(${ROOT}/audio/remote_sources.cmake)

set(SANITIZE -fsanitize=address,undefined -fno-sanitize-recover=undefined)
include_directories(${ROOT} ${ROOT}/host/include ${EMU68}/include ${EMU68}/testing/include)

add_library(harness OBJECT ${EMU68}/testing/src/kv.c ${EMU68}/testing/src/steps.c debugline.c)
target_compile_options(harness PRIVATE -O1 -g -ffunction-sections)

add_executable(LogicCore ${ROOT}/tests/logic/core.c ${HARALD_CORE_SOURCES} $<TARGET_OBJECTS:harness>)
target_compile_options(LogicCore PRIVATE -O1 -g ${SANITIZE} ${HARALD_WARNINGS})
target_link_options(LogicCore PRIVATE ${SANITIZE} -Wl,--gc-sections)

add_executable(LogicBonds ${ROOT}/tests/logic/bonds.c ${ROOT}/library/bonds.c ${ROOT}/core/reader.c
               $<TARGET_OBJECTS:harness>)
target_compile_options(LogicBonds PRIVATE -O1 -g ${SANITIZE} ${HARALD_WARNINGS})
target_link_options(LogicBonds PRIVATE ${SANITIZE} -Wl,--gc-sections)

add_executable(LogicHid ${ROOT}/tests/logic/hid.c ${HARALD_HID_SOURCES} ${HID_PARSER_SOURCES}
               $<TARGET_OBJECTS:harness>)
target_include_directories(LogicHid PRIVATE ${HID_PARSER_INCLUDE})
target_compile_options(LogicHid PRIVATE -O1 -g ${SANITIZE} ${HARALD_WARNINGS})
target_link_options(LogicHid PRIVATE ${SANITIZE} -Wl,--gc-sections)

add_executable(LogicRemote ${ROOT}/tests/logic/remote.c ${HARALD_REMOTE_SOURCES} $<TARGET_OBJECTS:harness>)
target_compile_options(LogicRemote PRIVATE -O1 -g ${SANITIZE} ${HARALD_WARNINGS})
target_link_options(LogicRemote PRIVATE ${SANITIZE} -Wl,--gc-sections)

add_executable(LogicCrypto ${ROOT}/tests/logic/crypto.c ${ROOT}/core/aes.c ${ROOT}/core/smp_crypto.c
               $<TARGET_OBJECTS:harness>)
target_compile_options(LogicCrypto PRIVATE -O1 -g ${SANITIZE} ${HARALD_WARNINGS})
target_link_options(LogicCrypto PRIVATE ${SANITIZE} -Wl,--gc-sections)

include(${ROOT}/audio/sources.cmake)
add_executable(LogicSbc ${ROOT}/tests/logic/sbc.c ${HARALD_SBC_SOURCES} $<TARGET_OBJECTS:harness>)
target_compile_options(LogicSbc PRIVATE -O1 -g ${SANITIZE} ${HARALD_WARNINGS})
target_link_options(LogicSbc PRIVATE ${SANITIZE} -Wl,--gc-sections)

add_executable(LogicAvdtp ${ROOT}/tests/logic/avdtp.c ${HARALD_AUDIO_SOURCES} $<TARGET_OBJECTS:harness>)
target_compile_options(LogicAvdtp PRIVATE -O1 -g ${SANITIZE} ${HARALD_WARNINGS})
target_link_options(LogicAvdtp PRIVATE ${SANITIZE} -Wl,--gc-sections)

add_executable(LogicPlayer ${ROOT}/tests/logic/player.c ${HARALD_PLAYER_SOURCES} ${HARALD_SBC_SOURCES}
               ${HARALD_AUDIO_SOURCES} $<TARGET_OBJECTS:harness>)
target_compile_options(LogicPlayer PRIVATE -O1 -g ${SANITIZE} ${HARALD_WARNINGS})
target_link_options(LogicPlayer PRIVATE ${SANITIZE} -Wl,--gc-sections)

# The source's and the remote control's lists both hold the core's reader.
set(LOGIC_SERVICE_SOURCES ${HARALD_SERVICE_SOURCES} ${HARALD_PLAYER_SOURCES} ${HARALD_SBC_SOURCES}
    ${HARALD_AUDIO_SOURCES} ${HARALD_REMOTE_SOURCES})
list(REMOVE_DUPLICATES LOGIC_SERVICE_SOURCES)
add_executable(LogicService ${ROOT}/tests/logic/service.c ${LOGIC_SERVICE_SOURCES} $<TARGET_OBJECTS:harness>)
target_compile_options(LogicService PRIVATE -O1 -g ${SANITIZE} ${HARALD_WARNINGS})
target_link_options(LogicService PRIVATE ${SANITIZE} -Wl,--gc-sections)

add_executable(LogicWords ${ROOT}/tests/logic/words.c ${ROOT}/tools/words.c ${ROOT}/prefs/listing.c $<TARGET_OBJECTS:harness>)
target_compile_options(LogicWords PRIVATE -O1 -g ${SANITIZE} ${HARALD_WARNINGS})
target_link_options(LogicWords PRIVATE ${SANITIZE} -Wl,--gc-sections)

include(${ROOT}/transport/btuart/sources.cmake)
add_executable(LogicTransport ${ROOT}/tests/logic/transport.c ${HARALD_BTUART_PORTABLE_SOURCES}
               $<TARGET_OBJECTS:harness>)
target_compile_options(LogicTransport PRIVATE -O1 -g ${SANITIZE} ${HARALD_WARNINGS})
target_link_options(LogicTransport PRIVATE ${SANITIZE} -Wl,--gc-sections)
