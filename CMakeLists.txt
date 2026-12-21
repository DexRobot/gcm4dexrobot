# Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
# This software is dual-licensed under GPLv3 and a commercial license.
# See LICENSE.md and LICENSES/GPL-3.0.txt for license information.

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
if(UNIX OR WIN32)
    add_library(grcm_ipc_client SHARED
        server/GrcmIpcClient.cxx
        server/GCMServerRWMem.cxx
        server/GrcmEsiExport.cxx
    )

    target_include_directories(grcm_ipc_client PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    )
    target_include_directories(grcm_ipc_client PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/server"
        "${CMAKE_CURRENT_SOURCE_DIR}/common"
    )
    add_library(grcm_ipc_client::grcm_ipc_client ALIAS grcm_ipc_client)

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
if(WIN32)
    # Cyclic queue waits span multiple Windows PDO cycles; they do not hold
    # the bus mutex or issue datagrams from the SDO worker.
    set(EC_TIMEOUTTXM 20000 CACHE STRING "SOEM mailbox tx timeout (us)" FORCE)
else()
    set(EC_TIMEOUTTXM 2000 CACHE STRING "SOEM mailbox tx timeout (us)" FORCE)
endif()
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
    # Deployment: standard FHS layout
    #   /usr/bin/                     server and reference tools
    #   /usr/include/dexrobot/        public C ABI header
    #   /usr/lib/dexrobot/            client library
    #   /usr/lib/pkgconfig/           pkg-config file
    #   /usr/share/doc/dexrobot/      documentation and diagrams
    #   /usr/share/dexrobot/          protobuf schema and unit reference
    #
    # GRCM artifacts use GRCM_INSTALL_PREFIX (default /usr) and are therefore
    # independent of CMAKE_INSTALL_PREFIX, which remains available to vendored
    # dependencies such as SOEM. Override GRCM_INSTALL_PREFIX to stage the
    # GCM tree elsewhere; DESTDIR still works for package staging.
    # -----------------------------------------------------------------------
    include(GNUInstallDirs)

    set(GRCM_INSTALL_PREFIX "/usr"
        CACHE PATH "System root for GRCM artifacts")
    set(GRCM_INSTALL_BINDIR "${GRCM_INSTALL_PREFIX}/bin")
    set(GRCM_INSTALL_INCLUDEDIR "${GRCM_INSTALL_PREFIX}/include/dexrobot")
    target_include_directories(grcm_ipc_client INTERFACE "$<INSTALL_INTERFACE:${GRCM_INSTALL_INCLUDEDIR}>")
    set(GRCM_INSTALL_LIBDIR "${GRCM_INSTALL_PREFIX}/lib/dexrobot")
    set(GRCM_INSTALL_PKGCONFIGDIR "${GRCM_INSTALL_PREFIX}/lib/pkgconfig")
    set(GRCM_INSTALL_DOCDIR "${GRCM_INSTALL_PREFIX}/share/doc/dexrobot")
    set(GRCM_INSTALL_SHAREDIR "${GRCM_INSTALL_PREFIX}/share/dexrobot")

    set(GRCM_INSTALL_FULL_BINDIR "${GRCM_INSTALL_BINDIR}")
    set(GRCM_INSTALL_FULL_LIBDIR "${GRCM_INSTALL_LIBDIR}")
    set(GRCM_INSTALL_FULL_INCLUDEDIR "${GRCM_INSTALL_INCLUDEDIR}")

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

    # Ship the path-specific license overview and both applicable license texts.
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE.md"
        DESTINATION "${GRCM_INSTALL_DOCDIR}")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSES/Apache-2.0.txt"
                  "${CMAKE_CURRENT_SOURCE_DIR}/LICENSES/GPL-3.0.txt"
        DESTINATION "${GRCM_INSTALL_DOCDIR}/LICENSES")

    # Public C ABI header, protobuf schema and client library.
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/include/grcm_ipc.h"
        DESTINATION "${GRCM_INSTALL_INCLUDEDIR}"
    )
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/proto/gcm_ipc.proto"
        DESTINATION "${GRCM_INSTALL_SHAREDIR}/proto"
    )
    install(FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/system-architecture.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/development-tutorials.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/grcm-ipc-abi.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/device-validation.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/supervisor-and-groups.md"
        DESTINATION "${GRCM_INSTALL_DOCDIR}"
    )
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/docs/images/"
        DESTINATION "${GRCM_INSTALL_DOCDIR}/images"
        FILES_MATCHING PATTERN "*.png"
    )

    if(TARGET grcm_ipc_client)
        install(TARGETS grcm_ipc_client
            EXPORT grcm_ipc_clientTargets
            LIBRARY DESTINATION "${GRCM_INSTALL_LIBDIR}"
            ARCHIVE DESTINATION "${GRCM_INSTALL_LIBDIR}"
            RUNTIME DESTINATION "${GRCM_INSTALL_BINDIR}"
        )
        include(CMakePackageConfigHelpers)
        if(WIN32)
            set(GRCM_CLIENT_RUNTIME "bin/grcm_ipc_client.dll")
        else()
            set(GRCM_CLIENT_RUNTIME "lib/dexrobot/libgrcm_ipc_client${CMAKE_SHARED_LIBRARY_SUFFIX}")
        endif()
        configure_package_config_file(
            packaging/grcm_ipc_clientConfig.cmake.in
            "${CMAKE_CURRENT_BINARY_DIR}/grcm_ipc_clientConfig.cmake"
            INSTALL_DESTINATION lib/cmake/grcm_ipc_client
            INSTALL_PREFIX "${GRCM_INSTALL_PREFIX}")
        write_basic_package_version_file(
            "${CMAKE_CURRENT_BINARY_DIR}/grcm_ipc_clientConfigVersion.cmake"
            VERSION "${PROJECT_VERSION}" COMPATIBILITY SameMajorVersion)
        install(FILES
            "${CMAKE_CURRENT_BINARY_DIR}/grcm_ipc_clientConfig.cmake"
            "${CMAKE_CURRENT_BINARY_DIR}/grcm_ipc_clientConfigVersion.cmake"
            DESTINATION "${GRCM_INSTALL_PREFIX}/lib/cmake/grcm_ipc_client")
    endif()

    if(TARGET grcm_ipc_client)
        include(CMakePackageConfigHelpers)
        set(GRCM_INSTALL_CMAKEDIR "${GRCM_INSTALL_PREFIX}/lib/cmake/grcm_ipc_client")
        configure_package_config_file(
            "${CMAKE_CURRENT_SOURCE_DIR}/packaging/grcm_ipc_clientConfig.cmake.in"
            "${CMAKE_CURRENT_BINARY_DIR}/grcm_ipc_clientConfig.cmake"
            INSTALL_DESTINATION "${GRCM_INSTALL_CMAKEDIR}"
            INSTALL_PREFIX "${GRCM_INSTALL_PREFIX}")
        write_basic_package_version_file(
            "${CMAKE_CURRENT_BINARY_DIR}/grcm_ipc_clientConfigVersion.cmake"
            VERSION 1.0.0 COMPATIBILITY SameMajorVersion)
        install(EXPORT grcm_ipc_clientTargets
            NAMESPACE grcm_ipc_client::
            DESTINATION "${GRCM_INSTALL_CMAKEDIR}")
        install(FILES
            "${CMAKE_CURRENT_BINARY_DIR}/grcm_ipc_clientConfig.cmake"
            "${CMAKE_CURRENT_BINARY_DIR}/grcm_ipc_clientConfigVersion.cmake"
            DESTINATION "${GRCM_INSTALL_CMAKEDIR}")
    endif()

    if(WIN32 AND TARGET grcm_ipc_client)
        # setup.exe installs to a user-selected directory, not GRCM_INSTALL_PREFIX.
        set(GRCM_SETUP_SDK_DIR "${CMAKE_CURRENT_BINARY_DIR}/installer-sdk")
        configure_package_config_file(
            "${CMAKE_CURRENT_SOURCE_DIR}/packaging/grcm_ipc_clientConfig.cmake.in"
            "${GRCM_SETUP_SDK_DIR}/grcm_ipc_clientConfig.cmake"
            INSTALL_DESTINATION "lib/cmake/grcm_ipc_client")
        configure_file("${CMAKE_CURRENT_BINARY_DIR}/grcm_ipc_clientConfigVersion.cmake"
            "${GRCM_SETUP_SDK_DIR}/grcm_ipc_clientConfigVersion.cmake" COPYONLY)
        file(GENERATE OUTPUT "${GRCM_SETUP_SDK_DIR}/$<CONFIG>/grcm_ipc_clientTargets.cmake"
            INPUT "${CMAKE_CURRENT_SOURCE_DIR}/packaging/windows/grcm_ipc_clientTargets.cmake.in")
    endif()

    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/packaging/grcm_ipc_client.pc.in"
        "${CMAKE_CURRENT_BINARY_DIR}/grcm_ipc_client.pc"
        @ONLY
    )
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/grcm_ipc_client.pc"
        DESTINATION "${GRCM_INSTALL_PKGCONFIGDIR}"
    )

    # Server executable.
    install(PROGRAMS "$<TARGET_FILE:GCM4DexRobot>"
        DESTINATION "${GRCM_INSTALL_BINDIR}"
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
        DESTINATION "${GRCM_INSTALL_SHAREDIR}/systemd"
    )
