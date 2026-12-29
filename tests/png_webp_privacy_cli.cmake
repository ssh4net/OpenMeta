# SPDX-License-Identifier: Apache-2.0

# Run the same decisions through the native and Python CLIs. Compare the
# entire result, including compressed pixels, PNG CRCs and WebP feature bits.
function(check_png_webp_privacy_cli work_dir python)
  set(dir "${work_dir}/png_webp_privacy")
  file(MAKE_DIRECTORY "${dir}")
  execute_process(
    COMMAND "${python}" -c [=[
import struct, sys, zlib
from pathlib import Path

root = Path(sys.argv[1])
artist = b"Target Artist\0"
rotated = (b"II*\0" + struct.pack("<IH", 8, 2)
           + struct.pack("<HHII", 0x0112, 3, 1, 6)
           + struct.pack("<HHII", 0x013b, 2, len(artist), 38) + bytes(4) + artist)
private = b"II*\0" + struct.pack("<IHHHIII", 8, 1, 0xDEAD, 3, 1, 42, 0)
tiff = b"II*\0" + struct.pack("<IHHHIII", 8, 1, 0x013b, 2, len(artist), 26, 0) + artist
xmp = (b"<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
       b"<rdf:Description xmlns:dc='http://purl.org/dc/elements/1.1/'>"
       b"<dc:creator><rdf:Seq><rdf:li>Target Creator</rdf:li></rdf:Seq></dc:creator>"
       b"</rdf:Description></rdf:RDF>")

def app1(payload):
    return b"\xff\xe1" + struct.pack(">H", len(payload) + 2) + payload

# Include SOF dimensions to exercise the automatic JPEG target facts.
frame = bytes.fromhex("ffc0 0011 08 0002 0003 03 01 2200 02 1101 03 1101 "
                      "ffda 000c 03 0100 0211 0311 00 3f00 12 ff00 34 ffd9")
for label, values in (("oriented", rotated), ("private", private)):
    (root / (label + ".jpg")).write_bytes(b"\xff\xd8" + app1(b"Exif\0\0" + values) + frame)
(root / "empty.jpg").write_bytes(b"\xff\xd8\xff\xd9")
(root / "target.jpg").write_bytes(b"\xff\xd8" + app1(b"Exif\0\0" + tiff)
                                  + app1(b"http://ns.adobe.com/xap/1.0/\0" + xmp) + frame)

def png(kind, payload):
    return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload))

head = b"\x89PNG\r\n\x1a\n" + png(b"IHDR", struct.pack(">IIBBBBB", 3, 2, 8, 2, 0, 0, 0))
tail = png(b"IDAT", zlib.compress(bytes(20))) + png(b"IEND", b"")
metadata = png(b"eXIf", tiff) + png(b"iTXt", b"XML:com.adobe.xmp" + bytes(5) + xmp)
(root / "target.png").write_bytes(head + metadata + tail)
(root / "expected.png").write_bytes(head + tail)
(root / "oriented.png").write_bytes(head + png(b"eXIf", rotated) + tail)

def chunk(kind, payload):
    return kind + struct.pack("<I", len(payload)) + payload + bytes(len(payload) % 2)

# A lossless 3 x 2 solid RGB frame.
frame = bytes.fromhex("5650384c110000002f024000000750d542f5abff8188e87f0000")
metadata = chunk(b"EXIF", b"Exif\0\0" + tiff) + chunk(b"XMP ", xmp)
for name, flags, extra in (("target", 12, metadata), ("expected", 0, b""),
                           ("oriented", 8, chunk(b"EXIF", rotated))):
    extended = chunk(b"VP8X", bytes((flags, 0, 0, 0, 2, 0, 0, 1, 0, 0)))
    body = b"WEBP" + extended + frame + extra
    (root / (name + ".webp")).write_bytes(b"RIFF" + struct.pack("<I", len(body)) + body)
]=] "${dir}"
    COMMAND_ERROR_IS_FATAL ANY
  )

  execute_process(
    COMMAND "${python}" "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/cli_transfer_preservation_test.py"
            "${dir}" ${ARGN}
    COMMAND_ERROR_IS_FATAL ANY
  )

  set(command ${ARGN} --no-build-info --source-meta "${dir}/empty.jpg" --force)
  foreach(format IN ITEMS png webp)
    set(output "${dir}/edited.${format}")
    set(edit ${command} "--target-${format}" "${dir}/target.${format}" --output "${output}" --omit-personal)
    foreach(carrier IN ITEMS EXIF XMP)
      if(carrier STREQUAL "EXIF")
        set(disable --no-xmp)
      else()
        set(disable --no-exif)
      endif()
      file(WRITE "${output}" "existing output")
      execute_process(COMMAND ${edit} ${disable} RESULT_VARIABLE status
                      OUTPUT_VARIABLE summary ERROR_VARIABLE errors)
      file(READ "${output}" after)
      if(status EQUAL 0 OR NOT after STREQUAL "existing output"
         OR NOT "${summary}${errors}" MATCHES "destination ${carrier}")
        message(FATAL_ERROR "${format} missing ${carrier} needs a decision (${status})\n${summary}\n${errors}")
      endif()
    endforeach()
    execute_process(COMMAND ${edit} --remove-missing exif --remove-missing xmp
                    COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${output}" "${dir}/expected.${format}"
                    COMMAND_ERROR_IS_FATAL ANY)
  endforeach()

  execute_process(COMMAND ${command} --target-jpeg "${dir}/target.jpg" --output "${dir}/unchanged.jpg"
                  COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
  execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${dir}/target.jpg" "${dir}/unchanged.jpg"
                  COMMAND_ERROR_IS_FATAL ANY)
endfunction()
