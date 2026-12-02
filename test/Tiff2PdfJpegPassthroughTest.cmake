# tiff2pdf must pass JPEG-compressed strips through to a PDF whose JPEG
# stream is structurally valid and decodes to the pixels of the input,
# for single- and multi-strip images (merge request !811, issue #756).

include(${CMAKE_CURRENT_LIST_DIR}/TiffTestCommon.cmake)

# jpeg_pdf_roundtrip(options input name)
function(jpeg_pdf_roundtrip options input name)
  set(tiff "${TEST_OUTPUT}/tiff2pdf-jpeg-${name}.tiff")
  set(pdf "${TEST_OUTPUT}/tiff2pdf-jpeg-${name}.pdf")
  set(wrapped "${TEST_OUTPUT}/tiff2pdf-jpeg-${name}-wrapped.tiff")
  test_convert("${TIFFCP};${options}" "${input}" "${tiff}")
  file(REMOVE "${pdf}")
  execute_process(COMMAND ${MEMCHECK} "${TIFF2PDF}" -o "${pdf}" "${tiff}"
                  RESULT_VARIABLE TEST_STATUS)
  if(TEST_STATUS)
    message(FATAL_ERROR "tiff2pdf failed with status ${TEST_STATUS} on ${tiff}")
  endif()
  execute_process(COMMAND ${MEMCHECK} "${CHECKER}" check "${tiff}" "${pdf}"
                          "${wrapped}"
                  RESULT_VARIABLE TEST_STATUS)
  if(TEST_STATUS)
    message(FATAL_ERROR "the JPEG stream in ${pdf} is not a valid passthrough of ${tiff}")
  endif()
endfunction()

# YCbCr single strip
jpeg_pdf_roundtrip("-c;jpeg;-r;256" "${INFILE_RGB}" "ycbcr-single")
# YCbCr with 16 rows per strip
jpeg_pdf_roundtrip("-c;jpeg;-r;16" "${INFILE_RGB}" "ycbcr-multi")
# RGB (no YCbCr conversion, with an injected APP14 marker), 16 rows/strip
jpeg_pdf_roundtrip("-c;jpeg:r;-r;16" "${INFILE_RGB}" "rgb-multi")
# Grayscale with 8 rows per strip
jpeg_pdf_roundtrip("-c;jpeg;-r;8" "${INFILE_GRAY}" "gray-multi")

# A degenerate strip that ends inside the SOS marker segment with the
# bytes ff d9 must not crash tiff2pdf (it used to compute a negative
# remainder when trimming the EOI marker).
set(degenerate "${TEST_OUTPUT}/tiff2pdf-jpeg-degenerate.tiff")
execute_process(COMMAND ${MEMCHECK} "${CHECKER}" gen-degenerate
                        "${degenerate}"
                RESULT_VARIABLE TEST_STATUS)
if(TEST_STATUS)
  message(FATAL_ERROR "can't generate ${degenerate}")
endif()
execute_process(COMMAND ${MEMCHECK} "${TIFF2PDF}" -o
                        "${TEST_OUTPUT}/tiff2pdf-jpeg-degenerate.pdf"
                        "${degenerate}"
                RESULT_VARIABLE TEST_STATUS)
if(NOT TEST_STATUS MATCHES "^[01]$")
  message(FATAL_ERROR "tiff2pdf failed with status ${TEST_STATUS} on a degenerate JPEG strip")
endif()
