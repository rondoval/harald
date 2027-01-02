# SPDX-License-Identifier: MPL-2.0
#
# The logic programs: the core's own sources as m68k programs for vamos (tests/README.md).
# tests/host/CMakeLists.txt builds the same programs for the development host.

emu68_logic_program(LogicCore
    SOURCES core.c ${HARALD_CORE_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

emu68_logic_program(LogicBonds
    SOURCES bonds.c ${PROJECT_SOURCE_DIR}/library/bonds.c ${PROJECT_SOURCE_DIR}/core/reader.c
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# The HID host (hid/sources.cmake) with the report descriptor parser of the submodule.
include(${PROJECT_SOURCE_DIR}/hid/sources.cmake)
include(${PROJECT_SOURCE_DIR}/external/hid-parser/sources.cmake)

emu68_logic_program(LogicHid
    SOURCES hid.c ${HARALD_HID_SOURCES} ${HID_PARSER_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR} ${HID_PARSER_INCLUDE}
    OPTIONS ${HARALD_WARNINGS})

# The audio service's remote control (audio/remote_sources.cmake).
include(${PROJECT_SOURCE_DIR}/audio/remote_sources.cmake)

emu68_logic_program(LogicRemote
    SOURCES remote.c ${HARALD_REMOTE_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# The Security Manager's arithmetic (core/aes.c, core/smp_crypto.c).
emu68_logic_program(LogicCrypto
    SOURCES crypto.c ${PROJECT_SOURCE_DIR}/core/aes.c ${PROJECT_SOURCE_DIR}/core/smp_crypto.c
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# The SBC encoder (audio/sbc.c).
include(${PROJECT_SOURCE_DIR}/audio/sources.cmake)
emu68_logic_program(LogicSbc
    SOURCES sbc.c ${HARALD_SBC_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# The audio source: stream set-up and media packets (audio/source.h).
emu68_logic_program(LogicAvdtp
    SOURCES avdtp.c ${HARALD_AUDIO_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# The player: sound to media packets (audio/player.c); it needs the SBC and the audio sources.
emu68_logic_program(LogicPlayer
    SOURCES player.c ${HARALD_PLAYER_SOURCES} ${HARALD_SBC_SOURCES} ${HARALD_AUDIO_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# The audio service's decisions (audio/service.c) with the real source, remote control and player.
# The source's and the remote control's lists both hold the core's reader.
set(LOGIC_SERVICE_SOURCES ${HARALD_SERVICE_SOURCES} ${HARALD_PLAYER_SOURCES} ${HARALD_SBC_SOURCES}
    ${HARALD_AUDIO_SOURCES} ${HARALD_REMOTE_SOURCES})
list(REMOVE_DUPLICATES LOGIC_SERVICE_SOURCES)
emu68_logic_program(LogicService
    SOURCES service.c ${LOGIC_SERVICE_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# What Harald's programs say of a device (tools/words.c).
emu68_logic_program(LogicWords
    SOURCES words.c ${PROJECT_SOURCE_DIR}/tools/words.c ${PROJECT_SOURCE_DIR}/prefs/listing.c
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# btuart.device's portable parts: the framer and the packet ring (transport/btuart/sources.cmake).
include(${PROJECT_SOURCE_DIR}/transport/btuart/sources.cmake)
emu68_logic_program(LogicTransport
    SOURCES transport.c ${HARALD_BTUART_PORTABLE_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# btuart.device's 16550 back end over a model of the UART; uart.c includes the source (transport/btuart/ns16550.c).
emu68_logic_program(LogicUart
    SOURCES uart.c
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# What btuart.device takes from the device tree (transport/btuart/board.c, bcm2712.c). It calls exec and two
# resources through bases of its own, so there is no native build of it.
emu68_logic_program(LogicBoard
    SOURCES board.c ${PROJECT_SOURCE_DIR}/transport/btuart/board.c
            ${PROJECT_SOURCE_DIR}/transport/btuart/bcm2835.c ${PROJECT_SOURCE_DIR}/transport/btuart/bcm2712.c
            ${PROJECT_SOURCE_DIR}/transport/btuart/pl011.c ${PROJECT_SOURCE_DIR}/transport/btuart/ns16550.c
    INCLUDES ${PROJECT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include
    OPTIONS ${HARALD_WARNINGS})
set_source_files_properties(${PROJECT_SOURCE_DIR}/transport/btuart/board.c
    ${PROJECT_SOURCE_DIR}/transport/btuart/bcm2835.c ${PROJECT_SOURCE_DIR}/transport/btuart/bcm2712.c PROPERTIES
    COMPILE_DEFINITIONS __NOLIBBASE__)
