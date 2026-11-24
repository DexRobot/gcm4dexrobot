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
# Public C ABI client library (installed for third-party applications)
# ---------------------------------------------------------------------------
if(UNIX)
    add_library(grcm_ipc_client SHARED
        server/GrcmIpcClient.cxx
        server/GCMServerRWMem.cxx
    )

    target_include_directories(grcm_ipc_client PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/server"
    )

    target_link_libraries(grcm_ipc_client PUBLIC Threads::Threads)

    set_target_properties(grcm_ipc_client PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        VERSION 1.0.0
        SOVERSION 1
        OUTPUT_NAME grcm_ipc_client
    )
endif()

# ---------------------------------------------------------------------------
# SOEM 2.0（vendored）
# ---------------------------------------------------------------------------
set(SOEM_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
# SDO is non-segmented and non-real-time; bound the mailbox send wait so the
# shared bus cannot be held for SOEM's 20 ms default.
set(EC_TIMEOUTTXM 2000 CACHE STRING "SOEM mailbox tx timeout (us)" FORCE)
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
            ${CMAKE_CURRENT_SOURCE_DIR}/include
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
    # Deployment: public artifacts under <prefix>/dexrobot, service in systemd
    # -----------------------------------------------------------------------
    include(GNUInstallDirs)

    set(GRCM_INSTALL_ROOT "${CMAKE_INSTALL_PREFIX}/dexrobot"
        CACHE PATH "Install root for public GRCM IPC artifacts")
    set(GRCM_INSTALL_FULL_BINDIR "${GRCM_INSTALL_ROOT}/bin")

    set(GRCM_IPC_CONFIG_DIR "/etc/dexrobot"
        CACHE PATH "Directory where the IPC sizing INI is installed")
    set(GRCM_IPC_CONFIG_PATH "${GRCM_IPC_CONFIG_DIR}/gcm4dr.ini")

    # Keep a always-current example, but never overwrite an operator-edited
    # active configuration.
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/config/gcm4dr.ini"
        DESTINATION "${GRCM_IPC_CONFIG_DIR}"
        RENAME gcm4dr.ini.example
    )

    install(CODE "
        set(_staged_dir \"\$ENV{DESTDIR}${GRCM_IPC_CONFIG_DIR}\")
        set(_config_file \"\${_staged_dir}/gcm4dr.ini\")
        set(_example_file \"\${_staged_dir}/gcm4dr.ini.example\")
        if(NOT EXISTS \"\${_config_file}\")
            file(MAKE_DIRECTORY \"\${_staged_dir}\")
            file(INSTALL DESTINATION \"${GRCM_IPC_CONFIG_DIR}\" TYPE FILE
                FILES \"\${_example_file}\"
                RENAME gcm4dr.ini)
            message(STATUS \"Installed default ${GRCM_IPC_CONFIG_DIR}/gcm4dr.ini\")
        else()
            message(STATUS \"Preserving existing ${GRCM_IPC_CONFIG_DIR}/gcm4dr.ini\")
        endif()
    ")

    # Device inventory: same preserve-on-reinstall policy as gcm4dr.ini.
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/config/devices.ini"
        DESTINATION "${GRCM_IPC_CONFIG_DIR}"
        RENAME devices.ini.example
    )

    install(CODE "
        set(_staged_dir \"\$ENV{DESTDIR}${GRCM_IPC_CONFIG_DIR}\")
        set(_config_file \"\${_staged_dir}/devices.ini\")
        set(_example_file \"\${_staged_dir}/devices.ini.example\")
        if(NOT EXISTS \"\${_config_file}\")
            file(MAKE_DIRECTORY \"\${_staged_dir}\")
            file(INSTALL DESTINATION \"${GRCM_IPC_CONFIG_DIR}\" TYPE FILE
                FILES \"\${_example_file}\"
                RENAME devices.ini)
            message(STATUS \"Installed default ${GRCM_IPC_CONFIG_DIR}/devices.ini\")
        else()
            message(STATUS \"Preserving existing ${GRCM_IPC_CONFIG_DIR}/devices.ini\")
        endif()
    ")

    # ESI descriptions live next to the active configuration (config/esi/).
    # Installing the bundled files never removes operator-added ESI XMLs.
    # A proto/*.xml source is also accepted for compatibility with older
    # layouts.
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/config/esi/"
        DESTINATION "${GRCM_IPC_CONFIG_DIR}/esi"
        FILES_MATCHING PATTERN "*.xml" PATTERN "*.esi" PATTERN "README.md"
    )
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/proto/"
        DESTINATION "${GRCM_IPC_CONFIG_DIR}/esi"
        FILES_MATCHING PATTERN "*.xml" PATTERN "*.esi"
    )

    # Public C ABI header, protobuf schema and client library.
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/include/grcm_ipc.h"
        DESTINATION dexrobot/include
    )
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/proto/gcm_ipc.proto"
        DESTINATION dexrobot/proto
    )
    install(FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/system-architecture.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/development-tutorials.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/grcm-ipc-abi.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/device-validation.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/supervisor-and-groups.md"
        DESTINATION dexrobot/doc
    )
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/docs/images/"
        DESTINATION dexrobot/doc/images
        FILES_MATCHING PATTERN "*.png"
    )

    if(TARGET grcm_ipc_client)
        install(TARGETS grcm_ipc_client
            LIBRARY DESTINATION dexrobot/lib
            ARCHIVE DESTINATION dexrobot/lib
            RUNTIME DESTINATION dexrobot/bin
        )
    endif()

    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/packaging/grcm_ipc_client.pc.in"
        "${CMAKE_CURRENT_BINARY_DIR}/grcm_ipc_client.pc"
        @ONLY
    )
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/grcm_ipc_client.pc"
        DESTINATION dexrobot/lib/pkgconfig
    )

    # Server executable.
    install(PROGRAMS "$<TARGET_FILE:GCM4DexRobot>"
        DESTINATION dexrobot/bin
        RENAME gcm4dexrobot
    )

    # systemd unit: active copy plus a copy under the install root.
    set(GCM4DexRobot_SYSTEMD_UNIT_DIR "/etc/systemd/system"
        CACHE PATH "Directory where gcm4dexrobot.service is installed")

    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/packaging/gcm4dexrobot.service.in"
        "${CMAKE_CURRENT_BINARY_DIR}/gcm4dexrobot.service"
        @ONLY
    )

    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/gcm4dexrobot.service"
        DESTINATION "${GCM4DexRobot_SYSTEMD_UNIT_DIR}"
    )
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/gcm4dexrobot.service"
        DESTINATION dexrobot/systemd
    )
else()
    message(STATUS "No sources under gecm/ yet - target 'GCM4DexRobot' not created.")
endif()

# ---------------------------------------------------------------------------
# Shared-memory reference client (development / integration tool)
# ---------------------------------------------------------------------------
if(UNIX AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/grcm_shm_client.cxx")
    add_executable(GRCMShmClient
        tools/grcm_shm_client.cxx
    )

    target_include_directories(GRCMShmClient PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )

    target_link_libraries(GRCMShmClient PRIVATE grcm_ipc_client Threads::Threads)
    if(TARGET gcm_ipc_proto)
        target_link_libraries(GRCMShmClient PRIVATE gcm_ipc_proto)
    endif()
    target_compile_definitions(GRCMShmClient PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)

    set_target_properties(GRCMShmClient PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}"
    )
endif()

if(UNIX AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/grcm_shm_info.cxx")
    add_executable(GRCMShmInfo
        tools/grcm_shm_info.cxx
        server/GCMServerRWMem.cxx
    )

    target_include_directories(GRCMShmInfo PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/server
    )

    target_link_libraries(GRCMShmInfo PRIVATE Threads::Threads)
    target_compile_definitions(GRCMShmInfo PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)

    set_target_properties(GRCMShmInfo PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}"
    )

    install(TARGETS GRCMShmInfo
        RUNTIME DESTINATION dexrobot/bin
    )
endif()

# ---------------------------------------------------------------------------
# test
# ---------------------------------------------------------------------------
enable_testing()

# ---------------------------------------------------------------------------
# IPC runtime / configuration tests
# ---------------------------------------------------------------------------
if(UNIX AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/IpcConfigTest.cxx")
    add_executable(IpcConfigTest
        tests/IpcConfigTest.cxx
        utils/IniConfig.cxx
    )

    target_include_directories(IpcConfigTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/utils
        ${CMAKE_CURRENT_SOURCE_DIR}/server
    )

    target_compile_definitions(IpcConfigTest PRIVATE
        GCM_CONFIG_FILE="${CMAKE_CURRENT_SOURCE_DIR}/config/gcm4dr.ini"
    )

    set_target_properties(IpcConfigTest PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}"
    )

    add_test(NAME ipc_config_test COMMAND IpcConfigTest)
endif()

if(UNIX AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/EsiCatalogTest.cxx")
    add_executable(EsiCatalogTest
        tests/EsiCatalogTest.cxx
        utils/EsiCatalog.cxx
    )

    target_include_directories(EsiCatalogTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/utils
    )

    set_target_properties(EsiCatalogTest PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}"
    )

    add_test(NAME esi_catalog_test COMMAND EsiCatalogTest)
endif()

if(UNIX AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/DeviceManifestTest.cxx")
    add_executable(DeviceManifestTest
        tests/DeviceManifestTest.cxx
        utils/DeviceManifest.cxx
        utils/IniConfig.cxx
    )

    target_include_directories(DeviceManifestTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/utils
    )

    target_compile_definitions(DeviceManifestTest PRIVATE
        GCM_DEVICE_CONFIG_FILE="${CMAKE_CURRENT_SOURCE_DIR}/config/devices.ini"
    )

    set_target_properties(DeviceManifestTest PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}"
    )

    add_test(NAME device_manifest_test COMMAND DeviceManifestTest)
endif()

if(UNIX AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/GrcmRegistryTest.cxx")
    add_executable(GrcmRegistryTest
        tests/GrcmRegistryTest.cxx
        server/GrcmRegistry.cxx
    )

    target_include_directories(GrcmRegistryTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/server
    )

    set_target_properties(GrcmRegistryTest PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}"
    )

    add_test(NAME grcm_registry_test COMMAND GrcmRegistryTest)
endif()

if(UNIX AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/GrcmIpcTest.cxx")
    add_executable(GrcmIpcTest
        tests/GrcmIpcTest.cxx
        server/GCMServerRWMem.cxx
    )

    target_include_directories(GrcmIpcTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/server
    )

    target_link_libraries(GrcmIpcTest PRIVATE Threads::Threads)
    target_compile_definitions(GrcmIpcTest PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)

    set_target_properties(GrcmIpcTest PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}"
    )

    add_test(NAME grcm_ipc_test COMMAND GrcmIpcTest)
endif()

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
