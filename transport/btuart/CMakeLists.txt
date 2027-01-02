# SPDX-License-Identifier: MPL-2.0
#
# btuart.device: the HCI transport for the wireless controller on a board's UART
# (DEVS:Harald/Transports).

include(sources.cmake)

add_executable(btuart_device
    device.c
    unit.c
    stream.c
    request.c
    board.c
    bcm2835.c
    bcm2712.c
    pl011.c
    ns16550.c
    ${HARALD_BTUART_PORTABLE_SOURCES}
)
target_compile_definitions(btuart_device PRIVATE
    __NOLIBBASE__
    LIBRARY_NAME="btuart.device"
    LIBRARY_IDSTRING="$VER: btuart.device ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR} ${HARALD_DATE}"
)
target_compile_options(btuart_device PRIVATE ${HARALD_MODULE_COMPILE_OPTIONS})
target_link_options(btuart_device PRIVATE ${HARALD_MODULE_LINK_OPTIONS})
target_include_directories(btuart_device PRIVATE ${PROJECT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(btuart_device PRIVATE Emu68Common::common gcc)

# Layout contract (do-not-execute stub at offset 0, RT_ENDSKIP, no writable sections).
emu68_module_layout(btuart_device)

# The interrupt server answers with the Z flag: checked in the linked module.
emu68_isr_z_check(btuart_device SERVERS btuart_interrupt)

set_target_properties(btuart_device PROPERTIES
    OUTPUT_NAME btuart
    SUFFIX ".device"
)
install(TARGETS btuart_device RUNTIME DESTINATION DEVS/Harald/Transports)
