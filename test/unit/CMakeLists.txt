# CMake build for the libtiff unit tests (Google Test)
#
# Each test_<name>.cpp is built into the unit_<name> executable, linked
# against tiff_unit (a static archive exposing the library internals), or,
# for black-box tests of the public API, against the regular tiff library.

# Warnings for the unit tests.  cmake/CompilerChecks.cmake applies the
# extra-warnings and fatal-warnings options to C sources only; apply their
# equivalents to the C++ test sources here.
set(tiff_unit_warnings)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR
   CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  list(APPEND tiff_unit_warnings -Wall)
  if(extra-warnings)
    list(APPEND tiff_unit_warnings -Wextra)
  endif()
  if(fatal-warnings)
    list(APPEND tiff_unit_warnings -Werror)
  endif()
  # GCC 11 reports false -Wstringop-overread warnings inside libstdc++'s
  # std::vector::insert when optimising (Ubuntu 22.04 Release CI build);
  # GCC 13 does not.
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND
     CMAKE_CXX_COMPILER_VERSION VERSION_LESS 13)
    list(APPEND tiff_unit_warnings -Wno-stringop-overread)
  endif()
endif()

# tiff_test_support provides the shared helpers (in-memory TIFF, diagnostic
# capture, diagnostic checks) used by all the unit tests.  It uses only the
# public API and takes just the libtiff and Google Test headers: each test
# executable links either tiff_unit or tiff to provide the library, so that
# black-box tests do not pull in the internals archive.
# The Google Test headers (but not the library: every test executable
# links GTest::gtest through GTest::gtest_main, which resolves the support
# code's references at final link, and listing the library twice draws a
# duplicate-library warning from the Apple linker).
add_library(tiff_test_support STATIC tiff_test_support.cpp raw_tiff.cpp
            tiff_image_compare.cpp)
