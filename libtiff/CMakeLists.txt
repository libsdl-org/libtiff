# CMake build for libtiff
#
# Copyright © 2015 Open Microscopy Environment / University of Dundee
# Written by Roger Leigh <rleigh@codelibre.net>
#
# Permission to use, copy, modify, distribute, and sell this software and
# its documentation for any purpose is hereby granted without fee, provided
# that (i) the above copyright notices and this permission notice appear in
# all copies of the software and related documentation, and (ii) the names of
# Sam Leffler and Silicon Graphics may not be used in any advertising or
# publicity relating to the software without the specific, prior written
# permission of Sam Leffler and Silicon Graphics.
#
# THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
# EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
# WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
#
# IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
# ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
# OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
# WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
# LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
# OF THIS SOFTWARE.

# Generate headers
# and update configuration settings and package / version information.
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/tif_config.h.cmake.in
               ${CMAKE_CURRENT_BINARY_DIR}/tif_config.h
               @ONLY)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/tiffconf.h.cmake.in
               ${CMAKE_CURRENT_BINARY_DIR}/tiffconf.h
               @ONLY)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/tiffvers.h.cmake.in
               ${CMAKE_CURRENT_BINARY_DIR}/tiffvers.h
               @ONLY)

set(tiff_public_HEADERS
        tiff.h
        tiffio.h
        ${CMAKE_CURRENT_BINARY_DIR}/tiffvers.h
        ${CMAKE_CURRENT_BINARY_DIR}/tiffconf.h)

set(tiff_private_HEADERS
        t4.h
        tif_bytecursor.h
        tif_dir.h
        tif_predict.h
        tiff_bounds_safety.h
        tiffiop.h
        uvcode.h
        ${CMAKE_CURRENT_BINARY_DIR}/tif_config.h)


set(tiff_lib_SOURCES
        tif_aux.c
        tif_close.c
        tif_codec.c
        tif_color.c
        tif_compress.c
        tif_dir.c
        tif_dirinfo.c
        tif_dirread.c
        tif_dirwrite.c
        tif_dumpmode.c
        tif_error.c
        tif_extension.c
        tif_fax3.c
        tif_fax3sm.c
        tif_flush.c
        tif_getimage.c
        tif_hash_set.c
        tif_jbig.c
        tif_jpeg.c
        tif_jpeg_12.c
        tif_jpeg_16.c
        tif_lerc.c
        tif_luv.c
        tif_lzma.c
        tif_lzw.c
        tif_next.c
        tif_ojpeg.c
        tif_open.c
        tif_packbits.c
        tif_pixarlog.c
        tif_predict.c
        tif_print.c
        tif_rational.c
        tif_read.c
        tif_strip.c
        tif_swab.c
        tif_thunder.c
        tif_tile.c
        tif_version.c
        tif_warning.c
        tif_webp.c
        tif_write.c
        tif_zip.c
        tif_zstd.c)

add_library(tiff ${TIFF_BUILD_LIB_VALUE} libtiff.def)
add_library(TIFF::tiff ALIAS tiff)

target_sources(tiff PRIVATE
        ${tiff_public_HEADERS}
        ${tiff_private_HEADERS}
        ${tiff_lib_SOURCES})

if (CMAKE_VERSION VERSION_GREATER_EQUAL 3.16)
  set_property(SOURCE tif_jpeg.c tif_jpeg_12.c tif_jpeg_16.c PROPERTY SKIP_UNITY_BUILD_INCLUSION ON)
endif ()

# For all files (but tif_open.c, tif_unix.c and tif_win32.c), forbid the use
# of _TIFFmalloc/_TIFFfree and require the use of their "Ext" versions
target_compile_definitions(tiff PRIVATE TIFF_DO_NOT_USE_NON_EXT_ALLOC_FUNCTIONS)
set_property(SOURCE tif_open.c APPEND PROPERTY COMPILE_DEFINITIONS ALLOW_TIFF_NON_EXT_ALLOC_FUNCTIONS)

if(USE_WIN32_FILEIO)
  target_sources(tiff PRIVATE tif_win32.c)
  set_property(SOURCE tif_win32.c APPEND PROPERTY COMPILE_DEFINITIONS ALLOW_TIFF_NON_EXT_ALLOC_FUNCTIONS)
