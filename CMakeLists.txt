cmake_minimum_required(VERSION 3.10)
project(ibuild CXX)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_executable(ibuild
	src/main.cpp
	src/trace.cpp
	src/analyze.cpp
)

target_include_directories(ibuild PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/src
	${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(ibuild PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)
