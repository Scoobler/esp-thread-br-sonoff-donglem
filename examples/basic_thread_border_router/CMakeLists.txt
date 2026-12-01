# The following lines of boilerplate have to be in your project's CMakeLists
# in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.5)

# This board profile deliberately identifies untagged v3 engineering builds
# without changing Espressif's shared build system.  Tagged releases will
# replace this development designation as part of the normal release flow.
find_package(Git QUIET)
if(NOT DEFINED PROJECT_VER)
set(PROJECT_VER "v3.0.0-dev")
if(GIT_FOUND)
    execute_process(
        COMMAND ${GIT_EXECUTABLE} rev-parse --short=12 HEAD
        WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}/../..
        OUTPUT_VARIABLE DONGLE_M_SOURCE_REVISION
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE DONGLE_M_SOURCE_REVISION_RESULT)
    if(DONGLE_M_SOURCE_REVISION_RESULT EQUAL 0 AND DONGLE_M_SOURCE_REVISION)
        set(PROJECT_VER "v3.0.0-dev-g${DONGLE_M_SOURCE_REVISION}")
    endif()
endif()
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp_ot_br)
