# SPDX-License-Identifier: Apache-2.0

# The supplied fixtures differ only by an EXIF segment.
function(check_jpeg_privacy_decision donor target)
  set(output "${WORK_DIR}/jpeg_privacy_edit.jpg")
  set(command ${ARGN} --no-build-info --no-xmp --no-icc --no-iptc
      --source-meta "${donor}" --target-jpeg "${target}"
      --omit-personal --output "${output}" --force)
  file(WRITE "${output}" "existing output")
  execute_process(COMMAND ${command} RESULT_VARIABLE status
                  OUTPUT_VARIABLE summary ERROR_VARIABLE errors)
  file(READ "${output}" after)
  if(status EQUAL 0 OR NOT after STREQUAL "existing output"
     OR NOT "${summary}${errors}" MATCHES "destination EXIF")
    message(FATAL_ERROR "Missing EXIF needs a decision (${status})\n${summary}\n${errors}")
  endif()

  execute_process(COMMAND ${command} --jpeg-remove-missing exif
                  RESULT_VARIABLE status OUTPUT_VARIABLE summary ERROR_VARIABLE errors)
  file(READ "${donor}" expected HEX)
  file(READ "${output}" after HEX)
  if(NOT status EQUAL 0 OR NOT after STREQUAL expected)
    message(FATAL_ERROR "Explicit EXIF removal failed (${status})\n${summary}\n${errors}")
  endif()
endfunction()
