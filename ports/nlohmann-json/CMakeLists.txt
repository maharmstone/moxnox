set(JSON_BuildTests OFF)
set(JSON_Install ON)
set(JSON_SystemInclude ON)

add_subdirectory(repo)

add_custom_target(nlohmann-json)
