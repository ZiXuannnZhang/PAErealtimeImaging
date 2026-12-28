cmake_minimum_required(VERSION 3.21)
project(PAEIICM VERSION 1.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Werror>")

# Single source of truth for version, executable filename, and Git BuildIdentity
set(PAEIICM_FIRMWARE_TARGET "PAF8 v6.8")
set(PAEIICM_OUTPUT_NAME
    "PAEIICM_v_${PROJECT_VERSION_MAJOR}_${PROJECT_VERSION_MINOR}_${PROJECT_VERSION_PATCH}")

set(PAEIICM_GIT_SHA "unknown")
set(PAEIICM_TRACKED_DIRTY false)
find_package(Git QUIET)
if(Git_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -c "safe.directory=${CMAKE_CURRENT_SOURCE_DIR}/.." rev-parse HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        RESULT_VARIABLE _git_sha_rc
        OUTPUT_VARIABLE _git_sha_out
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(_git_sha_rc EQUAL 0 AND NOT "${_git_sha_out}" STREQUAL "")
        set(PAEIICM_GIT_SHA "${_git_sha_out}")
    endif()

    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -c "safe.directory=${CMAKE_CURRENT_SOURCE_DIR}/.." status --porcelain --untracked-files=no
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        RESULT_VARIABLE _git_dirty_rc
        OUTPUT_VARIABLE _git_dirty_out
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(_git_dirty_rc EQUAL 0 AND NOT "${_git_dirty_out}" STREQUAL "")
        set(PAEIICM_TRACKED_DIRTY true)
    endif()
endif()

set(PAEIICM_APP_ICO "${CMAKE_CURRENT_SOURCE_DIR}/resources/app.ico")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/ui/VersionInfo.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/VersionInfo.h"
    @ONLY)
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/app.rc.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/app.rc"
    @ONLY)

# Pure C++17 control library (zero Qt dependency, reusable for future integration)
add_library(paf8_core STATIC
    core/FpgaConfig.cpp
    core/Paf8Protocol.cpp
    core/SerialTransport.cpp
    core/FpgaController.cpp)
target_include_directories(paf8_core PUBLIC core)
target_link_libraries(paf8_core PRIVATE kernel32 setupapi advapi32 winmm)

add_executable(paf8_core_tests tests/CoreTests.cpp)
target_link_libraries(paf8_core_tests PRIVATE paf8_core)

find_package(Qt6 6.8 REQUIRED COMPONENTS Widgets)
add_executable(PAEIICM WIN32
    ui/main.cpp
    ui/MainWindow.cpp
    ui/PortComboBox.cpp
    ui/QtBridge.cpp
    ui/ChannelTable.cpp
    ui/ConfigStore.cpp
    ui/MotorParamPanel.cpp
    ui/TimingChart.cpp
    ui/RunStatusPage.cpp
    tests/UiSelfTest.cpp
    resources/resources.qrc
    "${CMAKE_CURRENT_BINARY_DIR}/generated/app.rc")
set_target_properties(PAEIICM PROPERTIES
    AUTORCC ON
    OUTPUT_NAME "${PAEIICM_OUTPUT_NAME}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin")
target_include_directories(PAEIICM PRIVATE
    ui
    tests
    resources
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(PAEIICM PRIVATE Qt6::Widgets paf8_core)
