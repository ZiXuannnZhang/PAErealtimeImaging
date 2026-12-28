# MC_410T_MultiCard/delivery/cmake/PaeiicmCore.cmake
get_filename_component(PAEIICM_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../PAEIICM" ABSOLUTE)

if(NOT TARGET paf8_core)
    add_library(paf8_core STATIC
        "${PAEIICM_ROOT}/core/FpgaConfig.cpp"
        "${PAEIICM_ROOT}/core/Paf8Protocol.cpp"
        "${PAEIICM_ROOT}/core/SerialTransport.cpp"
        "${PAEIICM_ROOT}/core/FpgaController.cpp"
    )
    set_target_properties(paf8_core PROPERTIES
        AUTOMOC OFF
        AUTOUIC OFF
        AUTORCC OFF
    )
    target_include_directories(paf8_core PUBLIC "${PAEIICM_ROOT}/core")
    if(WIN32)
        target_link_libraries(paf8_core PUBLIC kernel32 setupapi advapi32 winmm)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(paf8_core PRIVATE -Wall -Wextra -Werror)
    endif()
endif()
