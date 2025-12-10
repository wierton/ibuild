cmake_minimum_required(VERSION 3.10)
project(ibuild_trace CXX)

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_executable(ibuild_trace
	src/trace.cpp
)

target_include_directories(ibuild_trace PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

target_compile_options(ibuild_trace PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)

add_executable(ibuild_analyze
	src/analyze.cpp
)

target_compile_options(ibuild_analyze PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)
target_include_directories(ibuild_analyze PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)