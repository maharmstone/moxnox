set(CMAKE_TRY_COMPILE_TARGET_TYPE EXECUTABLE)

set(GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN}/include/curl)

function(curl_read var path)
    file(READ ${path} _out)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${path})
    set(${var} "${_out}" PARENT_SCOPE)
endfunction()

function(curl_patch var old new)
    string(FIND "${${var}}" "${old}" _pos)
    if(_pos EQUAL -1)
        message(FATAL_ERROR "curl patch anchor not found: ${old}")
    endif()
    string(REPLACE "${old}" "${new}" _out "${${var}}")
    set(${var} "${_out}" PARENT_SCOPE)
endfunction()

curl_read(_curl_h repo/include/curl/curl.h)
curl_patch(_curl_h [=[#elif defined(_WIN32) || \
     (CURL_HAS_DECLSPEC_ATTRIBUTE(dllexport) && \]=] [=[#elif defined(_WIN32) || defined(__moxnox__) || \
     (CURL_HAS_DECLSPEC_ATTRIBUTE(dllexport) && \]=])
file(CONFIGURE OUTPUT ${GEN}/include/curl/curl.h CONTENT "${_curl_h}" @ONLY)

foreach(_h curlver.h easy.h header.h mprintf.h multi.h options.h stdcheaders.h
        system.h typecheck-gcc.h urlapi.h websockets.h)
    configure_file(repo/include/curl/${_h} ${GEN}/include/curl/${_h} COPYONLY)
endforeach()

file(MAKE_DIRECTORY ${GEN}/src)
curl_read(_terminal_c repo/src/terminal.c)
curl_patch(_terminal_c [=[#elif defined(TIOCGWINSZ)
    struct winsize ts;
    if(!ioctl(STDIN_FILENO, TIOCGWINSZ, &ts))]=] [=[#elif defined(__moxnox__)
    struct winsize ts;
    if(!tcgetwinsize(STDIN_FILENO, &ts))]=])
file(CONFIGURE OUTPUT ${GEN}/src/terminal.c CONTENT "${_terminal_c}" @ONLY)

include_directories(BEFORE ${GEN}/include)
list(APPEND CMAKE_REQUIRED_INCLUDES ${GEN}/include)

set(BUILD_SHARED_LIBS ON)
set(BUILD_STATIC_LIBS OFF)
set(BUILD_CURL_EXE ON)
set(BUILD_TESTING OFF)
set(BUILD_EXAMPLES OFF)
set(BUILD_LIBCURL_DOCS OFF)
set(BUILD_MISC_DOCS OFF)
set(ENABLE_CURL_MANUAL OFF)
set(CURL_USE_PKGCONFIG OFF)
set(PICKY_COMPILER OFF)

# so that debug builds do not become libcurl-d.dll
set(CMAKE_DEBUG_POSTFIX "")

set(CURL_DISABLE_LDAP ON)
set(CURL_DISABLE_LDAPS ON)
set(CURL_DISABLE_HSTS ON)
set(ENABLE_UNIX_SOCKETS OFF)

set(CURL_CA_BUNDLE "/etc/ssl/cert.pem" CACHE STRING "" FORCE)
set(CURL_CA_PATH "none" CACHE STRING "" FORCE)

list(APPEND CMAKE_C_IMPLICIT_LINK_DIRECTORIES
    ${CMAKE_BINARY_DIR}/ports/nghttp2
    ${CMAKE_BINARY_DIR}/ports/openssl
    ${CMAKE_BINARY_DIR}/ports/zlib
    ${CMAKE_BINARY_DIR}/ports/zstd
)

string(REGEX MATCHALL "-L[^ ]+" _curl_ldflag_dirs "${CMAKE_SHARED_LINKER_FLAGS}")
foreach(_dir IN LISTS _curl_ldflag_dirs)
    string(SUBSTRING "${_dir}" 2 -1 _dir)
    cmake_path(SET _dir NORMALIZE "${_dir}")
    list(APPEND CMAKE_C_IMPLICIT_LINK_DIRECTORIES ${_dir})
endforeach()
set(CMAKE_PROJECT_CURL_INCLUDE ${CMAKE_CURRENT_SOURCE_DIR}/project-include.cmake)

set(CURL_USE_OPENSSL ON)
set(OPENSSL_INCLUDE_DIR ${CMAKE_BINARY_DIR}/ports/openssl/gen/include)
set(OPENSSL_SSL_LIBRARY ${CMAKE_BINARY_DIR}/ports/openssl/libssl.dll.a)
set(OPENSSL_CRYPTO_LIBRARY ${CMAKE_BINARY_DIR}/ports/openssl/libcrypto.dll.a)

file(MAKE_DIRECTORY ${OPENSSL_INCLUDE_DIR})
add_library(OpenSSL::SSL SHARED IMPORTED)
set_target_properties(OpenSSL::SSL PROPERTIES
    IMPORTED_LOCATION ${CMAKE_BINARY_DIR}/ports/openssl/libssl.dll
    IMPORTED_IMPLIB ${OPENSSL_SSL_LIBRARY}
    INTERFACE_INCLUDE_DIRECTORIES ${OPENSSL_INCLUDE_DIR}
)
add_library(OpenSSL::Crypto SHARED IMPORTED)
set_target_properties(OpenSSL::Crypto PROPERTIES
    IMPORTED_LOCATION ${CMAKE_BINARY_DIR}/ports/openssl/libcrypto.dll
    IMPORTED_IMPLIB ${OPENSSL_CRYPTO_LIBRARY}
    INTERFACE_INCLUDE_DIRECTORIES ${OPENSSL_INCLUDE_DIR}
)

set(CURL_ZLIB ON)
set(ZLIB_LIBRARY ${CMAKE_BINARY_DIR}/ports/zlib/libz.dll.a)
set(ZLIB_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../zlib/repo)

set(CURL_ZSTD ON)
set(ZSTD_LIBRARY ${CMAKE_BINARY_DIR}/ports/zstd/libzstd.dll.a)
set(ZSTD_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../zstd/repo/lib)

set(USE_NGHTTP2 ON)
set(NGHTTP2_INCLUDE_DIR ${CMAKE_BINARY_DIR}/ports/nghttp2/gen/include)
set(NGHTTP2_LIBRARY ${CMAKE_BINARY_DIR}/ports/nghttp2/libnghttp2.dll.a)

set(CURL_BROTLI OFF)
set(USE_LIBIDN2 OFF)
set(CURL_USE_LIBPSL OFF)
set(CURL_USE_LIBSSH2 OFF)

set(CMAKE_MESSAGE_LOG_LEVEL NOTICE)
add_subdirectory(repo)

get_target_property(_curl_srcs curl SOURCES)
list(FIND _curl_srcs terminal.c _pos)
if(_pos EQUAL -1)
    message(FATAL_ERROR "curl: terminal.c not found in the tool's sources")
endif()
list(TRANSFORM _curl_srcs REPLACE "^terminal\\.c$" "${GEN}/src/terminal.c")
set_property(TARGET curl PROPERTY SOURCES ${_curl_srcs})

target_include_directories(libcurl_shared SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../openssl/repo/include)

target_include_directories(libcurl_shared BEFORE INTERFACE $<BUILD_INTERFACE:${GEN}/include>)
install(DIRECTORY ${GEN}/include/curl
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.h")

target_compile_options(libcurl_shared PRIVATE
    ${USERSPACE_CFLAGS}
    -Wno-sign-conversion
    -Wno-conversion
    -Wno-type-limits
    -Wno-unused-parameter
)

target_compile_options(curl PRIVATE
    ${USERSPACE_CFLAGS}
    -Wno-sign-conversion
    -Wno-shorten-64-to-32
)

cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR}
    CALL add_dependencies libcurl_shared libssl libcrypto nghttp2 zlib zstd)
