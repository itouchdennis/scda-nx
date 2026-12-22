#!/usr/bin/env python3
"""The profile of a training run (a build with SCDA_PGO=train, kill -USR1 while it plays) for SCDA_PGO=<out>.

collect.py <training build folder> <out folder> [the compiler that will read it, e.g. aarch64-none-elf-g++]

A profile carries the version of the compiler that wrote it and another one refuses it; within one major version the
format is the same, so the version is set to the reader's.
"""
import pathlib
import subprocess
import sys


def stamp(compiler):
    """gcov's version word: 16.1.0 is "B61*", in the file's little endian order"""
    major, minor = subprocess.check_output([compiler, "-dumpfullversion"], text=True).split(".")[:2]
    major = int(major)
    return bytes([ord("*"), ord("0") + int(minor), ord("0") + major % 10, ord("A") + major // 10])


build, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
want = stamp(sys.argv[3]) if len(sys.argv) > 3 else None
out.mkdir(parents=True, exist_ok=True)
count = 0
for f in build.glob("CMakeFiles/**/*.gcda"):
    data = bytearray(f.read_bytes())
    if data[:4] != b"adcg":
        sys.exit(f"{f}: no profile")
    if want:
        if data[6:8] != want[2:4]:
            sys.exit(f"{f}: written by {bytes(data[7:3:-1])}, the reader is {bytes(want[::-1])}: another major version")
        data[4:8] = want
    (out / f.name.replace(".cpp.gcda", ".gcda")).write_bytes(data)
    count += 1
print(f"{count} files in {out}")
