function(moxnox_curl_regenerate_config)
    set(_names)

    foreach(_lib IN LISTS LIBCURL_PC_LIBS_PRIVATE_LIST)
        if(_lib MATCHES "/")
            cmake_path(GET _lib STEM _lib)
            string(REGEX REPLACE "^lib" "" _lib "${_lib}")
        endif()

        list(APPEND _names "${_lib}")
    endforeach()

    list(REMOVE_DUPLICATES _names)

    set(LIBCURL_PC_LIBS_PRIVATE_LIST "${_names}")

    configure_package_config_file("CMake/curl-config.in.cmake"
        "${_project_config}"
        INSTALL_DESTINATION ${_install_cmake_dir}
        PATH_VARS CMAKE_INSTALL_INCLUDEDIR)

    set(CC gcc)
    configure_file("${PROJECT_SOURCE_DIR}/curl-config.in"
        "${PROJECT_BINARY_DIR}/curl-config" @ONLY)
endfunction()

cmake_language(DEFER CALL moxnox_curl_regenerate_config)
