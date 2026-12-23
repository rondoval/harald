# The audio service: the AHI driver, and the service program around the portable parts
# (audio/sources.cmake, audio/remote_sources.cmake).

add_subdirectory(driver)

include(${CMAKE_CURRENT_SOURCE_DIR}/sources.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/remote_sources.cmake)

# The source's and the remote control's lists both hold the core's reader.
set(HARALD_AUDIO_SERVICE_SOURCES
    ${HARALD_SBC_SOURCES} ${HARALD_AUDIO_SOURCES} ${HARALD_REMOTE_SOURCES} ${HARALD_PLAYER_SOURCES}
    ${HARALD_SERVICE_SOURCES})
list(REMOVE_DUPLICATES HARALD_AUDIO_SERVICE_SOURCES)

add_executable(HaraldAudio main.c ${HARALD_AUDIO_SERVICE_SOURCES})
target_compile_definitions(HaraldAudio PRIVATE
    TOOL_VERSION="${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR} ${HARALD_DATE}")
target_compile_options(HaraldAudio PRIVATE -O2 ${HARALD_WARNINGS})
target_link_options(HaraldAudio PRIVATE -s)
target_include_directories(HaraldAudio PRIVATE ${PROJECT_SOURCE_DIR}
    $<TARGET_PROPERTY:Emu68Common::common,INTERFACE_INCLUDE_DIRECTORIES>)
target_link_libraries(HaraldAudio PRIVATE harald_headers)
install(TARGETS HaraldAudio RUNTIME DESTINATION DEVS/Harald/Services)
