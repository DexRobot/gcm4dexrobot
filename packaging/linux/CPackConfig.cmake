# Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
# This software is dual-licensed under GPLv3 and a commercial license.
# See LICENSE.md and LICENSES/GPL-3.0.txt for license information.

set(CPACK_PACKAGE_NAME "gcm4dexrobot")
if(NOT CPACK_PACKAGE_VERSION)
    set(CPACK_PACKAGE_VERSION "1.0.0")
endif()
set(CPACK_PACKAGE_VENDOR "DexRobot")
set(CPACK_PACKAGE_CONTACT "info@dex-robot.com")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "DexRobot EtherCAT master, IPC clients and configuration tools")
set(CPACK_PACKAGE_DESCRIPTION "Standalone EtherCAT master with per-interface device groups, shared-memory IPC and optional Qt GUI tools.")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://www.dex-robot.com")
if(NOT IS_DIRECTORY "${GCM_STAGE}/usr/bin")
    message(FATAL_ERROR "GCM_STAGE must name the prepared Linux package tree")
endif()
set(CPACK_INSTALLED_DIRECTORIES "${GCM_STAGE};/")
set(CPACK_PACKAGING_INSTALL_PREFIX "/")
set(CPACK_PACKAGE_RELOCATABLE FALSE)
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY FALSE)
execute_process(COMMAND uname -m OUTPUT_VARIABLE GCM_ARCH OUTPUT_STRIP_TRAILING_WHITESPACE)
set(CPACK_PACKAGE_FILE_NAME "gcm4dexrobot-${CPACK_PACKAGE_VERSION}-${GCM_ARCH}")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "DexRobot <info@dex-robot.com>")
set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS_PRIVATE_DIRS "/usr/lib/dexrobot")
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION TRUE)
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
    "${CMAKE_CURRENT_LIST_DIR}/postinst;${CMAKE_CURRENT_LIST_DIR}/prerm;${CMAKE_CURRENT_LIST_DIR}/postrm;${CMAKE_CURRENT_LIST_DIR}/conffiles")
# The distribution includes GPLv3 applications and Apache-2.0 SDK components.
# Commercial licensing is a separate agreement, not an alternative RPM grant.
set(CPACK_RPM_PACKAGE_LICENSE "GPL-3.0-only AND Apache-2.0")
set(CPACK_RPM_PACKAGE_AUTOREQPROV ON)
set(CPACK_RPM_USER_FILELIST "%config(noreplace) /etc/dexrobot/gcm4dr.ini" "%config(noreplace) /etc/dexrobot/devices.ini")
set(CPACK_RPM_POST_INSTALL_SCRIPT_FILE "${CMAKE_CURRENT_LIST_DIR}/postinst")
set(CPACK_RPM_PRE_UNINSTALL_SCRIPT_FILE "${CMAKE_CURRENT_LIST_DIR}/rpm-preun")
set(CPACK_RPM_POST_UNINSTALL_SCRIPT_FILE "${CMAKE_CURRENT_LIST_DIR}/postrm")
