#!/usr/bin/env python3
"""The registers host functions (X86_FUNC in src) read from the guest, against what the recompiled callers pass.

usage: tools/check_host_reads.py <generated code folder> [src folders..]

Generated code keeps the guest registers in locals and passes on only what the guest's own function reads
(tools/recomp/regflow.h). A host function that reads another one needs it in the image's config, [host_reads].
Also finds host functions whose guest code became part of a function before it, which then never calls the host's.
"""
import re, sys
from pathlib import Path

REGS = r"eax|ecx|edx|ebx|ebp|esi|edi"


def body(text, start):
    depth, i = 1, start
    while depth and i < len(text):
        depth += {"{": 1, "}": -1}.get(text[i], 0)
        i += 1
    return text[start:i]


def main():
    gen, roots = Path(sys.argv[1]), sys.argv[2:] or ["src/game", "src/xdk", "src/app", "src/gpu", "src/port"]
    passed, inside = {}, {}
    for f in gen.glob("x86_recomp.*.cpp"):
        at = ""
        for m in re.finditer(r"^X86_FUNC\(__imp__sub_([0-9A-F]{8})\)|^\t// ([0-9A-F]{8}) ", f.read_text(), re.M):
            if m[1]:
                at = m[1]
            elif m[2] != at:
                inside.setdefault(m[2], at)
        for m in re.finditer(r"^X86_FUNC\(__imp__sub_([0-9A-F]{8})\) \{\n(.*?)\n\t//", f.read_text(), re.S | re.M):
            passed[m[1]] = set(re.findall(r"= ctx\.(\w+)", m[2]))
    symbols = dict(re.findall(r"^#define SYM_(\w+) ([0-9A-F]{8})", (gen / "image_symbols.h").read_text(), re.M))
    bad = hooks = 0
    for root in roots:
        for f in sorted(Path(root).rglob("*.cpp")):
            text = f.read_text(errors="replace")
            for m in re.finditer(r"^X86_FUNC\((?:sub_([0-9A-F]{8})|GUEST\((\w+)\))\)\s*\{", text, re.M):
                at = m[1] or symbols.get(m[2])
                if at not in passed:
                    continue
                hooks += 1
                if at in inside:
                    bad += 1
                    print(f"{f}: {m[1] or m[2]} is passed by: the guest's code for it is part of sub_{inside[at]}")
                code = re.sub(r"//.*", "", body(text, m.end()))
                # read before the function's own body or another guest function ran, which leave theirs there
                wants = {r for r in re.findall(rf"ctx\.({REGS})\b(?!\s*=[^=])", code)} - {"eax"}
                missing = wants - passed[at]
                if missing:
                    bad += 1
                    print(f'{f}: {m[1] or m[2]} reads {", ".join(sorted(missing))}: 0x{int(at, 16):X} = "{" ".join(sorted(missing))}"')
                after = re.search(rf"(?<!return )__imp__\w+\(ctx, base\);.*?ctx\.(ebx|ebp|esi|edi)\b", code, re.S)
                if after:
                    bad += 1
                    print(f"{f}: {m[1] or m[2]} reads {after[1]} after the guest's function, which may have changed it in ctx")
    print(f"{hooks} host functions, {bad} to fix")
    return 1 if bad else 0


sys.exit(main())
