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
                           $<TARGET_PROPERTY:tiff,INTERFACE_INCLUDE_DIRECTORIES>)
# As system headers, as for targets linking GTest::gtest directly, so that
# warnings in the Google Test headers (for example, from newer Clang
# releases) are not reported against the tests.
target_include_directories(tiff_test_support SYSTEM PUBLIC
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
tiff_public_test(rational)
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
# The strip chopping tests size their images from the configured strip size.
if(STRIP_SIZE_DEFAULT)
  target_compile_definitions(unit_dirread_striles PRIVATE
                             TIFFTEST_STRIP_SIZE_DEFAULT=${STRIP_SIZE_DEFAULT})
endif()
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
# 16-bit lossless JPEG: libjpeg-turbo >= 3.0
if(HAVE_JPEGTURBO_LOSSLESS_16)
  target_compile_definitions(unit_codec_jpeg PRIVATE TIFFTEST_HAVE_JPEG16)
endif()
# 13- to 15-bit data precision in 16-bit lossless JPEG: libjpeg-turbo >= 3.1
if(HAVE_JPEGTURBO_LOSSLESS_16_ANY_PRECISION)
  target_compile_definitions(unit_codec_jpeg PRIVATE
    TIFFTEST_HAVE_JPEG16_ANY_PRECISION)
endif()
tiff_public_test(codec_lerc)
if(JBIG_SUPPORT)
  tiff_unit_test(codec_jbig)
  # The TIFF-FX tests encode their data with jbig-kit directly.
  target_link_libraries(unit_codec_jbig PRIVATE JBIG::JBIG)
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
# processes, so they need the tools to be built.  They link nothing but
# the public library, so they are built into one program, unit_tools, to
# save linking a program per tool.  Each suite is still registered as its
# own test, unit_tool_<tool>, by filtering on the GoogleTest suite names
# found in its source file, so the suites run in parallel as before.
if(tiff-tools)
  # The number parsing and other functions shared by the tools.
  tiff_public_test(tools_common)
  target_sources(unit_tools_common PRIVATE tools_common.c)
  target_include_directories(unit_tools_common PRIVATE
                             ${CMAKE_CURRENT_SOURCE_DIR}/../../tools)
  tiff_target_compile_as_cxx(unit_tools_common)

  set(tiff_tool_suites
      tiffcp tiffdump tiffinfo tiffsplit tiff2rgba tiff2bw tiffcrop tiff2ps
      tiff2pdf ppm2tiff fax2tiff tiffmedian pal2rgb tiffcmp tiffset
      tiffdither raw2tiff rgb2ycbcr thumbnail fax2ps)
  # tiffgt is only built with OpenGL and GLUT; its suite tests the
  # argument checks that run before the viewer needs a display.
  if(OPENGL_SUPPORT)
    list(APPEND tiff_tool_suites tiffgt)
  endif()

  set(tiff_tool_sources)
  foreach(tool IN LISTS tiff_tool_suites)
    list(APPEND tiff_tool_sources test_tool_${tool}.cpp)
  endforeach()
  add_executable(unit_tools ${tiff_tool_sources})
  target_link_libraries(unit_tools PRIVATE
                        tiff_test_support tiff GTest::gtest_main)
  target_compile_features(unit_tools PRIVATE cxx_std_20)
  target_compile_options(unit_tools PRIVATE ${tiff_unit_warnings})
  set_target_properties(unit_tools PROPERTIES
                        CXX_STANDARD 20
                        CXX_STANDARD_REQUIRED ON
                        UNITY_BUILD OFF)
  # Every tool is built in the same directory.  The tiffcp suite also
  # drives tiffsplit and thumbnail, and the tiffcrop and tiff2pdf suites
  # also drive tiffcp.
  target_compile_definitions(unit_tools PRIVATE
                             TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:tiffcp>")
  # 16-bit lossless JPEG: libjpeg-turbo >= 3.0
  if(HAVE_JPEGTURBO_LOSSLESS_16)
    target_compile_definitions(unit_tools PRIVATE TIFFTEST_HAVE_JPEG16)
  endif()
  add_dependencies(unit_tools ${tiff_tool_suites})

  # The suite names come from the TEST, TEST_F and TEST_P definitions in
  # each source file; a value-parameterized suite is run as
  # <prefix>/<suite>.  Rerun CMake when a source file changes, so that a
  # new suite is registered.
  set(tiff_tool_filters)
  foreach(tool IN LISTS tiff_tool_suites)
    set(source ${CMAKE_CURRENT_SOURCE_DIR}/test_tool_${tool}.cpp)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${source})
    file(STRINGS ${source} definitions
         REGEX "^(TEST|TEST_F|TEST_P)\\([A-Za-z0-9_]+")
    set(suites)
    foreach(definition IN LISTS definitions)
      string(REGEX REPLACE "^TEST(_F|_P)?\\(([A-Za-z0-9_]+).*" "\\2" suite
             "${definition}")
      list(APPEND suites ${suite})
    endforeach()
    list(REMOVE_DUPLICATES suites)
    if(NOT suites)
      message(FATAL_ERROR "No GoogleTest suites found in ${source}")
    endif()
    set(filter)
    foreach(suite IN LISTS suites)
      list(APPEND filter "${suite}.*" "*/${suite}.*")
    endforeach()
    list(JOIN filter ":" filter)
    list(APPEND tiff_tool_filters ${filter})
    add_test(NAME unit_tool_${tool}
             COMMAND unit_tools --gtest_filter=${filter})
    set_tests_properties(unit_tool_${tool} PROPERTIES LABELS unit)
    if(tiff_test_path_env)
      set_property(TEST unit_tool_${tool} APPEND PROPERTY ENVIRONMENT
                   "${tiff_test_path_env}")
    endif()
  endforeach()
  # Run anything the filters above missed (for example a test defined
  # through a macro), so that no test is silently left out.
  list(JOIN tiff_tool_filters ":" tiff_tool_filters)
  add_test(NAME unit_tool_other
           COMMAND unit_tools --gtest_filter=-${tiff_tool_filters})
  set_tests_properties(unit_tool_other PROPERTIES LABELS unit)
  if(tiff_test_path_env)
    set_property(TEST unit_tool_other APPEND PROPERTY ENVIRONMENT
                 "${tiff_test_path_env}")
  endif()
endif()
# The addtiffo and iptcutil suites drive contrib tools, which are only
# built with the contrib directory.  The targets are defined after this
# directory is processed, which the generator expressions and dependencies
# allow.
if(tiff-contrib)
  foreach(tool addtiffo iptcutil)
    tiff_public_test(tool_${tool})
    target_compile_definitions(unit_tool_${tool} PRIVATE
                               TIFFTEST_TOOLS_DIR="$<TARGET_FILE_DIR:${tool}>")
    add_dependencies(unit_tool_${tool} ${tool})
  endforeach()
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
