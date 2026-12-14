# Optional developer build of the Windows x64 shipping runtime.
if(NOT (WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND
        CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND MSVC AND
        CMAKE_BUILD_TYPE STREQUAL "Release"))
    message(FATAL_ERROR "Runtime PGO needs Windows x64, clang-cl and a Release build.")
endif()

if(HARKEN_PGO_TRAIN)
    if(HARKEN_PGO_PROFILE OR NOT TARGET harken_release_runtime_tests)
        message(FATAL_ERROR "Configure a separate Release Engine test build for training.")
    endif()
    if(HARKEN_PGO_LAYOUT_TRAIN)
        foreach(target harken_core_release harken_vorbis_decoder)
            target_compile_options(${target} PRIVATE /clang:-fprofile-generate
                /clang:-mllvm /clang:-pgo-temporal-instrumentation)
        endforeach()
        add_executable(harken_layout_training EXCLUDE_FROM_ALL Tool/Profile/LayoutTraining.cpp)
        target_include_directories(harken_layout_training PRIVATE
            ${HARKEN_RUNTIME_PRIVATE_INCLUDES} ${HARKEN_DEVELOPMENT_PRIVATE_INCLUDES}
            ${HARKEN_CORE_DIR}/api/src ${HARKEN_PACK_FORMAT_INCLUDE_DIR})
        target_link_libraries(harken_layout_training PRIVATE harken_core_release
            harken_buildinfo clang_rt.profile-x86_64)
        target_link_options(harken_layout_training PRIVATE /include:__llvm_profile_runtime)
        return()
    endif()
    foreach(target harken_core_release harken_vorbis_decoder)
        target_compile_options(${target} PRIVATE /clang:-fprofile-instr-generate)
    endforeach()
    get_filename_component(llvm_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(pgo_profdata llvm-profdata HINTS "${llvm_bin}" NO_DEFAULT_PATH REQUIRED)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/pgo-profdata.txt" "${pgo_profdata}")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/training-media")
    add_executable(harken_pgo_training EXCLUDE_FROM_ALL
        Tool/Profile/TrainStreaming.cpp
        Test/UnitTest/VariableControlRuntimeTest.cpp
        Test/UnitTest/AllocationProbe.cpp)
    target_compile_options(harken_pgo_training PRIVATE /bigobj)
    target_compile_definitions(harken_pgo_training PRIVATE
        HARKEN_TEMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/training-media"
        _CRT_SECURE_NO_WARNINGS)
    target_include_directories(harken_pgo_training PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/Tool/Common"
        ${HARKEN_RUNTIME_PRIVATE_INCLUDES}
        ${HARKEN_DEVELOPMENT_PRIVATE_INCLUDES}
        ${HARKEN_CORE_DIR}/api/src
        ${HARKEN_PACK_FORMAT_INCLUDE_DIR}
        "${CMAKE_CURRENT_SOURCE_DIR}/Test" "${CMAKE_CURRENT_SOURCE_DIR}/Test/Common")
    target_link_libraries(harken_pgo_training PRIVATE harken_core_release
        harken_test_vorbis_fixture harken_buildinfo GTest::gtest_main clang_rt.profile-x86_64)
elseif(HARKEN_PGO_PROFILE)
    if(NOT TARGET harken_engine_release OR NOT EXISTS "${HARKEN_PGO_PROFILE}")
        message(FATAL_ERROR "Configure the release Engine with a generated LLVM profile.")
    endif()
    foreach(target harken_engine_release harken_vorbis_decoder)
        target_compile_options(${target} PRIVATE "/clang:-fprofile-instr-use=${HARKEN_PGO_PROFILE}")
    endforeach()
    if(HARKEN_PGO_LAYOUT_MAP)
        target_link_options(harken_engine_release PRIVATE "/MAP:${HARKEN_PGO_LAYOUT_MAP}")
    endif()
    if(HARKEN_PGO_ORDER)
        target_link_options(harken_engine_release PRIVATE "/order:@${HARKEN_PGO_ORDER}")
        set_property(TARGET harken_engine_release APPEND PROPERTY LINK_DEPENDS "${HARKEN_PGO_ORDER}")
    endif()
endif()