else()
  target_sources(tiff PRIVATE tif_unix.c)
  set_property(SOURCE tif_unix.c APPEND PROPERTY COMPILE_DEFINITIONS ALLOW_TIFF_NON_EXT_ALLOC_FUNCTIONS)
endif()

# Apply C++ compatibility mode if enabled
tiff_target_compile_as_cxx(tiff)

target_include_directories(tiff
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        ${TIFF_INCLUDES}
)

# Windows specific resource preparation
if (WIN32)
  message(STATUS "Include resource version information for LibTIFF")
  target_sources(tiff PRIVATE tif_win32_versioninfo.rc)
  source_group("Resource Files" FILES tif_win32_versioninfo.rc)
endif ()


# NOTE: tiff_unit copies the LINK_LIBRARIES of tiff after this block; link
# dependencies added to tiff below it will not reach tiff_unit.

# Dependency metadata for the installed package: tiff-config.cmake and
# libtiff-4.pc are both generated from these lists, which
# tiff_link_dependency() fills in, so each dependency is described once.
#
#   tiff_cmake_dependencies: packages that a static tiff-config.cmake must
#     find again (with find_dependency()) to recreate the imported targets
#     in the link interface of TIFF::tiff.  Packages with a find module in
#     cmake/ install that module alongside it.
#   tiff_requires_private: pkg-config modules for Requires.private.
#   tiff_libs_private_list: libraries with no pkg-config module, for
#     Libs.private.
set(tiff_cmake_dependencies "") # cmake list
set(tiff_requires_private "") # cmake string
set(tiff_libs_private_list "") # cmake list

# tiff_link_dependency(LINK <item>...
#                      [CMAKE <package> [<find_dependency() argument>...]]
#                      [PKGCONFIG <module> | LIBRARIES <library>...])
#
# Link <item>s privately into tiff, and record the dependency for the
# installed package metadata.  CMAKE names the package that defines the
# imported target (omit it when <item> is a plain library file).  PKGCONFIG
# names the dependency's pkg-config module; a dependency without one gives
# its LIBRARIES, which become -l flags in Libs.private.
function(tiff_link_dependency)
  cmake_parse_arguments(PARSE_ARGV 0 dep "" "PKGCONFIG" "LINK;CMAKE;LIBRARIES")
  if(NOT dep_LINK OR dep_UNPARSED_ARGUMENTS
     OR (dep_PKGCONFIG AND dep_LIBRARIES)
     OR NOT (dep_PKGCONFIG OR dep_LIBRARIES))
    message(FATAL_ERROR "tiff_link_dependency: invalid arguments: ${ARGV}")
  endif()
  target_link_libraries(tiff PRIVATE ${dep_LINK})
  if(dep_CMAKE)
    # "|" separates the package name from extra find_dependency()
    # arguments, as tiff-config.cmake expects.
    list(JOIN dep_CMAKE "|" _entry)
    list(APPEND tiff_cmake_dependencies "${_entry}")
    set(tiff_cmake_dependencies "${tiff_cmake_dependencies}" PARENT_SCOPE)
  endif()
  if(dep_PKGCONFIG)
    string(APPEND tiff_requires_private " ${dep_PKGCONFIG}")
    set(tiff_requires_private "${tiff_requires_private}" PARENT_SCOPE)
  else()
    list(APPEND tiff_libs_private_list ${dep_LIBRARIES})
    set(tiff_libs_private_list "${tiff_libs_private_list}" PARENT_SCOPE)
  endif()
endfunction()

# tiff_release_library(<variable> <prefix>)
#
# Set <variable> to the library a find module found as <prefix>_LIBRARY,
# for Libs.private.  pkg-config has no build configurations, so where the
# module found Debug and Release libraries (making <prefix>_LIBRARY an
# "optimized;...;debug;..." list), use the Release one.
function(tiff_release_library variable prefix)
  if(${prefix}_LIBRARY_RELEASE)
    set(${variable} "${${prefix}_LIBRARY_RELEASE}" PARENT_SCOPE)
  else()
    set(${variable} "${${prefix}_LIBRARY}" PARENT_SCOPE)
  endif()
