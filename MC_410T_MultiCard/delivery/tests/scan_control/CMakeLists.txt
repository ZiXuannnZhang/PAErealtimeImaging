cmake_minimum_required(VERSION 3.21)
project(ScanControlTests LANGUAGES CXX)
get_filename_component(BASE "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
set(CMAKE_CXX_STANDARD 17)
find_package(Qt6 REQUIRED COMPONENTS Core)
set(D "${BASE}/MC_410T_MultiCard/delivery")
set(P "${BASE}/PAEIICM/core")
add_subdirectory("${D}/tests/paimage_core" acquisition EXCLUDE_FROM_ALL)
add_library(host STATIC
    ${D}/src/PaimageAcquisition/AutoSaveRoundCoordinator.cpp
    ${D}/src/PaimageAcquisition/HostOutput.cpp
    ${D}/src/PaimageAcquisition/Backend.cpp
    ${D}/src/DataProcessor.cpp ${D}/include/DataProcessor.h
    ${D}/src/FrontendPreprocessor.cpp ${D}/include/FrontendPreprocessor.h
    ${D}/src/FrontendFilter.cpp ${D}/include/FrontendFilter.h
    ${D}/src/FileSaver.cpp ${D}/include/FileSaver.h
    ${D}/src/FramePublisher.cpp ${D}/include/FramePublisher.h)
set_target_properties(host PROPERTIES AUTOMOC ON)
target_compile_definitions(host PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(host PUBLIC paimage_socket Qt6::Core)
add_library(control STATIC ${P}/FpgaController.cpp ${P}/FpgaConfig.cpp
    ${P}/Paf8Protocol.cpp ${P}/SerialTransport.cpp)
target_include_directories(control PUBLIC ${P})
target_link_libraries(control PUBLIC setupapi advapi32)
add_executable(scan_control_test scan_control_test.cpp)
target_link_libraries(scan_control_test PRIVATE host control)
target_sources(host PRIVATE ${D}/src/PaimageAcquisition/ScanReport.cpp)
target_include_directories(host PRIVATE "${D}/build/mingw_debug/generated")
target_compile_definitions(host PUBLIC SCAN_CONTROL_TEST FILESAVER_TEST_SEAM)
enable_testing()
add_test(NAME scan_control_test COMMAND scan_control_test)
