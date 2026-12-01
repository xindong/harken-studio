# All switches apply only to this optional x64 shipping build.
if(NOT (WIN32 AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64" AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC"
        AND CMAKE_BUILD_TYPE STREQUAL "Release"
        AND TARGET harken_engine_release))
    message(FATAL_ERROR "Native Runtime PGO requires a Windows x64 MSVC Release build.")
endif()
set_property(TARGET harken_engine_release PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
target_compile_options(harken_engine_release PRIVATE /O1 /Ob2 /bigobj)
if(HARKEN_CLANG_VORBIS_PROFILE)
    if(NOT (EXISTS "${HARKEN_CLANG_CL}" AND EXISTS "${HARKEN_CLANG_VORBIS_PROFILE}"))
        message(FATAL_ERROR "The alternate decoder requires clang-cl and a matching LLVM profile.")
    endif()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(prefix_file "${CMAKE_CURRENT_BINARY_DIR}/decoder-include-prefix.txt")
    file(WRITE "${prefix_file}" "${CMAKE_C_CL_SHOWINCLUDES_PREFIX}")
    set_property(TARGET harken_vorbis_decoder PROPERTY C_COMPILER_LAUNCHER
        "${Python3_EXECUTABLE};${CMAKE_CURRENT_LIST_DIR}/decoder_compiler.py;${HARKEN_CLANG_CL};${prefix_file}")
    set_property(TARGET harken_vorbis_decoder PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE OFF)
    target_compile_options(harken_vorbis_decoder PRIVATE /O2 /Ob2 /clang:-fno-lto
        "/clang:-fprofile-instr-use=${HARKEN_CLANG_VORBIS_PROFILE}")
elseif(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
    set_property(TARGET harken_vorbis_decoder PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    target_compile_options(harken_vorbis_decoder PRIVATE /O1 /Ob2 /std:c11
        "/FI${CMAKE_CURRENT_LIST_DIR}/MsvcCAlignment.h")
else()
    message(FATAL_ERROR "Use MSVC for the native decoder or configure HARKEN_CLANG_VORBIS_PROFILE.")
endif()
if(HARKEN_MSVC_PGO_PHASE STREQUAL "BASELINE")
    # Match the compile flags used in both profile phases.
elseif(HARKEN_MSVC_PGO_PHASE STREQUAL "GENERATE" AND IS_ABSOLUTE "${HARKEN_MSVC_PGO_DATABASE}")
    target_link_options(harken_engine_release PRIVATE "/GENPROFILE:PGD=${HARKEN_MSVC_PGO_DATABASE}")
elseif(HARKEN_MSVC_PGO_PHASE STREQUAL "USE" AND EXISTS "${HARKEN_MSVC_PGO_DATABASE}")
    target_link_options(harken_engine_release PRIVATE "/USEPROFILE:PGD=${HARKEN_MSVC_PGO_DATABASE}")
    set_property(TARGET harken_engine_release APPEND PROPERTY LINK_DEPENDS "${HARKEN_MSVC_PGO_DATABASE}")
else()
    message(FATAL_ERROR "Use BASELINE, GENERATE with an absolute PGD path, or USE with a trained PGD.")
endif()

add_executable(harken_device_training EXCLUDE_FROM_ALL Tool/Profile/DeviceTraining.cpp)
target_link_libraries(harken_device_training PRIVATE harken_engine_release ole32)
target_compile_features(harken_device_training PRIVATE cxx_std_20)
target_compile_options(harken_device_training PRIVATE /utf-8)
