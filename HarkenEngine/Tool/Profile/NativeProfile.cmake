# All switches apply only to this optional x64 shipping build.
if(NOT (WIN32 AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64" AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC"
        AND CMAKE_C_COMPILER_ID STREQUAL "MSVC" AND CMAKE_BUILD_TYPE STREQUAL "Release"
        AND TARGET harken_engine_release))
    message(FATAL_ERROR "Native Runtime PGO requires a Windows x64 MSVC Release build.")
endif()
foreach(target harken_engine_release harken_vorbis_decoder)
    set_property(TARGET ${target} PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    target_compile_options(${target} PRIVATE /O1 /Ob2)
endforeach()
target_compile_options(harken_engine_release PRIVATE /bigobj)
target_compile_options(harken_vorbis_decoder PRIVATE /std:c11
    "/FI${CMAKE_CURRENT_LIST_DIR}/MsvcCAlignment.h")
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
