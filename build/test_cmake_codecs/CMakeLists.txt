# Downstream test project: link an installed libtiff with
# find_package(Tiff CONFIG) and round-trip an image through every codec it
# was built with.  Unlike test_cmake, which only calls TIFFGetVersion(),
# this pulls the codec objects (and so every codec dependency) out of a
# static libtiff, so it fails if the installed package does not carry
# those dependencies to its consumers.

# ENVIRONMENT_MODIFICATION requires CMake 3.22.
cmake_minimum_required(VERSION 3.22)
project(test_codecs LANGUAGES C)

# A static libtiff built with a static libLerc needs the C++ linker, so
# enable C++ when a compiler is available.  The test itself is C, and does
# not need C++ otherwise.
include(CheckLanguage)
check_language(CXX)
if(CMAKE_CXX_COMPILER)
  enable_language(CXX)
endif()

find_package(Tiff CONFIG REQUIRED)

add_executable(test_codecs test_codecs.c)
target_link_libraries(test_codecs PRIVATE TIFF::tiff)

enable_testing()
add_test(NAME test_codecs COMMAND test_codecs
         WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
# Find a shared libtiff (a DLL on Windows) without installing it on PATH.
get_target_property(_tiff_type TIFF::tiff TYPE)
if(WIN32 AND _tiff_type STREQUAL "SHARED_LIBRARY")
  set_property(TEST test_codecs PROPERTY ENVIRONMENT_MODIFICATION
               "PATH=path_list_prepend:$<TARGET_FILE_DIR:TIFF::tiff>")
endif()
