project(rsync VERSION 3.5.2)

set(SRC ${CMAKE_CURRENT_SOURCE_DIR}/repo)
set(GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN})

find_program(HOST_AWK awk REQUIRED)

configure_file(config.h ${GEN}/config.h COPYONLY)
configure_file(rounding.h ${GEN}/rounding.h COPYONLY)

add_custom_command(
    OUTPUT ${GEN}/clientserver.c ${GEN}/syscall.c
    COMMAND cp ${SRC}/clientserver.c ${SRC}/syscall.c ${GEN}/
    COMMAND ${HOST_PATCH} -p0 -d ${GEN} < ${CMAKE_CURRENT_SOURCE_DIR}/moxnox.patch
    DEPENDS ${SRC}/clientserver.c ${SRC}/syscall.c ${CMAKE_CURRENT_SOURCE_DIR}/moxnox.patch
)

add_custom_command(
    OUTPUT ${GEN}/default-cvsignore.h
    COMMAND ${HOST_AWK} -f ${SRC}/define-from-md.awk -v hfile=default-cvsignore.h ${SRC}/rsync.1.md
    WORKING_DIRECTORY ${GEN}
    DEPENDS ${SRC}/define-from-md.awk ${SRC}/rsync.1.md
    VERBATIM
)

add_custom_command(
    OUTPUT ${GEN}/default-dont-compress.h
    COMMAND ${HOST_AWK} -f ${SRC}/define-from-md.awk -v hfile=default-dont-compress.h ${SRC}/rsync.1.md
    WORKING_DIRECTORY ${GEN}
    DEPENDS ${SRC}/define-from-md.awk ${SRC}/rsync.1.md
    VERBATIM
)

add_custom_command(
    OUTPUT ${GEN}/help-rsync.h
    COMMAND ${HOST_AWK} -f ${SRC}/help-from-md.awk -v hfile=help-rsync.h ${SRC}/rsync.1.md
    WORKING_DIRECTORY ${GEN}
    DEPENDS ${SRC}/help-from-md.awk ${SRC}/rsync.1.md
    VERBATIM
)

add_custom_command(
    OUTPUT ${GEN}/help-rsyncd.h
    COMMAND ${HOST_AWK} -f ${SRC}/help-from-md.awk -v hfile=help-rsyncd.h ${SRC}/rsync.1.md
    WORKING_DIRECTORY ${GEN}
    DEPENDS ${SRC}/help-from-md.awk ${SRC}/rsync.1.md
    VERBATIM
)

add_custom_command(
    OUTPUT ${GEN}/daemon-parm.h
    COMMAND ${HOST_AWK} -f ${SRC}/daemon-parm.awk ${SRC}/daemon-parm.txt
    WORKING_DIRECTORY ${GEN}
    DEPENDS ${SRC}/daemon-parm.awk ${SRC}/daemon-parm.txt
    VERBATIM
)

add_custom_command(
    OUTPUT ${GEN}/git-version.h
    COMMAND ${CMAKE_COMMAND} -E touch ${GEN}/git-version.h
    VERBATIM
)

set(PROTO_SRCS
    ${SRC}/access.c
    ${SRC}/acls.c
    ${SRC}/authenticate.c
    ${SRC}/backup.c
    ${SRC}/batch.c
    ${SRC}/checksum.c
    ${SRC}/chmod.c
    ${SRC}/cleanup.c
    ${SRC}/clientname.c
    ${SRC}/clientserver.c
    ${SRC}/compat.c
    ${SRC}/connection.c
    ${SRC}/delete.c
    ${SRC}/exclude.c
    ${SRC}/fileio.c
    ${SRC}/flist.c
    ${SRC}/generator.c
    ${SRC}/getfsdev.c
    ${SRC}/getgroups.c
    ${SRC}/hashtable.c
    ${SRC}/hlink.c
    ${SRC}/io.c
    ${SRC}/loadparm.c
    ${SRC}/log.c
    ${SRC}/main.c
    ${SRC}/match.c
    ${SRC}/niceness.c
    ${SRC}/options.c
    ${SRC}/params.c
    ${SRC}/pipe.c
    ${SRC}/progress.c
    ${SRC}/receiver.c
    ${SRC}/rounding.c
    ${SRC}/rsync.c
    ${SRC}/sender.c
    ${SRC}/socket.c
    ${SRC}/syscall.c
    ${SRC}/t_acl.c
    ${SRC}/t_chmod_secure.c
    ${SRC}/t_clean_fname.c
    ${SRC}/t_hashtable_overflow.c
    ${SRC}/t_iwildmatch.c
    ${SRC}/t_rename_secure.c
    ${SRC}/t_safe_arg.c
    ${SRC}/t_secure_relpath.c
    ${SRC}/t_stub.c
    ${SRC}/t_symlink_secure.c
    ${SRC}/t_unsafe.c
    ${SRC}/testrun.c
    ${SRC}/tls.c
    ${SRC}/token.c
    ${SRC}/trimslash.c
    ${SRC}/uidlist.c
    ${SRC}/usage.c
    ${SRC}/util1.c
    ${SRC}/util2.c
    ${SRC}/wildtest.c
    ${SRC}/xattrs.c
    ${SRC}/lib/compat.c
)

