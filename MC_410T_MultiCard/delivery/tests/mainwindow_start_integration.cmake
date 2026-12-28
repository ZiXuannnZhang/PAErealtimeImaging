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
if(MINGW)
    target_link_options(mainwindow_start_integration_test PRIVATE -Wl,--strip-debug)
endif()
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
    # Stage the configured Qt kit for direct and CTest launches.
    if(NOT TARGET Qt6::QOffscreenIntegrationPlugin OR NOT TARGET Qt6::QWindowsIntegrationPlugin)
        message(FATAL_ERROR "MainWindow integration tests need the Qt offscreen and Windows platform plugins")
    endif()
    set(_startup_mingw_runtime)
    if(MINGW)
        get_filename_component(_startup_compiler_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
        set(_startup_mingw_runtime
            "${_startup_compiler_bin}/libgcc_s_seh-1.dll"
            "${_startup_compiler_bin}/libstdc++-6.dll"
            "${_startup_compiler_bin}/libwinpthread-1.dll")
    endif()
    set(_startup_qt_conf "${CMAKE_CURRENT_BINARY_DIR}/mainwindow-start-qt.conf")
    file(GENERATE OUTPUT "${_startup_qt_conf}" CONTENT "[Paths]\nPlugins=.\n")
    add_custom_command(TARGET mainwindow_start_integration_test POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_RUNTIME_DLLS:mainwindow_start_integration_test>" ${_startup_mingw_runtime}
            "$<TARGET_FILE_DIR:mainwindow_start_integration_test>"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:mainwindow_start_integration_test>/platforms"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:Qt6::QOffscreenIntegrationPlugin>" "$<TARGET_FILE:Qt6::QWindowsIntegrationPlugin>"
            "$<TARGET_FILE_DIR:mainwindow_start_integration_test>/platforms"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_startup_qt_conf}"
            "$<TARGET_FILE_DIR:mainwindow_start_integration_test>/qt.conf"
        COMMENT "Deploying Qt and the offscreen platform for MainWindow tests"
        COMMAND_EXPAND_LISTS VERBATIM)
    list(APPEND _startup_environment
        "QT_PLUGIN_PATH=$<TARGET_FILE_DIR:mainwindow_start_integration_test>"
        "QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:mainwindow_start_integration_test>/platforms")
endif()

enable_testing()
add_test(NAME v4_ui_skew COMMAND mainwindow_start_integration_test --raw-session-replay --two-cards --v4-skew)
add_test(NAME v4_ui_scan_change COMMAND mainwindow_start_integration_test --raw-session-replay --two-cards --gate-raw --scan-board --scan-change)
set_tests_properties(v4_ui_skew v4_ui_scan_change PROPERTIES RUN_SERIAL TRUE TIMEOUT 120 ENVIRONMENT "${_startup_environment}")
add_test(NAME mainwindow_measurement_gate_test COMMAND mainwindow_start_integration_test --measurement-gate)
set_tests_properties(mainwindow_measurement_gate_test PROPERTIES
    RUN_SERIAL TRUE TIMEOUT 90 ENVIRONMENT "${_startup_environment}")
foreach(_phase IN ITEMS gate-pre gate-post)
    add_test(NAME mainwindow_measurement_${_phase} COMMAND mainwindow_start_integration_test --raw-session-replay --image-end ${_phase})
    set_tests_properties(mainwindow_measurement_${_phase} PROPERTIES
        RUN_SERIAL TRUE TIMEOUT 90 ENVIRONMENT "${_startup_environment}")
endforeach()
# Both save modes use two real loopback cards and deliberately block the
# production writer at rollover; each fixture verifies every expected byte.
foreach(_mode IN ITEMS auto manual)
    if(_mode STREQUAL "manual")
        set(_gate_mode --manual-save)
    else()
        unset(_gate_mode)
    endif()
    foreach(_scenario IN ITEMS count timeout partial)
        if(_scenario STREQUAL "timeout")
            set(_gate_scenario --timeout)
        elseif(_scenario STREQUAL "partial")
            set(_gate_scenario --missing-packet)
        else()
            unset(_gate_scenario)
        endif()
        add_test(NAME mainwindow_raw_gate_${_mode}_${_scenario}
            COMMAND mainwindow_start_integration_test --raw-session-replay --gate-raw --two-cards ${_gate_mode} ${_gate_scenario})
        set_tests_properties(mainwindow_raw_gate_${_mode}_${_scenario} PROPERTIES
            RUN_SERIAL TRUE TIMEOUT 90 ENVIRONMENT "${_startup_environment}")
    endforeach()
endforeach()
add_test(NAME mainwindow_imaging_toggle_editor_test COMMAND mainwindow_start_integration_test --imaging-toggle-editor)
set_tests_properties(mainwindow_imaging_toggle_editor_test PROPERTIES
    RUN_SERIAL TRUE TIMEOUT 90 ENVIRONMENT "${_startup_environment}")
add_test(NAME fpga_mainwindow_integration_test COMMAND mainwindow_start_integration_test --fpga)
add_test(NAME fpga_mainwindow_integration_test_125 COMMAND mainwindow_start_integration_test --fpga)
set_tests_properties(fpga_mainwindow_integration_test PROPERTIES RUN_SERIAL TRUE TIMEOUT 180
    ENVIRONMENT "${_startup_environment};QT_SCALE_FACTOR=1;FPGA_SHOTS=${CMAKE_BINARY_DIR}/fpga-shots-100")
