# Reuse production sources and links; the test entry can run the receiver's main loop.
# MainWindow, controller, assembler, feed and ImagingSvc are all real implementations.
get_target_property(_startup_sources MC410T_Receiver SOURCES)
add_executable(mainwindow_start_integration_test
    ${_startup_sources} tests/mainwindow_start_integration_test.cpp)
foreach(_property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS LINK_LIBRARIES)
    get_target_property(_startup_value MC410T_Receiver ${_property})
    set_property(TARGET mainwindow_start_integration_test PROPERTY ${_property} "${_startup_value}")
endforeach()
target_compile_definitions(mainwindow_start_integration_test PRIVATE MAINWINDOW_START_TEST_SEAM)
set_target_properties(mainwindow_start_integration_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/startup-isolated")
add_dependencies(mainwindow_start_integration_test ImagingSvc MC410T_Receiver)
set_property(TARGET mainwindow_start_integration_test APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:ImagingSvc>")
add_custom_command(TARGET mainwindow_start_integration_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:ImagingSvc>"
        "${IMAGING_ZMQ_DIR}/bin/libzmq-v141-mt-4_3_5.dll"
        "${CMAKE_SOURCE_DIR}/libs/imaging/pa_recon_core.dll"
        "${CMAKE_SOURCE_DIR}/libs/imaging/cufft64_12.dll"
        "${RING_RECON_CUDA_BIN}/ring_recon_cuda.dll"
        "${RING_RECON_CUDA_BIN}/cudart64_12.dll"
        "${RING_RECON_CUDA_BIN}/cublas64_12.dll"
        "${RING_RECON_CUDA_BIN}/cublasLt64_12.dll"
        "${RING_RECON_CUDA_BIN}/cufft64_11.dll"
        "$<TARGET_FILE_DIR:mainwindow_start_integration_test>")

set(_startup_environment "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    # CTest and direct runs may start outside the configured Qt environment.
    # Deploy the Qt DLLs and the offscreen plugin beside the isolated executable.
    set(_startup_deploy_tool "${_qt_bin_dir}/windeployqt.exe")
    set(_startup_qtpaths "${_qt_bin_dir}/qtpaths.exe")
    if(NOT EXISTS "${_startup_deploy_tool}" OR NOT EXISTS "${_startup_qtpaths}")
        message(FATAL_ERROR "MainWindow integration tests need Qt deployment tools in ${_qt_bin_dir}")
    endif()
    add_custom_command(TARGET mainwindow_start_integration_test POST_BUILD
        COMMAND "${_startup_deploy_tool}" --qtpaths "${_startup_qtpaths}"
            --no-translations --include-plugins qoffscreen "$<TARGET_FILE:mainwindow_start_integration_test>"
        COMMENT "Deploying Qt and the offscreen platform for MainWindow tests"
        VERBATIM)
    list(APPEND _startup_environment
        "QT_PLUGIN_PATH=$<TARGET_FILE_DIR:mainwindow_start_integration_test>"
        "QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:mainwindow_start_integration_test>/platforms")
endif()

enable_testing()
add_test(NAME mainwindow_start_integration_test COMMAND mainwindow_start_integration_test)
add_test(NAME mainwindow_listener_restart_png_test COMMAND mainwindow_start_integration_test --listener-restart-png)
add_test(NAME mainwindow_operator_log_test COMMAND mainwindow_start_integration_test --operator-log)
add_test(NAME mainwindow_preview_pressure_test COMMAND mainwindow_start_integration_test --preview-pressure)
add_test(NAME mainwindow_png_shutdown_test COMMAND mainwindow_start_integration_test --png-shutdown)
set_tests_properties(mainwindow_start_integration_test mainwindow_listener_restart_png_test
    mainwindow_operator_log_test mainwindow_preview_pressure_test mainwindow_png_shutdown_test PROPERTIES
    RUN_SERIAL TRUE TIMEOUT 90 ENVIRONMENT "${_startup_environment}")
