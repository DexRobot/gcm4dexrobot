cmake_minimum_required(VERSION 3.28)
project(GCM4DexRobot VERSION 1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "GCM4DexRobot only supports 64-bit architectures (x86_64, aarch64).")
endif()

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------
find_package(Protobuf REQUIRED)
find_package(Threads REQUIRED)

# ---------------------------------------------------------------------------
# IPC control/configuration schema (protobuf)
#
# The data plane stays raw fixed-offset shared memory; protobuf is used for
# the runtime IPC configuration and the future control/authorization protocol.
# ---------------------------------------------------------------------------
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/proto/gcm_ipc.proto")
    protobuf_generate_cpp(GCM_IPC_PROTO_SRCS GCM_IPC_PROTO_HDRS
        "${CMAKE_CURRENT_SOURCE_DIR}/proto/gcm_ipc.proto")

    add_library(gcm_ipc_proto STATIC ${GCM_IPC_PROTO_SRCS} ${GCM_IPC_PROTO_HDRS})
    target_link_libraries(gcm_ipc_proto PUBLIC protobuf::libprotobuf)
    target_include_directories(gcm_ipc_proto PUBLIC
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/proto"
    )
endif()

# ---------------------------------------------------------------------------
# SOEM 2.0（vendored）
# ---------------------------------------------------------------------------
set(SOEM_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(contrib/soem)

# ---------------------------------------------------------------------------
# Executable
# ---------------------------------------------------------------------------
set(PROEC_BIN_DIR "${CMAKE_BINARY_DIR}/bin/$<CONFIG>")

file(GLOB_RECURSE GCM4DexRobot_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/common/*.cxx"
    "${CMAKE_CURRENT_SOURCE_DIR}/utils/*.cxx"
    "${CMAKE_CURRENT_SOURCE_DIR}/connectivity/*.cxx"
    "${CMAKE_CURRENT_SOURCE_DIR}/server/*.cxx"
    "${CMAKE_CURRENT_SOURCE_DIR}/gecm/*.cxx")

# main() lives here; tests rebuild the remaining sources instead of linking
# against the executable. Override with -DGCM4DexRobot_MAIN=<path> if needed.
set(GCM4DexRobot_MAIN "${CMAKE_CURRENT_SOURCE_DIR}/server/GCMServerMain.cxx"
    CACHE FILEPATH "Source file containing main()")
set(GCM4DexRobot_CORE_SOURCES ${GCM4DexRobot_SOURCES})
list(REMOVE_ITEM GCM4DexRobot_CORE_SOURCES "${GCM4DexRobot_MAIN}")

if(GCM4DexRobot_SOURCES)
    add_executable(GCM4DexRobot ${GCM4DexRobot_CORE_SOURCES}
            connectivity/ConnInterfaceContainer.cxx
            connectivity/ConnInterfaceContainer.hxx
            server/GCMServerMain.cxx
            server/GCMServerRWMem.cxx
            server/GCMServerRWMem.hxx)

    if(EXISTS "${GCM4DexRobot_MAIN}")
        target_sources(GCM4DexRobot PRIVATE "${GCM4DexRobot_MAIN}")
    endif()

    target_include_directories(GCM4DexRobot PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/common
            ${CMAKE_CURRENT_SOURCE_DIR}/utils
            ${CMAKE_CURRENT_SOURCE_DIR}/connectivity
            ${CMAKE_CURRENT_SOURCE_DIR}/gecm
            ${CMAKE_CURRENT_SOURCE_DIR}/server
            ${CMAKE_CURRENT_SOURCE_DIR}/tools
            ${CMAKE_CURRENT_SOURCE_DIR}/proto
    )

    target_link_libraries(GCM4DexRobot PRIVATE soem protobuf::libprotobuf Threads::Threads)
    if(TARGET gcm_ipc_proto)
        target_link_libraries(GCM4DexRobot PRIVATE gcm_ipc_proto)
    endif()

    set_target_properties(GCM4DexRobot PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}"
    )

    target_compile_definitions(GCM4DexRobot PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)

    if(MSVC)
        target_compile_options(GCM4DexRobot PRIVATE /utf-8 /W3 /EHsc /Zc:__cplusplus)
        target_compile_definitions(GCM4DexRobot PRIVATE WIN32 _WINDOWS _MBCS)
        target_compile_options(GCM4DexRobot PRIVATE
            $<$<CONFIG:Debug>:/MDd>
            $<$<CONFIG:Release>:/MD>)
    endif()

    # -----------------------------------------------------------------------
    # Deployment (systemd)
    # -----------------------------------------------------------------------
    include(GNUInstallDirs)

    install(TARGETS GCM4DexRobot
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )

    set(GCM4DexRobot_SYSTEMD_UNIT_DIR "/etc/systemd/system"
        CACHE PATH "Directory where GCM4DexRobot.service is installed")

    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/packaging/gcm4dexrobot.service.in"
        "${CMAKE_CURRENT_BINARY_DIR}/gcm4dexrobot.service"
        @ONLY
    )

    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/gcm4dexrobot.service"
        DESTINATION "${GCM4DexRobot_SYSTEMD_UNIT_DIR}"
    )
else()
    message(STATUS "No sources under gecm/ yet - target 'GCM4DexRobot' not created.")
endif()

# ---------------------------------------------------------------------------
# Shared-memory reference client (development / integration tool)
# ---------------------------------------------------------------------------
if(UNIX AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/gcm_shm_client.cxx")
    add_executable(GCMShmClient
        tools/gcm_shm_client.cxx
        server/GCMServerRWMem.cxx
    )

    target_include_directories(GCMShmClient PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/server
    )

    target_link_libraries(GCMShmClient PRIVATE Threads::Threads)
    if(TARGET gcm_ipc_proto)
        target_link_libraries(GCMShmClient PRIVATE gcm_ipc_proto)
    endif()
    target_compile_definitions(GCMShmClient PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)

    set_target_properties(GCMShmClient PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}"
    )
endif()

# ---------------------------------------------------------------------------
# test
# ---------------------------------------------------------------------------
enable_testing()

if(TARGET GCM4DexRobot AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/TestMain.cxx")
    add_executable(UnitTest
        "tests/TestMain.cxx"
        ${GCM4DexRobot_CORE_SOURCES}
    )

    target_include_directories(UnitTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/common
        ${CMAKE_CURRENT_SOURCE_DIR}/utils
        ${CMAKE_CURRENT_SOURCE_DIR}/connectivity
        ${CMAKE_CURRENT_SOURCE_DIR}/gecm
        ${CMAKE_CURRENT_SOURCE_DIR}/server
        ${CMAKE_CURRENT_SOURCE_DIR}/tools
        ${CMAKE_CURRENT_SOURCE_DIR}/proto
    )

    target_link_libraries(UnitTest PRIVATE soem protobuf::libprotobuf Threads::Threads)
    target_compile_definitions(UnitTest PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
    set_target_properties(UnitTest PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}")

    if(MSVC)
        target_compile_options(UnitTest PRIVATE /utf-8 /W3 /EHsc /Zc:__cplusplus)
        target_compile_options(UnitTest PRIVATE
            $<$<CONFIG:Debug>:/MDd>
            $<$<CONFIG:Release>:/MD>)
    endif()

    add_test(NAME unit_test COMMAND UnitTest)
endif()

# ---------------------------------------------------------------------------
# Admin / SDO hardware smoke test (not part of ctest)
# ---------------------------------------------------------------------------
if(TARGET GCM4DexRobot AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/AdminTest.cxx")
    add_executable(AdminTest
        "tests/AdminTest.cxx"
        ${GCM4DexRobot_CORE_SOURCES}
    )

    target_include_directories(AdminTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/common
        ${CMAKE_CURRENT_SOURCE_DIR}/utils
        ${CMAKE_CURRENT_SOURCE_DIR}/connectivity
        ${CMAKE_CURRENT_SOURCE_DIR}/gecm
        ${CMAKE_CURRENT_SOURCE_DIR}/server
        ${CMAKE_CURRENT_SOURCE_DIR}/tools
        ${CMAKE_CURRENT_SOURCE_DIR}/proto
    )

    target_link_libraries(AdminTest PRIVATE soem protobuf::libprotobuf Threads::Threads)
    target_compile_definitions(AdminTest PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
    set_target_properties(AdminTest PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}")

    if(MSVC)
        target_compile_options(AdminTest PRIVATE /utf-8 /W3 /EHsc /Zc:__cplusplus)
        target_compile_options(AdminTest PRIVATE
            $<$<CONFIG:Debug>:/MDd>
            $<$<CONFIG:Release>:/MD>)
    endif()
endif()