set_tests_properties(fpga_mainwindow_integration_test_125 PROPERTIES RUN_SERIAL TRUE TIMEOUT 180
    ENVIRONMENT "${_startup_environment};QT_SCALE_FACTOR=1.25;FPGA_SHOTS=${CMAKE_BINARY_DIR}/fpga-shots-125")
add_test(NAME scan_return COMMAND mainwindow_start_integration_test --scan-return)
set_tests_properties(scan_return PROPERTIES RUN_SERIAL TRUE TIMEOUT 120 ENVIRONMENT "${_startup_environment}")
add_test(NAME mainwindow_start_integration_test COMMAND mainwindow_start_integration_test)
add_test(NAME mainwindow_ring_field_input_test COMMAND mainwindow_start_integration_test --ring-field --cancel-draft)
add_test(NAME mainwindow_ring_cancel_imaging_first_test COMMAND mainwindow_start_integration_test
    --ring-field --imaging-first --cancel-draft)
add_test(NAME mainwindow_raw_start_independent_test COMMAND mainwindow_start_integration_test --raw-start-independent)
add_test(NAME mainwindow_ring_pending_mask_test COMMAND mainwindow_start_integration_test --ring-field --pending)
add_test(NAME mainwindow_listener_restart_png_test COMMAND mainwindow_start_integration_test --listener-restart-png)
add_test(NAME mainwindow_operator_log_test COMMAND mainwindow_start_integration_test --operator-log)
add_test(NAME mainwindow_video_late_terminal_test COMMAND mainwindow_start_integration_test --video-late-terminal)
add_test(NAME mainwindow_preview_pressure_test COMMAND mainwindow_start_integration_test --preview-pressure)
add_test(NAME mainwindow_png_shutdown_test COMMAND mainwindow_start_integration_test --png-shutdown)
foreach(_stage pre listen pending running image-fail retry rebuild)
    set(_mode "")
    if(_stage MATCHES "^(pre|listen|image-fail)$")
        set(_mode --timeout)
    endif()
    add_test(NAME mainwindow_policy_${_stage} COMMAND mainwindow_start_integration_test
        --raw-session-replay --apply-at ${_stage} --two-cards --controls 1 ${_mode})
    set_tests_properties(mainwindow_policy_${_stage} PROPERTIES
        RUN_SERIAL TRUE TIMEOUT 90 ENVIRONMENT "${_startup_environment}")
endforeach()
foreach(_hot count reverse control empty idle unbounded)
    set(_k 1)
    if(_hot STREQUAL "reverse")
        set(_k 0)
    elseif(_hot STREQUAL "control")
        set(_k 3)
    endif()
    add_test(NAME mainwindow_round_adopt_${_hot} COMMAND mainwindow_start_integration_test
        --raw-session-replay --hot ${_hot} --two-cards --controls ${_k})
    set_tests_properties(mainwindow_round_adopt_${_hot} PROPERTIES
        RUN_SERIAL TRUE TIMEOUT 90 ENVIRONMENT "${_startup_environment}")
endforeach()
foreach(_end overlap-revisions overlap-minus overlap-exact overlap-plus count stop wait exact long over under short gap late-stop late-timeout late-video change video-off overrun-race)
    add_test(NAME mainwindow_image_end_${_end} COMMAND mainwindow_start_integration_test
        --raw-session-replay --image-end ${_end})
    set_tests_properties(mainwindow_image_end_${_end} PROPERTIES
        RUN_SERIAL TRUE TIMEOUT 90 ENVIRONMENT "${_startup_environment}")
endforeach()
add_test(NAME mainwindow_raw_count_replay_test COMMAND mainwindow_start_integration_test
    --raw-session-replay --controls 0 --rapid)
add_test(NAME mainwindow_raw_timeout_replay_test COMMAND mainwindow_start_integration_test
    --raw-session-replay --timeout --two-cards --controls 3 --missing-packet)
add_test(NAME mainwindow_raw_image_switch_test COMMAND mainwindow_start_integration_test
    --raw-session-replay --two-cards --controls 1 --switch-image --rapid)
add_test(NAME mainwindow_raw_image_independent_limit_test COMMAND mainwindow_start_integration_test
    --raw-session-replay --two-cards --controls 1 --switch-image --short-image --rapid)
set_tests_properties(mainwindow_raw_image_independent_limit_test mainwindow_start_integration_test mainwindow_listener_restart_png_test
    mainwindow_ring_field_input_test mainwindow_ring_pending_mask_test
    mainwindow_ring_cancel_imaging_first_test mainwindow_raw_start_independent_test
    mainwindow_operator_log_test mainwindow_preview_pressure_test mainwindow_png_shutdown_test
    mainwindow_video_late_terminal_test mainwindow_raw_count_replay_test
    mainwindow_raw_timeout_replay_test mainwindow_raw_image_switch_test PROPERTIES
    RUN_SERIAL TRUE TIMEOUT 90 ENVIRONMENT "${_startup_environment}")
