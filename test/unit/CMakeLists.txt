# CMake build for the libtiff unit tests (Google Test)
#
# Each test_<name>.cpp is built into the unit_<name> executable, linked
# against tiff_unit (a static archive exposing the library internals).

# tiff_test_support provides the shared helpers (in-memory TIFF, diagnostic
# capture) used by all the unit tests.
add_library(tiff_test_support STATIC tiff_test_support.cpp)
target_link_libraries(tiff_test_support PUBLIC tiff_unit)
target_include_directories(tiff_test_support PUBLIC
                           ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(tiff_test_support PUBLIC cxx_std_17)
set_target_properties(tiff_test_support PROPERTIES
                      CXX_STANDARD 17
                      CXX_STANDARD_REQUIRED ON
                      UNITY_BUILD OFF)

# tiff_unit_test(<name>) builds unit_<name> from test_<name>.cpp and
# registers it with CTest under the "unit" label.
function(tiff_unit_test name)
  add_executable(unit_${name} test_${name}.cpp)
  target_link_libraries(unit_${name} PRIVATE
                        tiff_test_support tiff_unit tiff_port GTest::gtest GTest::gtest_main)
  target_compile_features(unit_${name} PRIVATE cxx_std_17)
  set_target_properties(unit_${name} PROPERTIES
                        CXX_STANDARD 17
                        CXX_STANDARD_REQUIRED ON
                        UNITY_BUILD OFF)
  add_test(NAME unit_${name} COMMAND unit_${name})
  set_tests_properties(unit_${name} PROPERTIES LABELS unit)
endfunction()

tiff_unit_test(sanity)
tiff_unit_test(support)
tiff_unit_test(swab)
tiff_unit_test(hash_set)
tiff_unit_test(aux)
tiff_unit_test(dirread_internals)
tiff_unit_test(dirread)
