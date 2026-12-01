cmake_minimum_required(VERSION 3.21)
project(MC_b173_Storage VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(mc_b173_storage STATIC
    src/checksum.cpp
    src/inflate.cpp
    src/deflate.cpp
    src/nbt.cpp
    src/region.cpp
    src/schema.cpp
)

target_include_directories(mc_b173_storage
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
)

if(MSVC)
    target_compile_options(mc_b173_storage PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(mc_b173_storage PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

enable_testing()

add_executable(test_c_abi tests/test_c_abi.c)
target_link_libraries(test_c_abi PRIVATE mc_b173_storage)
if(NOT MSVC)
    target_compile_options(test_c_abi PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME c_abi_boundary COMMAND test_c_abi)

add_executable(test_compression_nbt tests/test_compression_nbt.cpp)
target_link_libraries(test_compression_nbt PRIVATE mc_b173_storage)
if(NOT MSVC)
    target_compile_options(test_compression_nbt PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME compression_and_nbt COMMAND test_compression_nbt)

add_executable(test_region_world tests/test_region_world.cpp)
target_link_libraries(test_region_world PRIVATE mc_b173_storage)
if(NOT MSVC)
    target_compile_options(test_region_world PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME region_and_world_schema COMMAND test_region_world)

add_executable(test_inspect tests/test_inspect.cpp)
target_link_libraries(test_inspect PRIVATE mc_b173_storage)
if(NOT MSVC)
    target_compile_options(test_inspect PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME visual_terminal_inspector COMMAND test_inspect --auto)