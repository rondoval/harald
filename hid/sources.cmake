# SPDX-License-Identifier: MPL-2.0
#
# The HID host's portable sources: the one list that the HID service, the logic program
# and the native build all compile, so no tested code can differ from shipped code. The
# host reads service records with the core's reader (core/reader.c, core/sdp_data.c),
# which are part of the list; the report descriptor parser is the submodule's own list
# (external/hid-parser/sources.cmake: HID_PARSER_SOURCES, HID_PARSER_INCLUDE).

set(HARALD_HID_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/amiga_keys.c
    ${CMAKE_CURRENT_LIST_DIR}/cache.c
    ${CMAKE_CURRENT_LIST_DIR}/gatt.c
    ${CMAKE_CURRENT_LIST_DIR}/host.c
    ${CMAKE_CURRENT_LIST_DIR}/input.c
    ${CMAKE_CURRENT_LIST_DIR}/record.c
    ${CMAKE_CURRENT_LIST_DIR}/session.c
    ${CMAKE_CURRENT_LIST_DIR}/typing.c
    ${CMAKE_CURRENT_LIST_DIR}/../core/reader.c
    ${CMAKE_CURRENT_LIST_DIR}/../core/sdp_data.c
)
