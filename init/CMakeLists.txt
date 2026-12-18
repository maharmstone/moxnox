cmake_minimum_required(VERSION 3.28)

project(init)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

enable_language(ASM)

add_executable(init
    src/init.cpp
    src/log.cpp
    src/sec.cpp
    src/services.cpp
    src/keyboard.cpp
)

target_sources(init PUBLIC FILE_SET CXX_MODULES FILES src/mod.cpp)

add_compile_definitions(_GLIBCXX_NO_ASSERTIONS JSON_NO_IO)

target_compile_options(init PRIVATE -fno-exceptions ${USERSPACE_CFLAGS})

target_link_libraries(init format unique_handle print evdev unicode pe pagesize unique_fd errno secctl timepage servctl)
target_link_libraries(init moxnox)
target_link_libraries(init nlohmann_json::nlohmann_json)

install(TARGETS init DESTINATION ${CMAKE_INSTALL_PREFIX}/bin
    COMPONENT core
    CXX_MODULES_BMI EXCLUDE_FROM_ALL
)
