project(popt VERSION 1.19)

set(SRC ${CMAKE_CURRENT_SOURCE_DIR}/repo)
set(GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN})

configure_file(config.h ${GEN}/config.h COPYONLY)

add_custom_command(
    OUTPUT ${GEN}/popthelp.c
    COMMAND cp ${SRC}/src/popthelp.c ${GEN}/
    COMMAND ${HOST_PATCH} -p0 -d ${GEN} < ${CMAKE_CURRENT_SOURCE_DIR}/moxnox.patch
    DEPENDS ${SRC}/src/popthelp.c ${CMAKE_CURRENT_SOURCE_DIR}/moxnox.patch
)

add_library(popt SHARED
    repo/src/popt.c
    repo/src/poptparse.c
    repo/src/poptconfig.c
    ${GEN}/popthelp.c
    repo/src/poptint.c
)

target_compile_definitions(popt PRIVATE HAVE_CONFIG_H POPT_SYSCONFDIR="/etc")

target_compile_options(popt PRIVATE ${USERSPACE_CFLAGS} -fvisibility=default
    -Wno-sign-conversion
    -Wno-conversion
    -Wno-unused-parameter
    -Wno-pointer-to-int-cast
    $<$<C_COMPILER_ID:GNU>:-Wno-calloc-transposed-args>
    $<$<C_COMPILER_ID:Clang>:-Wno-gnu-alignof-expression>
)

target_include_directories(popt PUBLIC repo/src)
target_include_directories(popt PRIVATE ${GEN})

target_link_libraries(popt PRIVATE libiconv moxnox)

install(TARGETS popt DESTINATION ${CMAKE_INSTALL_PREFIX}/lib)

install(FILES repo/src/popt.h DESTINATION ${CMAKE_INSTALL_PREFIX}/include)

set(prefix /)
set(exec_prefix /)
set(libdir /lib)
set(includedir /include)
set(VERSION ${PROJECT_VERSION})
set(LTLIBICONV -liconv)
configure_file(repo/popt.pc.in ${CMAKE_CURRENT_BINARY_DIR}/popt.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/popt.pc DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/pkgconfig)
