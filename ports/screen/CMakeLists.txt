project(screen VERSION 4.9.1)

set(SRC ${CMAKE_CURRENT_SOURCE_DIR}/repo/src)
set(GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN})

configure_file(config.h ${GEN}/config.h COPYONLY)
configure_file(osdef.h ${GEN}/osdef.h COPYONLY)

set(PATCHED resize.c display.c window.c screen.c misc.c attacher.c acls.c pty.c)
set(PATCHED_SRCS)

foreach(f ${PATCHED})
    list(APPEND PATCHED_SRCS ${SRC}/${f})
    list(APPEND PATCHED_GEN ${GEN}/${f})
endforeach()

add_custom_command(
    OUTPUT ${PATCHED_GEN}
    COMMAND cp ${PATCHED_SRCS} ${GEN}/
    COMMAND ${HOST_PATCH} -p0 -d ${GEN} < ${CMAKE_CURRENT_SOURCE_DIR}/moxnox.patch
    DEPENDS ${PATCHED_SRCS} ${CMAKE_CURRENT_SOURCE_DIR}/moxnox.patch
)

add_custom_command(
    OUTPUT ${GEN}/term.h ${GEN}/kmapdef.c
    COMMAND ${CMAKE_COMMAND} -E env srcdir=${SRC} sh ${SRC}/term.sh
    WORKING_DIRECTORY ${GEN}
    DEPENDS ${SRC}/term.sh ${SRC}/term.c
    VERBATIM
)

add_custom_command(
    OUTPUT ${GEN}/tty.c
    COMMAND sh ${SRC}/tty.sh ${GEN}/tty.c
    DEPENDS ${SRC}/tty.sh
    VERBATIM
)

add_custom_command(
    OUTPUT ${GEN}/comm.h
    COMMAND ${CMAKE_COMMAND} -E env "CC=cc -I${CMAKE_CURRENT_SOURCE_DIR}/compat-include" srcdir=${SRC} sh ${SRC}/comm.sh
    WORKING_DIRECTORY ${GEN}
    DEPENDS ${SRC}/comm.sh ${SRC}/comm.c ${GEN}/config.h ${GEN}/osdef.h
    VERBATIM
)

add_executable(screen
    ${GEN}/screen.c
    repo/src/ansi.c
    repo/src/fileio.c
    repo/src/mark.c
    ${GEN}/misc.c
    ${GEN}/resize.c
    repo/src/socket.c
    repo/src/search.c
    ${GEN}/tty.c
    repo/src/term.c
    ${GEN}/window.c
    repo/src/utmp.c
    repo/src/loadav.c
    repo/src/putenv.c
    repo/src/help.c
    repo/src/termcap.c
    repo/src/input.c
    ${GEN}/attacher.c
    ${GEN}/pty.c
    repo/src/process.c
    ${GEN}/display.c
    repo/src/comm.c
    ${GEN}/kmapdef.c
    ${GEN}/acls.c
    repo/src/braille.c
    repo/src/braille_tsi.c
    repo/src/logfile.c
    repo/src/layer.c
    repo/src/list_generic.c
    repo/src/list_display.c
    repo/src/list_window.c
    repo/src/sched.c
    repo/src/teln.c
    repo/src/nethack.c
    repo/src/encoding.c
    repo/src/canvas.c
    repo/src/layout.c
    repo/src/viewport.c
    ${GEN}/term.h
    ${GEN}/comm.h
)

target_compile_definitions(screen PRIVATE
    ETCSCREENRC="/etc/screenrc"
    SCREENENCODINGS="/share/screen/utf8encodings"
    GIT_REV=""
)

target_compile_options(screen PRIVATE
    ${USERSPACE_CFLAGS}
    -std=gnu17
    -Wno-sign-conversion
    -Wno-conversion
    -Wno-missing-field-initializers
    -Wno-unused-parameter
    -Wno-sign-compare
    -Wno-unused-variable
    -Wno-implicit-fallthrough
    $<$<C_COMPILER_ID:Clang>:-Wno-deprecated-non-prototype>
)

target_include_directories(screen PRIVATE
    ${GEN}
    repo/src
    compat-include
)

target_link_libraries(screen PRIVATE tinfo moxnox)

install(TARGETS screen DESTINATION ${CMAKE_INSTALL_PREFIX}/bin
    ARCHIVE EXCLUDE_FROM_ALL
)

add_custom_command(
    OUTPUT ${GEN}/screenrc
    COMMAND ${HOST_SED} -e "/^deflogin /d" -e "/^bind [IO] login /d" -e "s/^#startup_message off/startup_message off/" ${SRC}/etc/etcscreenrc > ${GEN}/screenrc
    DEPENDS ${SRC}/etc/etcscreenrc
    VERBATIM
)

add_custom_target(screenrc ALL DEPENDS ${GEN}/screenrc)

install(FILES ${GEN}/screenrc DESTINATION ${CMAKE_INSTALL_PREFIX}/etc)
install(DIRECTORY repo/src/utf8encodings/ DESTINATION ${CMAKE_INSTALL_PREFIX}/share/screen/utf8encodings)
install(FILES repo/src/doc/screen.1 DESTINATION ${CMAKE_INSTALL_PREFIX}/share/man/man1)
