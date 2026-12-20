cmake_minimum_required(VERSION 3.20)

set(THIRDPARTY_ROOT "G:/tools/XenonRecomp/thirdparty")
set(XENONUTILS_ROOT "G:/tools/XenonRecomp/XenonUtils")

project(mgs5_recomp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

file(GLOB MGS5_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/mgs5/ppc_recomp.*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/mgs5/ppc_func_mapping.cpp"
)
list(APPEND MGS5_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/generated/mgs5/ppc_tail_helpers.cpp")

file(GLOB HLE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/hle/src/*.cpp"
)

add_executable(mgs5_recomp
    src/main.cpp
    src/hle_stubs.cpp
    ${HLE_SOURCES}
    ${MGS5_SOURCES}
)

target_include_directories(mgs5_recomp PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/mgs5"
    "${CMAKE_CURRENT_SOURCE_DIR}/hle/include"
    "${XENONUTILS_ROOT}"
    "${THIRDPARTY_ROOT}/simde"
)

target_link_libraries(mgs5_recomp PRIVATE
    "G:/tools/XenonRecomp/build/XenonUtils/XenonUtils.lib"
    "G:/tools/XenonRecomp/build/thirdparty/disasm/disasm.lib"
    "G:/tools/XenonRecomp/build/thirdparty/fmt/fmtd.lib"
)

target_compile_options(mgs5_recomp PRIVATE
    -Wno-unused-label
    -Wno-unused-variable
    /MT
)

target_link_options(mgs5_recomp PRIVATE "/MAP:G:/pro/recomp/build/mgs5_recomp.map" "/DYNAMICBASE:NO")
