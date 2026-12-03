if(NOT TARGET grcm_ipc_client::grcm_ipc_client)
    get_filename_component(_grcm_prefix "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
    foreach(_grcm_file IN ITEMS "grcm_ipc_client.dll" "lib/grcm_ipc_client.lib" "include/grcm_ipc.h")
        if(NOT EXISTS "${_grcm_prefix}/${_grcm_file}")
            message(FATAL_ERROR "Incomplete grcm_ipc_client installation: ${_grcm_prefix}/${_grcm_file}")
        endif()
    endforeach()
    add_library(grcm_ipc_client::grcm_ipc_client SHARED IMPORTED)
    set_target_properties(grcm_ipc_client::grcm_ipc_client PROPERTIES
        IMPORTED_IMPLIB "${_grcm_prefix}/lib/grcm_ipc_client.lib"
        IMPORTED_LOCATION "${_grcm_prefix}/grcm_ipc_client.dll"
        INTERFACE_INCLUDE_DIRECTORIES "${_grcm_prefix}/include")
    unset(_grcm_file)
    unset(_grcm_prefix)
endif()
