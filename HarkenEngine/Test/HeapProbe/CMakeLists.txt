# Global replacements and linker options are private to the probe processes.
set(_heap_sources HeapProbe.cpp PlatformHook.cpp ../UnitTest/AllocationProbe.cpp)
if(ANDROID OR IOS)
    add_executable(harken_heap_device_probe EXCLUDE_FROM_ALL
        Mobile.cpp ${_heap_sources} ${HARKEN_CORE_SOURCES})
    set(_probe harken_heap_device_probe)
    target_compile_definitions(${_probe} PRIVATE HARKEN_ENGINE_DEV=0)
    target_include_directories(${_probe} PRIVATE ${HARKEN_CORE_DIR}/api/include)
    target_link_libraries(${_probe} PRIVATE harken_vorbis_decoder ${HARKEN_PLATFORM_AUDIO_LIBS})
    if(IOS)
        set_source_files_properties(${HARKEN_CORE_DIR}/api/src/MiniaudioImpl.cpp
            PROPERTIES LANGUAGE OBJCXX)
        set_target_properties(${_probe} PROPERTIES MACOSX_BUNDLE TRUE
            MACOSX_BUNDLE_GUI_IDENTIFIER "org.harken.heap-device-probe")
    endif()
else()
    add_executable(harken_heap_intercept_tests HeapProbeTest.cpp ${_heap_sources})
    set(_probe harken_heap_intercept_tests)
    if(TARGET harken_core_release_test)
        set(_heap_core harken_core_release_test)
    else()
        set(_heap_core harken_core_release)
    endif()
    target_link_libraries(${_probe} PRIVATE ${_heap_core} GTest::gtest_main)
    target_include_directories(${_probe} PRIVATE ${HARKEN_DEVELOPMENT_PRIVATE_INCLUDES})
    gtest_discover_tests(${_probe} PROPERTIES TIMEOUT 60)
endif()

target_compile_features(${_probe} PRIVATE cxx_std_20)
target_include_directories(${_probe} PRIVATE ${HARKEN_RUNTIME_PRIVATE_INCLUDES}
    ${HARKEN_CORE_DIR}/api/src ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_definitions(${_probe} PRIVATE HARKEN_TEST_HEAP_INTERCEPT _CRT_SECURE_NO_WARNINGS)
target_link_libraries(${_probe} PRIVATE harken_buildinfo)
if(HARKEN_ENABLE_STAGE_TAPS)
    target_compile_definitions(${_probe} PRIVATE HARKEN_ENABLE_STAGE_TAPS)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(${_probe} PRIVATE HARKEN_HEAP_WRAP)
    target_link_options(${_probe} PRIVATE
        "LINKER:--wrap=malloc" "LINKER:--wrap=realloc" "LINKER:--wrap=free")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    # The replacement calls into libc from a separate image. Only the test
    # executable loads this library and supplies the event sink.
    add_library(harken_heap_test_interpose SHARED MacInterpose.cpp)
    target_compile_features(harken_heap_test_interpose PRIVATE cxx_std_20)
    target_compile_definitions(harken_heap_test_interpose PRIVATE HARKEN_HEAP_INTERPOSE)
    target_compile_definitions(${_probe} PRIVATE HARKEN_HEAP_INTERPOSE)
    target_link_libraries(${_probe} PRIVATE harken_heap_test_interpose)
endif()
