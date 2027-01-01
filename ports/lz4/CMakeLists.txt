project(lz4 VERSION 1.11.1)

add_library(lz4_objs OBJECT
    repo/lib/lz4.c
    repo/lib/lz4frame.c
    repo/lib/lz4hc.c
    repo/lib/xxhash.c
)

target_compile_definitions(lz4_objs PUBLIC XXH_NAMESPACE=LZ4_)
target_compile_definitions(lz4_objs PRIVATE LZ4F_MULTITHREAD=1)
target_compile_options(lz4_objs PRIVATE ${USERSPACE_CFLAGS} -fvisibility=default -Wno-sign-conversion)
target_include_directories(lz4_objs PUBLIC repo/lib)

if(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
    target_compile_options(lz4_objs PRIVATE -Wa,-mbranches-within-32B-boundaries)
endif()

add_library(lz4 SHARED $<TARGET_OBJECTS:lz4_objs>)
target_include_directories(lz4 PUBLIC repo/lib)
target_link_libraries(lz4 PRIVATE moxnox)

install(TARGETS lz4 DESTINATION ${CMAKE_INSTALL_PREFIX}/lib)

install(FILES repo/lib/lz4.h repo/lib/lz4hc.h repo/lib/lz4frame.h DESTINATION ${CMAKE_INSTALL_PREFIX}/include)

set(PREFIX "")
set(INCLUDEDIR "\${prefix}/include")
set(LIBDIR "\${prefix}/lib")
set(VERSION ${PROJECT_VERSION})
configure_file(repo/lib/liblz4.pc.in ${CMAKE_CURRENT_BINARY_DIR}/liblz4.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/liblz4.pc DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/pkgconfig)

add_executable(lz4cli
    repo/programs/bench.c
    repo/programs/lorem.c
    repo/programs/lz4cli.c
    repo/programs/lz4io.c
    repo/programs/util.c
    repo/programs/threadpool.c
    repo/programs/timefn.c
    $<TARGET_OBJECTS:lz4_objs>
)

set_target_properties(lz4cli PROPERTIES OUTPUT_NAME lz4)

target_compile_definitions(lz4cli PRIVATE XXH_NAMESPACE=LZ4_ LZ4IO_MULTITHREAD)
target_compile_options(lz4cli PRIVATE ${USERSPACE_CFLAGS} -Wno-sign-conversion)
target_include_directories(lz4cli PRIVATE repo/programs repo/lib)
target_link_libraries(lz4cli PRIVATE moxnox)

install(TARGETS lz4cli DESTINATION ${CMAKE_INSTALL_PREFIX}/bin
    ARCHIVE EXCLUDE_FROM_ALL
)

foreach(alias lz4c lz4cat unlz4)
    install(CODE "file(CREATE_LINK lz4.exe \"\$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/bin/${alias}.exe\" SYMBOLIC)")
endforeach()
