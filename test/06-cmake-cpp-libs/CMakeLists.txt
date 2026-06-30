cmake_minimum_required(VERSION 3.10)
project(ibuild_example_cpp_libraries CXX)

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)

add_library(model STATIC
	src/model.cpp
)
set_target_properties(model PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(model PUBLIC
	${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_library(formatter SHARED
	src/formatter.cpp
)
target_include_directories(formatter PUBLIC
	${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(formatter PRIVATE model)

add_executable(pipeline
	src/main.cpp
)
target_link_libraries(pipeline PRIVATE
	model
	formatter
	Threads::Threads
)
