# SPDX-License-Identifier: Apache-2.0

from __future__ import annotations

import builtins
import sys


def terminal_text(value: object, preserve_trailing_line_break: bool = False) -> str:
    text = str(value)
    if text.isascii() and text.isprintable():
        return text
    out: list[str] = []
    # The CLI adds a single newline. The stream handles native translation.
    trailing_line_start = len(text)
    if preserve_trailing_line_break and text.endswith("\n"):
        trailing_line_start -= 1

    for character in text[:trailing_line_start]:
        codepoint = ord(character)
        if 0x20 <= codepoint <= 0x7E:
            out.append(character)
        elif character == "\n":
            out.append("\\n")
        elif character == "\r":
            out.append("\\r")
        elif character == "\t":
            out.append("\\t")
        elif codepoint <= 0xFF:
            out.append(f"\\x{codepoint:02X}")
        elif codepoint <= 0xFFFF:
            out.append(f"\\u{codepoint:04X}")
        else:
            out.append(f"\\U{codepoint:08X}")
    out.append(text[trailing_line_start:])
    return "".join(out)


def console_print(*values: object, **kwargs: object) -> None:
    builtins.print(*(terminal_text(value) for value in values), **kwargs)


def console_stderr_write(text: str) -> None:
    sys.stderr.write(terminal_text(text, preserve_trailing_line_break=True))
