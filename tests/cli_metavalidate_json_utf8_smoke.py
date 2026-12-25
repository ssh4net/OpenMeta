#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Check both UTF-8 and legacy filename bytes on a POSIX filesystem."""

import json
import os
import subprocess
import sys
import tempfile


def check_file(executable: bytes, directory: str, filename: bytes, expected: str) -> None:
    path = os.path.join(os.fsencode(directory), filename)
    with open(path, "xb") as output:
        output.write(bytes([0xFF, 0xD8, 0xFF, 0xD9]))
    result = subprocess.run(
        [executable, b"--no-build-info", b"--json", path],
        check=True,
        capture_output=True,
    )
    report = json.loads(result.stdout.decode("utf-8", errors="strict"))
    paths = [entry["path"] for entry in report["files"]]
    if paths != [os.path.join(directory, expected)]:
        raise AssertionError("JSON path did not preserve the filename")


def main() -> None:
    executable = os.fsencode(sys.argv[2])
    with tempfile.TemporaryDirectory(dir=sys.argv[1]) as directory:
        check_file(executable, directory, "normal_é.jpg".encode("utf-8"), "normal_é.jpg")
        check_file(executable, directory, b"legacy_\xe9.jpg", "legacy_é.jpg")


if __name__ == "__main__":
    main()
