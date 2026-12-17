#!/usr/bin/env python3
"""See that a vertex shader writes each component of its outputs exactly once, or fail.

    check_shader.py <file.shbin>...

A console's GPU stops for good if a component of an output register is left unwritten, and may if
one is written twice, where emulators carry on. Only for shaders that run straight through.
"""
import struct
import sys

END, FLOW = 0x22, range(0x23, 0x30)
NO_OUTPUT = {0x21, 0x22, 0x2E, 0x2F}        # nop, end, cmp


def check(path):
    data = open(path, "rb").read()
    entries = struct.unpack_from("<I", data, 4)[0]
    program = 8 + 4 * entries
    code_at, code_count, forms_at, forms_count = struct.unpack_from("<4I", data, program + 8)
    code = struct.unpack_from(f"<{code_count}I", data, program + code_at)
    forms = struct.unpack_from(f"<{forms_count * 2}I", data, program + forms_at)[::2]
    good = True
    for entry in struct.unpack_from(f"<{entries}I", data, 8):
        start = struct.unpack_from("<I", data, entry + 8)[0]
        outputs_at, outputs_count = struct.unpack_from("<2I", data, entry + 0x28)
        wrote = {}
        for word in code[start:]:
            op = word >> 26
            if op == END:
                break
            if op in FLOW and op not in NO_OUTPUT:
                sys.exit(f"{path}: has branches, which this can't follow")
            if op in NO_OUTPUT:
                continue
            mad = op >= 0x30
            to, form = (word >> 24 & 31, word & 31) if mad else (word >> 21 & 31, word & 127)
            for c in range(4):
                if to < 16 and forms[form] >> (3 - c) & 1:
                    wrote[to, c] = wrote.get((to, c), 0) + 1
        for i in range(outputs_count):
            register = struct.unpack_from("<4H", data, entry + outputs_at + 8 * i)[1]
            for c in range(4):
                times = wrote.get((register, c), 0)
                if times != 1:
                    print(f"{path}: output o{register}.{'xyzw'[c]} is written {times} times, not once", file=sys.stderr)
                    good = False
    return good


if __name__ == "__main__":
    sys.exit(0 if all([check(path) for path in sys.argv[1:]]) else 1)