else()
    message(STATUS "No sources under gecm/ yet - target 'GCM4DexRobot' not created.")
endif()

# ---------------------------------------------------------------------------
# Shared-memory reference client (development / integration tool)
# ---------------------------------------------------------------------------
if((UNIX OR WIN32) AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/grcm_shm_client.cxx")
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
        ${CMAKE_CURRENT_SOURCE_DIR}/common
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/server
    )

    target_link_libraries(GRCMShmInfo PRIVATE Threads::Threads)
    target_compile_definitions(GRCMShmInfo PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)

    set_target_properties(GRCMShmInfo PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}"
    )

    install(TARGETS GRCMShmInfo
        RUNTIME DESTINATION "${GRCM_INSTALL_BINDIR}"
    )
endif()

# ---------------------------------------------------------------------------
# Qt GUI tools (optional)
#   gcm4dr_config_gui  - gcm4dr.ini / devices.ini editor
#   gcm_cli_console_gui - PDO/SDO/CoE console over the public IPC ABI
# ---------------------------------------------------------------------------
option(GCM4DR_BUILD_GUI_TOOLS "Build Qt Widgets GUI tools" ON)

if((UNIX OR WIN32) AND GCM4DR_BUILD_GUI_TOOLS)
    find_package(Qt6 COMPONENTS Widgets QUIET)
    if(Qt6_FOUND)
        set(GCM4DR_QT_WIDGETS Qt6::Widgets)
    else()
        find_package(Qt5 COMPONENTS Widgets QUIET)
        if(Qt5_FOUND)
            set(GCM4DR_QT_WIDGETS Qt5::Widgets)
        endif()
    endif()

    if(GCM4DR_QT_WIDGETS)
        add_executable(GCMSchemaJsonEditor tools/gcm_schema_json_editor.cxx utils/PdoOutputLimits.cxx)
        target_include_directories(GCMSchemaJsonEditor PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/utils" "${CMAKE_CURRENT_SOURCE_DIR}/include")
        target_link_libraries(GCMSchemaJsonEditor PRIVATE gcm_ipc_proto grcm_ipc_client)
        target_link_libraries(GCMSchemaJsonEditor PRIVATE ${GCM4DR_QT_WIDGETS})
        set_target_properties(GCMSchemaJsonEditor PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}")
        if(NOT WIN32)
            install(PROGRAMS "$<TARGET_FILE:GCMSchemaJsonEditor>"
                DESTINATION "${GRCM_INSTALL_BINDIR}" RENAME gcm-schema-json-editor)
        endif()

        add_executable(SecureRulesGuiTest tests/SecureRulesGuiTest.cxx utils/PdoOutputLimits.cxx)
        target_include_directories(SecureRulesGuiTest PRIVATE tools utils include)
        target_link_libraries(SecureRulesGuiTest PRIVATE ${GCM4DR_QT_WIDGETS} gcm_ipc_proto grcm_ipc_client)
        set_target_properties(SecureRulesGuiTest PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}")
        add_test(NAME secure_rules_gui_test COMMAND SecureRulesGuiTest)
        set_tests_properties(secure_rules_gui_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

        add_executable(GCM4DRConfigGui tools/gcm4dr_config_gui.cxx)
        target_link_libraries(GCM4DRConfigGui PRIVATE ${GCM4DR_QT_WIDGETS})
        set_target_properties(GCM4DRConfigGui PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}"
        )

        add_executable(GCMCliConsoleGUI tools/gcm_cli_console_gui.cxx utils/PdoOutputLimits.cxx)
        target_include_directories(GCMCliConsoleGUI PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/utils")
        target_link_libraries(GCMCliConsoleGUI PRIVATE
            grcm_ipc_client
            ${GCM4DR_QT_WIDGETS}
            Threads::Threads
        )
        if(TARGET gcm_ipc_proto)
            target_link_libraries(GCMCliConsoleGUI PRIVATE gcm_ipc_proto)
        endif()
        set_target_properties(GCMCliConsoleGUI PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}"
            INSTALL_RPATH "${GRCM_INSTALL_LIBDIR}"
        )

        if(WIN32)
            foreach(gui_target IN ITEMS GCM4DRConfigGui GCMCliConsoleGUI GCMSchemaJsonEditor)
                target_compile_definitions(${gui_target} PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
                target_compile_options(${gui_target} PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
                set_target_properties(${gui_target} PROPERTIES WIN32_EXECUTABLE TRUE)
            endforeach()
            find_program(GCM4DR_WINDEPLOYQT windeployqt HINTS "${Qt6_DIR}/../../../bin" "${Qt5_DIR}/../../../bin")
            if(GCM4DR_WINDEPLOYQT)
                foreach(gui_target IN ITEMS GCM4DRConfigGui GCMCliConsoleGUI GCMSchemaJsonEditor)
                    add_custom_command(TARGET ${gui_target} POST_BUILD
                        COMMAND "${GCM4DR_WINDEPLOYQT}" --no-translations --no-compiler-runtime
                            --no-opengl-sw "$<TARGET_FILE:${gui_target}>"
                        VERBATIM)
                endforeach()
            endif()
            install(TARGETS GCM4DRConfigGui GCMCliConsoleGUI GCMSchemaJsonEditor RUNTIME DESTINATION "${GRCM_INSTALL_BINDIR}")
        else()
        install(PROGRAMS "$<TARGET_FILE:GCM4DRConfigGui>"
            DESTINATION "${GRCM_INSTALL_BINDIR}"
            RENAME gcm4dr-config-gui
        )
        install(PROGRAMS "$<TARGET_FILE:GCMCliConsoleGUI>"
            DESTINATION "${GRCM_INSTALL_BINDIR}"
            RENAME gcm-cli-console-gui
        )
        endif()
    else()
        message(STATUS "Qt Widgets not found; GUI tools are not built")
    endif()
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

if((UNIX OR WIN32) AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/GrcmRegistryTest.cxx")
    add_executable(GrcmRegistryTest
        tests/GrcmRegistryTest.cxx
        server/GrcmRegistry.cxx
        utils/logger.cxx
        utils/DateTimeUtils.cxx
    )

    target_include_directories(GrcmRegistryTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/utils
        ${CMAKE_CURRENT_SOURCE_DIR}/common
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/server
    )

    set_target_properties(GrcmRegistryTest PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}"
    )

    add_test(NAME grcm_registry_test COMMAND GrcmRegistryTest)
endif()

if((UNIX OR WIN32) AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/GrcmIpcTest.cxx")
    add_executable(GrcmIpcTest
        tests/GrcmIpcTest.cxx
        server/GCMServerRWMem.cxx
        server/GrcmEsiExport.cxx
    )

    target_include_directories(GrcmIpcTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/common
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

if(TARGET GCM4DexRobot)
    add_executable(SecureRulesTest tests/SecureRulesTest.cxx ${GCM4DexRobot_CORE_SOURCES})
    target_include_directories(SecureRulesTest PRIVATE include common utils connectivity gecm server tools proto)
    target_link_libraries(SecureRulesTest PRIVATE soem gcm_ipc_proto Threads::Threads)
    target_compile_definitions(SecureRulesTest PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
    set_target_properties(SecureRulesTest PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}")
    add_test(NAME secure_rules_test COMMAND SecureRulesTest)
endif()

if(TARGET GCM4DexRobot AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/TestMain.cxx")
    add_executable(UnitTest
        "tests/TestMain.cxx"
        ${GCM4DexRobot_CORE_SOURCES}
    )

    target_include_directories(UnitTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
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
        ${CMAKE_CURRENT_SOURCE_DIR}/include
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

if(WIN32)
    set_target_properties(grcm_ipc_client PROPERTIES
        WINDOWS_EXPORT_ALL_SYMBOLS ON
        RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}")
    target_compile_definitions(grcm_ipc_client PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
    target_compile_definitions(GCM4DexRobot PRIVATE BUILD_DLL)
    target_compile_definitions(GrcmRegistryTest PRIVATE BUILD_DLL NOMINMAX _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(GCM4DexRobot PRIVATE iphlpapi advapi32)
    if(TARGET GCM4DRConfigGui)
        target_link_libraries(GCM4DRConfigGui PRIVATE advapi32)
    endif()

    add_executable(WindowsIpcProcessTest tests/WindowsIpcProcessTest.cxx
        server/GrcmRegistry.cxx utils/logger.cxx utils/DateTimeUtils.cxx)
    target_link_libraries(WindowsIpcProcessTest PRIVATE grcm_ipc_client)
    target_include_directories(WindowsIpcProcessTest PRIVATE common utils)
    target_compile_definitions(WindowsIpcProcessTest PRIVATE BUILD_DLL NOMINMAX _CRT_SECURE_NO_WARNINGS)
    set_target_properties(WindowsIpcProcessTest PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROEC_BIN_DIR}")
    add_test(NAME windows_ipc_process_test COMMAND WindowsIpcProcessTest)
    set_tests_properties(windows_ipc_process_test PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
endif()

if(TARGET GCM4DRConfigGui AND TARGET GCMCliConsoleGUI)
    add_test(NAME config_gui_startup COMMAND GCM4DRConfigGui --smoke-test)
    add_test(NAME console_gui_startup COMMAND GCMCliConsoleGUI --smoke-test)
    set_tests_properties(config_gui_startup console_gui_startup PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=${Qt6_DIR}/../../../plugins/platforms" TIMEOUT 20
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()

if(WIN32)
    foreach(ipc_target IN ITEMS grcm_ipc_client GrcmIpcTest GrcmRegistryTest WindowsIpcProcessTest)
        target_link_libraries(${ipc_target} PRIVATE advapi32)
    endforeach()
endif()

if(TARGET GCM4DRConfigGui)
    add_test(NAME system_config_roundtrip COMMAND GCM4DRConfigGui --system-self-test)
    set_tests_properties(system_config_roundtrip PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=${Qt6_DIR}/../../../plugins/platforms" TIMEOUT 20)
endif()

# Brand every project executable, including diagnostic/test tools.
if(WIN32)
    enable_language(RC)
    configure_file(packaging/windows/DexRobot.rc.in "${CMAKE_CURRENT_BINARY_DIR}/DexRobot.rc" @ONLY)
    get_property(gcm_directory_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(gcm_target IN LISTS gcm_directory_targets)
        get_target_property(gcm_target_type ${gcm_target} TYPE)
        if(gcm_target_type STREQUAL "EXECUTABLE")
            target_sources(${gcm_target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/DexRobot.rc")
        endif()
    endforeach()
endif()
foreach(gcm_gui IN ITEMS GCM4DRConfigGui GCMCliConsoleGUI GCMSchemaJsonEditor)
    if(TARGET ${gcm_gui})
        set_target_properties(${gcm_gui} PROPERTIES AUTORCC ON)
        target_sources(${gcm_gui} PRIVATE tools/resources/DexRobot.qrc)
    endif()
endforeach()

# Linux desktops resolve the application icon through the hicolor theme.
# Both Qt applications also embed this image for their window/taskbar icon.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    install(FILES packaging/dexrobot-512.png
        DESTINATION "${GRCM_INSTALL_PREFIX}/share/icons/hicolor/512x512/apps"
        RENAME dexrobot.png)
    if(TARGET GCM4DRConfigGui AND TARGET GCMCliConsoleGUI)
        install(FILES packaging/gcm-schema-json-editor.desktop
                      packaging/gcm4dr-config-gui.desktop
                      packaging/gcm-cli-console-gui.desktop
            DESTINATION "${GRCM_INSTALL_PREFIX}/share/applications")
    endif()
endif()

if(WIN32 AND MSVC AND TARGET GCM4DRConfigGui)
    target_link_options(GCM4DRConfigGui PRIVATE "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")
endif()
