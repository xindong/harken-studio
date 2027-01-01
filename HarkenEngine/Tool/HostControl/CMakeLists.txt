# harken_host_control: the remote-control channel (tooling layer, never part of a
# shipping game). Embedded by harken_host behind the remote-serve verb; the
# engine is driven exclusively through the public C API.
#
# The wire layer (opcodes, marshalling, layout asserts) is machine-generated
# from Tool/HostControl/wire/harken_wire_table.json into generated/ and CHECKED IN, so the
# build never depends on Python. After editing the table, build the
# harken_host_control_regen utility target below.

function(harken_add_host_control target runtime)
    add_library(${target} STATIC
        src/WireFormat.cpp
        src/WireDispatch.cpp
        src/RemoteServer.cpp
        src/PipeTransportWin.cpp
    )
    target_include_directories(${target}
        PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/generated
    )
    target_link_libraries(${target} PUBLIC ${runtime})
endfunction()

harken_add_host_control(harken_host_control harken_core)
if(HARKEN_BUILD_RUNTIME_UNIT_TESTS)
    harken_add_host_control(harken_host_control_test harken_core_test)
endif()

# Convenience regeneration target; never part of ALL (the products are
# checked in and the build must stay Python-free).
harken_add_python_regen_target(
    harken_host_control_regen
    "${CMAKE_SOURCE_DIR}/HarkenEngine/Tool/HostControl/wire/gen_wire.py"
    "Regenerating remote wire layer from harken_wire_table.json"
)
