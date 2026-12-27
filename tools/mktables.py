#!/usr/bin/env python3
"""Writes src/permafrost/permafrost_tables.h: a quarter sine wave and the stored levels, as constants, so that they
sit in the plugin's fast memory and cost neither buffer space nor start-up time."""
import math, os
out = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "src/permafrost/permafrost_tables.h")
v = ["%.9gf" % math.sin(math.pi / 2 * i / 1024) for i in range(1025)]
v = [x if "." in x or "e" in x else x.replace("f", ".0f") for x in v]
with open(out, "w") as f:
    f.write("// Made by tools/mktables.py: sin(pi/2 * i / 1024)\nstatic const float pf_sin_q[1025] = {\n")
    for i in range(0, 1025, 8): f.write("  " + ", ".join(v[i:i + 8]) + ",\n")
    f.write("};\n")
    f.write("// 8 log2(1 + (i + 1/2) / 64), rounded: the part of a level below the octave\nstatic const uint8_t pf_eighths[64] = {\n  ")
    f.write(", ".join(str(round(8 * math.log2(1 + (i + .5) / 64))) for i in range(64)) + "\n};\n")
    f.write("// The magnitude a stored level stands for: 2^(i / 16 - 6), nothing for 0\nstatic const float pf_level[256] = {\n")
    for i in range(0, 256, 8): f.write("  " + ", ".join("%.9gf" % (2 ** (k / 16 - 6)) if k % 16 or k < 96 and k else "%d.0f" % (2 ** (k // 16 - 6) if k else 0) for k in range(i, i + 8)) + ",\n")
    f.write("};\n")