# Distributed test data, used by the image helpers (tiff_image_compare.cpp)
# only, so the definitions stay private to the support library.
target_compile_definitions(tiff_test_support PRIVATE
    TIFFTEST_IMAGES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../images"
    TIFFTEST_REFS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../refs")
target_include_directories(tiff_test_support PUBLIC
                           ${CMAKE_CURRENT_SOURCE_DIR}
                           $<TARGET_PROPERTY:tiff,INTERFACE_INCLUDE_DIRECTORIES>
                           $<TARGET_PROPERTY:GTest::gtest,INTERFACE_INCLUDE_DIRECTORIES>)
# Carry GTest's usage definitions too: when gtest is a shared library (the
# vcpkg default on Windows), code using it must see
# GTEST_LINKED_AS_SHARED_LIBRARY so that its symbols are dllimport;
# without it the support objects define them locally and the final link
# fails with duplicate symbols (LNK2005).
target_compile_definitions(tiff_test_support PRIVATE
                           $<TARGET_PROPERTY:GTest::gtest,INTERFACE_COMPILE_DEFINITIONS>)
target_compile_features(tiff_test_support PUBLIC cxx_std_20)
target_compile_options(tiff_test_support PRIVATE ${tiff_unit_warnings})
set_target_properties(tiff_test_support PROPERTIES
                      CXX_STANDARD 20
                      CXX_STANDARD_REQUIRED ON
                      UNITY_BUILD OFF)

# The black-box test executables, and the tools the tool suites spawn as
# child processes, load the just-built tiff DLL on Windows and Cygwin;
# prepend its directory to the PATH of each such test (the retired
# TiffTest.cmake wrapper used to do this for the old harness).  The
# white-box tests link the static tiff_unit archive and need no help.
if(WIN32)
  string(REPLACE ";" "\\;" tiff_test_path_rest "$ENV{PATH}")
  set(tiff_test_path_env
      "PATH=$<TARGET_FILE_DIR:tiff>\\;${tiff_test_path_rest}")
elseif(CYGWIN)
  set(tiff_test_path_env "PATH=$<TARGET_FILE_DIR:tiff>:$ENV{PATH}")
endif()

# tiff_unit_test(<name>) builds unit_<name> from test_<name>.cpp and
# registers it with CTest under the "unit" label.
function(tiff_unit_test name)
  add_executable(unit_${name} test_${name}.cpp)
  # GTest::gtest_main carries GTest::gtest in its interface; listing both
  # would put libgtest.a on the link line twice, which the Apple linker
  # warns about.
  target_link_libraries(unit_${name} PRIVATE
                        tiff_test_support tiff_unit tiff_port GTest::gtest_main)
  target_compile_features(unit_${name} PRIVATE cxx_std_20)
  target_compile_options(unit_${name} PRIVATE ${tiff_unit_warnings})
  set_target_properties(unit_${name} PROPERTIES
                        CXX_STANDARD 20
                        CXX_STANDARD_REQUIRED ON
                        UNITY_BUILD OFF)
  add_test(NAME unit_${name} COMMAND unit_${name})
  set_tests_properties(unit_${name} PROPERTIES LABELS unit)
endfunction()

# tiff_public_test(<name>) builds unit_<name> from test_<name>.cpp as a
# black-box test: it links the regular tiff library rather than tiff_unit,
# so only the public API is available.  Registered under the "unit" label.
function(tiff_public_test name)
  add_executable(unit_${name} test_${name}.cpp)
  # As above: GTest::gtest comes through GTest::gtest_main.
  target_link_libraries(unit_${name} PRIVATE
                        tiff_test_support tiff GTest::gtest_main)
  target_compile_features(unit_${name} PRIVATE cxx_std_20)
  target_compile_options(unit_${name} PRIVATE ${tiff_unit_warnings})
  set_target_properties(unit_${name} PROPERTIES
                        CXX_STANDARD 20
                        CXX_STANDARD_REQUIRED ON
                        UNITY_BUILD OFF)
  add_test(NAME unit_${name} COMMAND unit_${name})
  set_tests_properties(unit_${name} PROPERTIES LABELS unit)
  if(tiff_test_path_env)
    set_property(TEST unit_${name} APPEND PROPERTY ENVIRONMENT
                 "${tiff_test_path_env}")
  endif()
endfunction()

tiff_unit_test(sanity)
tiff_unit_test(support)
tiff_unit_test(swab)
tiff_unit_test(hash_set)
tiff_unit_test(aux)
tiff_unit_test(dirread_internals)
tiff_unit_test(dirread)
tiff_unit_test(field_roundtrip)

tiff_public_test(public_sanity)
tiff_public_test(raw_tiff)
tiff_public_test(api_signatures)
tiff_public_test(open)
tiff_public_test(open_options)
tiff_public_test(error)
tiff_public_test(get_set_field)
tiff_public_test(field_info)
tiff_public_test(custom_tags)
tiff_public_test(query)
tiff_public_test(size)
# The library's default strip size is configurable (TIFF_DEFAULT_STRIP_SIZE);
# tell the test the configured value.  When strip chopping is disabled the
# variable is unset and the test falls back to the library's own 8192.
if(STRIP_SIZE_DEFAULT)
  target_compile_definitions(unit_size PRIVATE
                             TIFFTEST_STRIP_SIZE_DEFAULT=${STRIP_SIZE_DEFAULT})
endif()
tiff_public_test(scanline_io)
tiff_public_test(strip_io)
tiff_public_test(tile_io)
tiff_public_test(directory)
# With defer-strile-load the strile arrays of every open are validated on
# first access rather than at open; tell the test which to expect.
if(DEFER_STRILE_LOAD)
  target_compile_definitions(unit_directory PRIVATE TIFFTEST_DEFER_STRILE_LOAD)
endif()
tiff_public_test(custom_directory)
tiff_public_test(dirread_types)
tiff_public_test(dirread_malformed)
tiff_public_test(dirread_striles)
tiff_public_test(dirwrite_robustness)
tiff_public_test(rgba)
tiff_public_test(getimage_formats)
tiff_public_test(getimage_orientation)
tiff_public_test(getimage_robustness)
tiff_public_test(color)
tiff_public_test(codec)
tiff_public_test(codec_dumpmode)
tiff_public_test(codec_fax)
tiff_public_test(codec_jpeg)
# 12-bit JPEG: libjpeg-turbo >= 3.0 dual mode, or a separate libjpeg12
if(HAVE_JPEGTURBO_DUAL_MODE_8_12 OR JPEG_DUAL_MODE_8_12)
  target_compile_definitions(unit_codec_jpeg PRIVATE TIFFTEST_HAVE_JPEG12)
endif()
tiff_public_test(codec_lerc)
if(JBIG_SUPPORT)
  tiff_unit_test(codec_jbig)
endif()
tiff_public_test(codec_luv)
tiff_public_test(codec_lzma)
tiff_public_test(codec_lzw)
tiff_public_test(codec_next)
tiff_public_test(codec_packbits)
tiff_public_test(codec_pixarlog)
tiff_public_test(codec_predict)
tiff_public_test(codec_thunder)
tiff_public_test(codec_webp)
tiff_public_test(codec_zip)
tiff_public_test(codec_zstd)
tiff_public_test(memory)
# The C++ stream interface (TIFFStreamOpen) lives in the tiffxx library.
if(CXX_SUPPORT)
  tiff_public_test(stream)
  target_link_libraries(unit_stream PRIVATE tiffxx)
endif()
# The tool subprocess suites drive the command-line tools as child
# processes, so they need the tools to be built.
if(tiff-tools)
  tiff_public_test(tool_tiffcp)
  target_compile_definitions(unit_tool_tiffcp PRIVATE
                             TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:tiffcp>")
  # The suite also drives tiffsplit (split/join pipeline) and thumbnail.
  add_dependencies(unit_tool_tiffcp tiffcp tiffsplit thumbnail)
  tiff_public_test(tool_tiffdump)
  target_compile_definitions(unit_tool_tiffdump PRIVATE
                             TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:tiffdump>")
  add_dependencies(unit_tool_tiffdump tiffdump)
  tiff_public_test(tool_tiffinfo)
  target_compile_definitions(unit_tool_tiffinfo PRIVATE
                             TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:tiffinfo>")
  add_dependencies(unit_tool_tiffinfo tiffinfo)
  tiff_public_test(tool_tiffsplit)
  target_compile_definitions(unit_tool_tiffsplit PRIVATE
                             TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:tiffsplit>")
  add_dependencies(unit_tool_tiffsplit tiffsplit)
  tiff_public_test(tool_tiff2rgba)
  target_compile_definitions(unit_tool_tiff2rgba PRIVATE
                             TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:tiff2rgba>")
  add_dependencies(unit_tool_tiff2rgba tiff2rgba)
  tiff_public_test(tool_tiff2bw)
  target_compile_definitions(unit_tool_tiff2bw PRIVATE
                             TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:tiff2bw>")
  add_dependencies(unit_tool_tiff2bw tiff2bw)
  # The tiffcrop suite also drives tiffcp (tiled-bilevel pipeline).
  tiff_public_test(tool_tiffcrop)
  target_compile_definitions(unit_tool_tiffcrop PRIVATE
                             TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:tiffcrop>")
  add_dependencies(unit_tool_tiffcrop tiffcrop tiffcp)
  tiff_public_test(tool_tiff2ps)
  target_compile_definitions(unit_tool_tiff2ps PRIVATE
                             TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:tiff2ps>")
  add_dependencies(unit_tool_tiff2ps tiff2ps)
  # The tiff2pdf suite also drives tiffcp (JPEG passthrough inputs).
  tiff_public_test(tool_tiff2pdf)
  target_compile_definitions(unit_tool_tiff2pdf PRIVATE
                             TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:tiff2pdf>")
  add_dependencies(unit_tool_tiff2pdf tiff2pdf tiffcp)
  tiff_public_test(tool_ppm2tiff)
  target_compile_definitions(unit_tool_ppm2tiff PRIVATE
                             TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:ppm2tiff>")
  add_dependencies(unit_tool_ppm2tiff ppm2tiff)
  tiff_public_test(tool_fax2tiff)
  target_compile_definitions(unit_tool_fax2tiff PRIVATE
                             TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:fax2tiff>")
  add_dependencies(unit_tool_fax2tiff fax2tiff)
  tiff_public_test(tool_tiffmedian)
  target_compile_definitions(unit_tool_tiffmedian PRIVATE
                             TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:tiffmedian>")
  add_dependencies(unit_tool_tiffmedian tiffmedian)
endif()
# The addtiffo suite drives the contrib addtiffo tool, which is only built
# with the contrib directory.  The target is defined after this directory
# is processed, which the generator expression and dependency allow.
if(tiff-contrib)
  tiff_public_test(tool_addtiffo)
  target_compile_definitions(unit_tool_addtiffo PRIVATE
                             TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:addtiffo>")
  add_dependencies(unit_tool_addtiffo addtiffo)
endif()

# Check that every symbol in the linker map has a pin in test_api_signatures.cpp.
# check_api_pins.cmake is the portable port of check_api_pins.sh (which the
# Autotools harness uses), so the check needs no shell on the host.
add_test(NAME unit_api_pin_completeness
         COMMAND ${CMAKE_COMMAND}
                 -DMAP=${CMAKE_CURRENT_SOURCE_DIR}/../../libtiff/libtiff.map
                 -DPINS=${CMAKE_CURRENT_SOURCE_DIR}/test_api_signatures.cpp
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/check_api_pins.cmake)
set_tests_properties(unit_api_pin_completeness PROPERTIES LABELS unit)
