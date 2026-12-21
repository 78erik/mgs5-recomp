# mgs5 - ReXGlue Recompiled Project
#
# The SDK package provides rexglue_project and the rexglue_setup_* functions.

cmake_minimum_required(VERSION 3.25)
project(mgs5 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if (REXSDK_DIR)
  add_subdirectory("${REXSDK_DIR}" rexglue-sdk)
else ()
  find_package(rexglue 0.11.0 REQUIRED CONFIG)
endif ()
rexglue_project(mgs5 OUTPUT_DIR generated/default)

# Host sources. src/main.cpp stays on the executable.
set(MGS5_HOST_SOURCES src/mgs5_hooks.cpp)

# OBJECT and never STATIC, an archive drops the REX_EXPORT symbols.
add_library(mgs5_common OBJECT ${MGS5_HOST_SOURCES})
rexglue_setup_host_library(mgs5_common)

if (WIN32)
  add_executable(mgs5 WIN32 src/main.cpp)
else ()
  add_executable(mgs5 src/main.cpp)
endif ()

rexglue_setup_target(mgs5)
target_link_libraries(mgs5 PRIVATE mgs5_common)

# Copy local runtime resources next to the executable.
add_custom_command(TARGET mgs5 POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/gamecontrollerdb.txt"
    "$<TARGET_FILE_DIR:mgs5>/gamecontrollerdb.txt"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/mgs5.toml"
    "$<TARGET_FILE_DIR:mgs5>/mgs5.toml"
)
