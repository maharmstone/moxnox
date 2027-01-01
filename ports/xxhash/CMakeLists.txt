project(xxhash VERSION 0.8.3)

add_library(xxhash SHARED
    repo/xxhash.c
)

target_compile_options(xxhash PRIVATE ${USERSPACE_CFLAGS} -fvisibility=default)
target_include_directories(xxhash PUBLIC repo)

install(TARGETS xxhash DESTINATION ${CMAKE_INSTALL_PREFIX}/lib)

install(FILES repo/xxhash.h repo/xxh3.h DESTINATION ${CMAKE_INSTALL_PREFIX}/include)

set(PREFIX "")
set(EXECPREFIX "\${prefix}")
set(INCLUDEDIR "\${prefix}/include")
set(LIBDIR "\${exec_prefix}/lib")
set(VERSION ${PROJECT_VERSION})
configure_file(repo/libxxhash.pc.in ${CMAKE_CURRENT_BINARY_DIR}/libxxhash.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/libxxhash.pc DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/pkgconfig)

add_executable(xxhsum
    repo/xxhash.c
    repo/cli/xxhsum.c
    repo/cli/xsum_os_specific.c
    repo/cli/xsum_arch.c
    repo/cli/xsum_output.c
    repo/cli/xsum_sanity_check.c
    repo/cli/xsum_bench.c
)

if(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
    target_sources(xxhsum PRIVATE repo/xxh_x86dispatch.c)
    target_compile_definitions(xxhsum PRIVATE XXHSUM_DISPATCH=1)
endif()

target_compile_options(xxhsum PRIVATE ${USERSPACE_CFLAGS} -Wno-unused-parameter)
target_include_directories(xxhsum PRIVATE repo)
target_link_libraries(xxhsum PRIVATE moxnox)

install(TARGETS xxhsum DESTINATION ${CMAKE_INSTALL_PREFIX}/bin
    ARCHIVE EXCLUDE_FROM_ALL
)

foreach(alias xxh32sum xxh64sum xxh128sum xxh3sum)
    install(CODE "file(CREATE_LINK xxhsum.exe \"\$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/bin/${alias}.exe\" SYMBOLIC)")
endforeach()