endfunction()

if(ZIP_SUPPORT)
  tiff_link_dependency(LINK ZLIB::ZLIB CMAKE ZLIB PKGCONFIG zlib)
endif()
if(ZIP_SUPPORT AND LIBDEFLATE_SUPPORT)
  # libdeflate installs a pkg-config module from version 1.9.
  if(Deflate_VERSION_STRING VERSION_GREATER_EQUAL "1.9")
    tiff_link_dependency(LINK Deflate::Deflate CMAKE Deflate
                         PKGCONFIG libdeflate)
  else()
    tiff_release_library(_deflate_library Deflate)
    tiff_link_dependency(LINK Deflate::Deflate CMAKE Deflate
                         LIBRARIES "${_deflate_library}")
  endif()
endif()
if(JPEG_SUPPORT)
  # JPEGCodec.cmake prefers libjpeg-turbo's own package config and makes
  # JPEG::JPEG an ALIAS of its target; the export then names that target,
  # so the installed config must find the same package.
  get_target_property(_jpeg_aliased JPEG::JPEG ALIASED_TARGET)
  if(_jpeg_aliased MATCHES "^libjpeg-turbo::")
    set(_jpeg_package libjpeg-turbo CONFIG)
  else()
    set(_jpeg_package JPEG)
  endif()
  tiff_link_dependency(LINK JPEG::JPEG CMAKE ${_jpeg_package}
                       PKGCONFIG libjpeg)
  if(JPEG_DUAL_MODE_8_12 AND NOT HAVE_JPEGTURBO_DUAL_MODE_8_12)
    target_include_directories(tiff PRIVATE ${JPEG12_INCLUDE_DIR})
    # A separate 12-bit libjpeg is a library file, with no package.
    tiff_link_dependency(LINK ${JPEG12_LIBRARIES}
                         LIBRARIES ${JPEG12_LIBRARIES})
  endif()
endif()
if(JBIG_SUPPORT)
  # jbigkit installs no pkg-config module.
  tiff_release_library(_jbig_library JBIG)
  tiff_link_dependency(LINK JBIG::JBIG CMAKE JBIG
                       LIBRARIES "${_jbig_library}")
endif()
if(LERC_SUPPORT)
  # LERC installs a pkg-config module from version 4.0.
  if(LERC_VERSION_STRING VERSION_GREATER_EQUAL "4.0")
    tiff_link_dependency(LINK LERC::LERC CMAKE LERC PKGCONFIG Lerc)
  else()
    tiff_release_library(_lerc_library LERC)
    tiff_link_dependency(LINK LERC::LERC CMAKE LERC
                         LIBRARIES "${_lerc_library}")
  endif()
endif()
if(LZMA_SUPPORT)
  tiff_link_dependency(LINK liblzma::liblzma CMAKE liblzma
                       PKGCONFIG liblzma)
endif()
if(ZSTD_SUPPORT)
  tiff_link_dependency(LINK ZSTD::ZSTD CMAKE ZSTD PKGCONFIG libzstd)
endif()
if(WEBP_SUPPORT)
  tiff_link_dependency(LINK WebP::webp CMAKE WebP PKGCONFIG libwebp)
endif()
if(CMath_LIBRARY)
  tiff_link_dependency(LINK ${CMath_LIBRARIES}
                       LIBRARIES ${CMath_LIBRARIES})
endif()

