# Top-level CMake project. Open THIS file in Qt Creator (File > Open File or Project).
#
# Each app is its own subfolder with its own CMakeLists.txt. Shared code lives in
# common/ and is included with relative paths, so apps need no extra setup.

cmake_minimum_required(VERSION 3.16)
project(scratchcpp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# JSON library. Ubuntu/Debian:  sudo apt install nlohmann-json3-dev
find_package(nlohmann_json 3 REQUIRED)
find_package(ZLIB REQUIRED)

# The shared headers aren't compiled by themselves; this target exists only so
# Qt Creator lists them in the project tree.
add_custom_target(common SOURCES
    common/ir.h
    common/blocks.h
    common/ir_parse.h
    common/zip_read.h
    common/bundle.h
)

add_subdirectory(s2ir)
add_subdirectory(ir2s)
add_subdirectory(ir2cpp)

# `ctest` (or Qt Creator's test runner) round-trips every project in tests/
enable_testing()
file(GLOB TEST_PROJECTS ${CMAKE_SOURCE_DIR}/tests/*.json ${CMAKE_SOURCE_DIR}/tests/*.sb3)
foreach(proj ${TEST_PROJECTS})
    get_filename_component(name ${proj} NAME_WE)
    add_test(NAME roundtrip_${name}
        COMMAND ${CMAKE_COMMAND} -E env
                S2IR=$<TARGET_FILE:s2ir> IR2S=$<TARGET_FILE:ir2s>
                sh ${CMAKE_SOURCE_DIR}/roundtrip.sh ${proj})
endforeach()
