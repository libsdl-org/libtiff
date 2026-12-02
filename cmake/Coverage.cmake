# Code coverage instrumentation and reporting
#
# Copyright © 2026 Roger Leigh <rleigh@codelibre.net>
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

# With -Dcoverage=ON, all targets are built with --coverage (GCC or Clang),
# and a "coverage" target runs gcovr over the libtiff/ sources after the tests
# have been run (e.g. by ctest), writing HTML, Cobertura XML and a text summary
# to <builddir>/coverage/.

if(coverage)
  if(NOT CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
    message(FATAL_ERROR
      "coverage=ON requires GCC or Clang (found ${CMAKE_C_COMPILER_ID})")
  endif()

  add_compile_options(--coverage)
  add_link_options(--coverage)

  # gcovr must use a gcov matching the compiler which produced the data.
  set(GCOVR_GCOV_ARGS)
  if(CMAKE_C_COMPILER_ID STREQUAL "AppleClang")
    # Xcode provides llvm-cov only via xcrun.
    list(APPEND GCOVR_GCOV_ARGS --gcov-executable "xcrun llvm-cov gcov")
  elseif(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    list(APPEND GCOVR_GCOV_ARGS --gcov-executable "llvm-cov gcov")
  endif()
  # GNU: gcovr's default (gcov) is correct.

  find_program(GCOVR_EXECUTABLE gcovr)
  if(GCOVR_EXECUTABLE)
    add_custom_target(coverage
      COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/coverage"
      COMMAND "${GCOVR_EXECUTABLE}"
              --root "${CMAKE_SOURCE_DIR}"
              ${GCOVR_GCOV_ARGS}
              --filter "${CMAKE_SOURCE_DIR}/libtiff/"
              # tif_jpeg.c is compiled twice (8/12-bit) with differing lines
              --merge-mode-functions merge-use-line-min
              # search the build tree (not --root) for .gcda/.gcno files; this
              # must precede --txt, which would otherwise take it as its output
              "${CMAKE_BINARY_DIR}"
              --html-details "coverage/index.html"
              --cobertura "coverage/cobertura.xml"
              --txt
      WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
      COMMENT "Generating code coverage report in ${CMAKE_BINARY_DIR}/coverage"
      VERBATIM)
  else()
    # Defer the failure to when the target is built: report the problem,
    # then fail with a separate command.
    add_custom_target(coverage
      COMMAND ${CMAKE_COMMAND} -E echo
              "FATAL: gcovr not found: install it (e.g. 'pip install gcovr') and reconfigure"
      COMMAND ${CMAKE_COMMAND} -E false
      VERBATIM)
    message(STATUS "gcovr not found; the 'coverage' target will fail until it is installed")
  endif()
endif()
