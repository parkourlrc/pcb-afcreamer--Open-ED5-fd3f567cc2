# The following lines of boilerplate have to be in your project's CMakeLists
# in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

list(PREPEND SDKCONFIG_DEFAULTS "sdkconfig.defaults")

set(COMPONENTS main)

# Embed the same version string that main/door_entry.h reports over Zigbee, with
# the git revision appended for traceability. Without this, PROJECT_VER defaults
# to `git describe` output alone -- a bare commit hash, which does not order and
# so cannot drive an OTA "is this image newer?" comparison.
execute_process(
    COMMAND git describe --tags --always --dirty
    WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
    OUTPUT_VARIABLE DOOR_ENTRY_GIT_REV
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)

# Single source of truth: parse the version out of the header rather than
# repeating it here, so the two cannot drift.
#
# file(READ) at configure time creates no build dependency, so without this the
# embedded PROJECT_VER (and the git revision above) go stale after a
# source-only rebuild -- the banner then reports a version and commit that are
# not what is running, which is exactly the wrong thing to be wrong about on a
# board you update over the air.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             ${CMAKE_CURRENT_LIST_DIR}/main/door_entry.h)

file(READ ${CMAKE_CURRENT_LIST_DIR}/main/door_entry.h _door_entry_h)
string(REGEX MATCH "#define FW_VERSION_STR[ \t]+\"([0-9]+\\.[0-9]+\\.[0-9]+)\"" _m "${_door_entry_h}")
set(DOOR_ENTRY_VERSION ${CMAKE_MATCH_1})
if(NOT DOOR_ENTRY_VERSION)
    message(FATAL_ERROR "Could not parse FW_VERSION_STR from main/door_entry.h")
endif()

if(DOOR_ENTRY_GIT_REV)
    set(PROJECT_VER "${DOOR_ENTRY_VERSION}+${DOOR_ENTRY_GIT_REV}")
else()
    set(PROJECT_VER "${DOOR_ENTRY_VERSION}")
endif()

project(door_entry)
