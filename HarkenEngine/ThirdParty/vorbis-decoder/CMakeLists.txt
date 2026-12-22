add_library(harken_vorbis_decoder STATIC
    decoder.c bitwise.c block.c synthesis.c info.c codebook.c sharedbook.c
    floor1.c res0.c mapping0.c mdct.c window.c registry.c)
# Clang keys local function profiles by translation unit. Train and use the same entropy unit.
if(HARKEN_PGO_TRAIN OR HARKEN_PGO_PROFILE OR HARKEN_CLANG_VORBIS_PROFILE)
    set_source_files_properties(bitwise.c codebook.c res0.c floor1.c
        PROPERTIES HEADER_FILE_ONLY TRUE)
    target_sources(harken_vorbis_decoder PRIVATE entropy.c)
endif()
target_include_directories(harken_vorbis_decoder PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
set_target_properties(harken_vorbis_decoder PROPERTIES
    POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
if(MSVC)
    target_compile_definitions(harken_vorbis_decoder PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