# Static archive of the library sources, for the unit tests only.  Internal
# symbols are hidden from the shared library, so the tests link this instead.
# It is neither installed nor part of the default build.
if(TIFF_BUILD_UNITTESTS)
  add_library(tiff_unit STATIC EXCLUDE_FROM_ALL
              ${tiff_private_HEADERS}
              ${tiff_lib_SOURCES})
  if(USE_WIN32_FILEIO)
    target_sources(tiff_unit PRIVATE tif_win32.c)
  else()
    target_sources(tiff_unit PRIVATE tif_unix.c)
  endif()
  tiff_target_compile_as_cxx(tiff_unit)
  target_compile_definitions(tiff_unit PRIVATE TIFF_DO_NOT_USE_NON_EXT_ALLOC_FUNCTIONS)
  target_include_directories(tiff_unit
      PUBLIC
          $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
          $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>
      PRIVATE
          ${TIFF_INCLUDES}
  )
  # NOTE: LINK_LIBRARIES of tiff are copied here, so link dependencies added
  # to the tiff target after this point will not reach tiff_unit.
  get_target_property(tiff_link_libraries tiff LINK_LIBRARIES)
  if(tiff_link_libraries)
    target_link_libraries(tiff_unit PRIVATE ${tiff_link_libraries})
  endif()
  if(JPEG_SUPPORT AND JPEG_DUAL_MODE_8_12 AND NOT HAVE_JPEGTURBO_DUAL_MODE_8_12)
    # The libraries are carried over with LINK_LIBRARIES above.
    target_include_directories(tiff_unit PRIVATE ${JPEG12_INCLUDE_DIR})
  endif()
  set_target_properties(tiff_unit PROPERTIES UNITY_BUILD OFF)
endif()

set(tiff_libs_private_list "${tiff_libs_private_list}" PARENT_SCOPE)
set(tiff_requires_private "${tiff_requires_private}" PARENT_SCOPE)

set_target_properties(tiff PROPERTIES SOVERSION ${SO_COMPATVERSION})
set_target_properties(tiff PROPERTIES
                      MACHO_COMPATIBILITY_VERSION ${SO_MACHO_COMPATVERSION}
                      MACHO_CURRENT_VERSION ${SO_MACHO_VERSION})
if(MINGW)
  # This causes "-${SOVERSION}" to be added to shared libraries, so it matches
  # Autotools output as well.  This setting is already enabled on Cygwin/MSYS
  # by default.  We don't enable it for other Windows builds, as there is no
  # Autotools output to match there.
  set(CMAKE_SHARED_LIBRARY_NAME_WITH_VERSION 1)
endif()
if(NOT CYGWIN)
    # This property causes shared libraries on Linux to have the full version
    # encoded into their final filename.  We disable this on Cygwin because
    # it causes cygtiff-${TIFF_FULL_VERSION}.dll to be created when
    # cygtiff-${SOVERSION}.dll seems to be the default.
    set_target_properties(tiff PROPERTIES VERSION ${SO_VERSION})
endif()
if(HAVE_LD_VERSION_SCRIPT)
  if (CMAKE_VERSION GREATER_EQUAL 3.29 AND CMAKE_C_COMPILER_LINKER_ID STREQUAL "LLD" AND CMAKE_C_COMPILER_LINKER_VERSION GREATER_EQUAL 17)
    set_target_properties(tiff PROPERTIES LINK_FLAGS
                              "-Wl,--undefined-version -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/libtiff.map")
  else()
    set_target_properties(tiff PROPERTIES LINK_FLAGS
                              "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/libtiff.map")
  endif()
endif()

macro(set_framework_properties target_name headers_var)
  if(tiff-framework)
    set_target_properties(${target_name} PROPERTIES
      FRAMEWORK TRUE
      FRAMEWORK_VERSION "A"
      PRODUCT_BUNDLE_IDENTIFIER "com.gitlab.libtiff.libtiff_${target_name}"
      PUBLIC_HEADER "${${headers_var}}"
      XCODE_ATTRIBUTE_INSTALL_PATH "@rpath"
      XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY ""
      XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED "NO"
      XCODE_ATTRIBUTE_CODE_SIGNING_REQUIRED "NO"
      MACOSX_FRAMEWORK_IDENTIFIER "com.gitlab.libtiff.libtiff_${target_name}"
      MACOSX_FRAMEWORK_BUNDLE_VERSION "${LIBTIFF_VERSION_FULL}"
      MACOSX_FRAMEWORK_SHORT_VERSION_STRING "${LIBTIFF_RELEASE_VERSION}"
      MACOSX_RPATH TRUE)
  endif()
endmacro()

set_framework_properties(tiff tiff_public_HEADERS)