add_custom_command(
    OUTPUT ${GEN}/proto.h
    COMMAND rm -f proto.h
    COMMAND ${HOST_AWK} -f ${SRC}/mkproto.awk ${PROTO_SRCS} daemon-parm.h
    WORKING_DIRECTORY ${GEN}
    DEPENDS ${SRC}/mkproto.awk ${PROTO_SRCS} ${GEN}/daemon-parm.h
    VERBATIM
)

set(GEN_HEADERS
    ${GEN}/proto.h
    ${GEN}/daemon-parm.h
    ${GEN}/default-cvsignore.h
    ${GEN}/default-dont-compress.h
    ${GEN}/help-rsync.h
    ${GEN}/help-rsyncd.h
    ${GEN}/git-version.h
)

add_executable(rsync
    repo/flist.c
    repo/rsync.c
    repo/generator.c
    repo/receiver.c
    repo/cleanup.c
    repo/sender.c
    repo/exclude.c
    repo/util1.c
    repo/util2.c
    repo/checksum.c
    repo/match.c
    repo/log.c
    repo/backup.c
    repo/delete.c
    repo/main.c
    repo/options.c
    repo/io.c
    repo/compat.c
    repo/hlink.c
    repo/token.c
    repo/uidlist.c
    repo/socket.c
    repo/hashtable.c
    repo/usage.c
    repo/fileio.c
    repo/batch.c
    repo/clientname.c
    repo/chmod.c
    repo/acls.c
    repo/xattrs.c
    repo/progress.c
    repo/pipe.c
    repo/niceness.c
    repo/params.c
    repo/loadparm.c
    repo/access.c
    repo/connection.c
    repo/authenticate.c
    ${GEN}/clientserver.c
    ${GEN}/syscall.c
    repo/lib/wildmatch.c
    repo/lib/compat.c
    repo/lib/snprintf.c
    repo/lib/mdfour.c
    repo/lib/md5.c
    repo/lib/permstring.c
    repo/lib/pool_alloc.c
    repo/lib/sysacls.c
    repo/lib/sysxattrs.c
    repo/lib/acl.c
    ${GEN_HEADERS}
)

target_compile_definitions(rsync PRIVATE HAVE_CONFIG_H)

set(RSYNC_CFLAGS ${USERSPACE_CFLAGS}
    -Wno-sign-conversion
    -Wno-conversion
    -Wno-unused-parameter
    -Wno-unused-but-set-variable
    -Wno-pointer-to-int-cast
    -Wno-int-to-pointer-cast
)

target_compile_options(rsync PRIVATE ${RSYNC_CFLAGS})

target_include_directories(rsync PRIVATE
    ${GEN}
    repo
    compat-include
)
target_include_directories(rsync SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../openssl/repo/include)

target_link_libraries(rsync PRIVATE popt libiconv xxhash lz4 zstd libcrypto zlib moxnox)

add_library(rsync_rounding_check OBJECT repo/rounding.c ${GEN_HEADERS})
target_compile_definitions(rsync_rounding_check PRIVATE HAVE_CONFIG_H EXTRA_ROUNDING=1)
target_compile_options(rsync_rounding_check PRIVATE ${RSYNC_CFLAGS})
target_include_directories(rsync_rounding_check PRIVATE ${GEN} repo compat-include)
target_include_directories(rsync_rounding_check SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../openssl/repo/include)
target_link_libraries(rsync_rounding_check PRIVATE popt libiconv xxhash lz4 zstd libcrypto zlib)
add_dependencies(rsync rsync_rounding_check)

install(TARGETS rsync DESTINATION ${CMAKE_INSTALL_PREFIX}/bin
    ARCHIVE EXCLUDE_FROM_ALL
)
