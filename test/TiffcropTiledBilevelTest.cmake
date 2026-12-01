# tiffcrop must copy a tiled bilevel image unchanged, whatever the heap holds.

include(${CMAKE_CURRENT_LIST_DIR}/TiffTestCommon.cmake)

test_convert("${TIFFCP};-c;none;-t;-w;16;-l;16" "${INFILE}" "${TILED}")
# glibc fills new heap blocks with a nonzero byte, as AddressSanitizer does.
set(ENV{MALLOC_PERTURB_} 170)
test_convert("${TIFFCROP};-c;none;-s" "${TILED}" "${OUTFILE}")
execute_process(COMMAND ${MEMCHECK} "${TIFFCMP}" -t "${INFILE}" "${OUTFILE}"
                RESULT_VARIABLE TEST_STATUS)
if(TEST_STATUS)
  message(FATAL_ERROR "Output differs from the input: ${OUTFILE}")
endif()