if(tiff-install)
  export(TARGETS tiff NAMESPACE TIFF:: FILE "${CMAKE_CURRENT_BINARY_DIR}/libtiffTargets.cmake")
  install(TARGETS tiff EXPORT TiffTargets
          RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
          LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
          ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
          FRAMEWORK DESTINATION ${CMAKE_INSTALL_LIBDIR})
  tiff_install_pdb(tiff)

  install(FILES ${tiff_public_HEADERS}
          DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

  set(TIFF_CONFIGDIR ${CMAKE_INSTALL_LIBDIR}/cmake/tiff)
  install(EXPORT TiffTargets
          FILE tiff-targets.cmake
          NAMESPACE TIFF::
          DESTINATION ${TIFF_CONFIGDIR}
  )

  include(CMakePackageConfigHelpers)
  write_basic_package_version_file(
    tiff-config-version.cmake
    VERSION ${LIBTIFF_VERSION}
    COMPATIBILITY SameMajorVersion)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/tiff-config-version.cmake DESTINATION ${TIFF_CONFIGDIR})

  # A static libtiff exports its dependencies' imported targets in the link
  # interface of TIFF::tiff, so tiff-config.cmake must recreate them with
  # find_dependency().  Install the find modules it needs from cmake/.
  if(tiff-static)
    set(TIFF_CONFIG_DEPENDENCIES "${tiff_cmake_dependencies}")
    foreach(dep IN LISTS tiff_cmake_dependencies)
      if(EXISTS "${PROJECT_SOURCE_DIR}/cmake/Find${dep}.cmake")
        install(FILES "${PROJECT_SOURCE_DIR}/cmake/Find${dep}.cmake"
                DESTINATION "${TIFF_CONFIGDIR}/modules")
      endif()
    endforeach()
    # Used by the find modules to pick the Debug and Release libraries.
    install(FILES "${PROJECT_SOURCE_DIR}/cmake/TiffLibraryConfigurations.cmake"
            DESTINATION "${TIFF_CONFIGDIR}/modules")
  else()
    set(TIFF_CONFIG_DEPENDENCIES "")
  endif()
  configure_file(${PROJECT_SOURCE_DIR}/cmake/tiff-config.cmake.in
                 ${CMAKE_CURRENT_BINARY_DIR}/tiff-config.cmake @ONLY)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/tiff-config.cmake DESTINATION ${TIFF_CONFIGDIR})
endif()

if(CXX_SUPPORT)
  set(tiffxx_HEADERS
          tiffio.hxx)

  # No .def file for this library.
  if (WIN32 AND NOT MINGW)
      add_library(tiffxx STATIC ../placeholder.h)
  else()
      add_library(tiffxx ${TIFF_BUILD_LIB_VALUE} ../placeholder.h)
  endif()

  add_library(TIFF::CXX ALIAS tiffxx)

  target_sources(tiffxx PRIVATE
          ${tiffxx_HEADERS}
          tif_stream.cxx)
  # The C++ equivalents of the warning options, which apply to C only.
  tiff_cxx_warning_flags(tiffxx_warnings)
  target_compile_options(tiffxx PRIVATE ${tiffxx_warnings})
  target_link_libraries(tiffxx tiff)
  set_target_properties(tiffxx PROPERTIES SOVERSION ${SO_COMPATVERSION})
  set_target_properties(tiffxx PROPERTIES
                        MACHO_COMPATIBILITY_VERSION ${SO_MACHO_COMPATVERSION}
                        MACHO_CURRENT_VERSION ${SO_MACHO_VERSION})
  if(NOT CYGWIN)
    # This property causes shared libraries on Linux to have the full version
    # encoded into their final filename.  We disable this on Cygwin because
    # it causes cygtiffxx-${TIFF_FULL_VERSION}.dll to be created when
    # cygtiffxx-${SOVERSION}.dll seems to be the default.
    set_target_properties(tiffxx PROPERTIES VERSION ${SO_VERSION})
  endif()
  if(HAVE_LD_VERSION_SCRIPT)
    set_target_properties(tiffxx PROPERTIES LINK_FLAGS
                          "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/libtiffxx.map")
  endif()

  set_framework_properties(tiffxx tiffxx_HEADERS)

  if(tiff-install)
    install(TARGETS tiffxx EXPORT TiffTargets
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
            LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
            FRAMEWORK DESTINATION ${CMAKE_INSTALL_LIBDIR})
    tiff_install_pdb(tiffxx)

    install(FILES ${tiffxx_HEADERS}
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
  endif()

endif()

