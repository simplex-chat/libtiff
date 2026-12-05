# tiffcrop must not shift a byte promoted to a signed int into the sign bit
# when it packs 24 and 32 bit samples. The input has high-bit sample bytes.
# The extract and flip paths below hit the shifts and must succeed; a build
# with -fsanitize=undefined -fno-sanitize-recover=undefined aborts on them
# without the fix. Flipping twice must give back the input pixels.

include(${CMAKE_CURRENT_LIST_DIR}/TiffTestCommon.cmake)

test_convert("${TIFFCROP};-U;px;-E;top;-X;20;-Y;20" "${INFILE}" "${OUTFILE}")
test_convert("${TIFFCROP};-E;left;-Z1:4,2:4" "${INFILE}" "${OUTFILE}")
test_convert("${TIFFCROP};-F;both" "${INFILE}" "${FLIPPED}")
test_convert("${TIFFCROP};-F;both" "${FLIPPED}" "${OUTFILE}")
execute_process(COMMAND ${MEMCHECK} "${TIFFCMP}" "${INFILE}" "${OUTFILE}"
                RESULT_VARIABLE TEST_STATUS)
if(TEST_STATUS)
  message(FATAL_ERROR "Double flip changed the pixels: ${OUTFILE}")
endif()
