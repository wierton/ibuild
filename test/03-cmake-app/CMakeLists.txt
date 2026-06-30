cmake_minimum_required(VERSION 3.10)
project(ibuild_example_cmake C)

add_library(greet STATIC
	src/greet.c
)
target_include_directories(greet PUBLIC
	${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_executable(greet_app
	src/main.c
)
target_link_libraries(greet_app PRIVATE greet)
