cmake_minimum_required(VERSION 3.20.0)
project(test LANGUAGES C)

find_package(Tiff CONFIG REQUIRED)

add_executable(test test.c)
target_include_directories(test PRIVATE ${TIFF_INCLUDE_DIR})
target_link_libraries(test PRIVATE ${TIFF_LIBRARIES})
