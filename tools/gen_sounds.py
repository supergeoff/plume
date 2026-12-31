#!/usr/bin/env python3
"""Génère native/plume_sounds.h à partir de design/sounds/*.wav.

Les deux helpers natifs embarquent ainsi les mêmes sons, sans fichier à installer.
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "design" / "sounds"
OUT = ROOT / "native" / "plume_sounds.h"


def main():
    lines = ["// Généré par tools/gen_sounds.py depuis design/sounds. Ne pas modifier.", "#pragma once", ""]
    for kind in ("start", "stop"):
        data = (SRC / (kind + ".wav")).read_bytes()
        lines.append("static const unsigned char kPlumeSound%s[%d] = {" % (kind.capitalize(), len(data)))
        lines += ["    " + ",".join(map(str, data[i:i + 32])) + "," for i in range(0, len(data), 32)]
        lines += ["};", ""]
    OUT.write_text("\n".join(lines), encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
