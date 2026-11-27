# CMake build for the libtiff unit tests (Google Test)
#
# Each test_<name>.cpp is built into the unit_<name> executable, linked
# against tiff_unit (a static archive exposing the library internals).

# tiff_unit_test(<name>) builds unit_<name> from test_<name>.cpp and
# registers it with CTest under the "unit" label.
function(tiff_unit_test name)
  add_executable(unit_${name} test_${name}.cpp)
  target_link_libraries(unit_${name} PRIVATE
                        tiff_unit tiff_port GTest::gtest GTest::gtest_main)
  target_compile_features(unit_${name} PRIVATE cxx_std_17)
  set_target_properties(unit_${name} PROPERTIES
                        CXX_STANDARD 17
                        CXX_STANDARD_REQUIRED ON
                        UNITY_BUILD OFF)
  add_test(NAME unit_${name} COMMAND unit_${name})
  set_tests_properties(unit_${name} PROPERTIES LABELS unit)
endfunction()

tiff_unit_test(sanity)
