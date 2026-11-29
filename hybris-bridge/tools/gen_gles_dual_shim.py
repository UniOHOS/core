#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Deterministic generator for OpenHarmony GLESv2 / GLESv3 dual-engine shims.
Audits real Wave 4.3 libGLESv2_impl.so & libGLESv3_impl.so symbol tables and
OS4 libGLES_mali.so export coverage (zero hardcoded or guessed symbol names).
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True


def read_elf_soname_and_needed(path: Path) -> tuple[str, list[str]]:
    out = subprocess.check_output(["readelf", "-d", str(path)], text=True)
    soname = ""
    needed = []
    for ln in out.splitlines():
        m_so = re.search(r"\(SONAME\)\s+Library soname:\s+\[([^\]]+)\]", ln)
        if m_so:
            soname = m_so.group(1)
        m_nd = re.search(r"\(NEEDED\)\s+Shared library:\s+\[([^\]]+)\]", ln)
        if m_nd:
            needed.append(m_nd.group(1))
    return soname, needed


def read_defined_funcs(path: Path) -> tuple[list[str], list[str]]:
    out = subprocess.check_output(["nm", "-D", "--defined-only", str(path)], text=True)
    funcs = []
    non_funcs = []
    for ln in out.splitlines():
        parts = ln.split()
        if len(parts) < 3:
            continue
        sym_type = parts[-2]
        name = parts[-1].split("@")[0]
        if sym_type in ("T", "W", "i"):
            funcs.append(name)
        else:
            non_funcs.append(f"{sym_type}:{name}")
    return sorted(set(funcs)), sorted(set(non_funcs))


def emit_sym_inc(out_inc: Path, syms: list[str]) -> None:
    lines = [
        "/* Auto-generated from real Wave 4.3 libGLESv2_impl.so & libGLESv3_impl.so. Do not hand-edit. */",
        f"#define DIJUN_GLES_GENERATED_SYM_COUNT {len(syms)}U",
        "static const char *const g_dijun_gles_sym_names[DIJUN_GLES_GENERATED_SYM_COUNT] = {",
    ]
    for s in syms:
        lines.append(f'    "{s}",')
    lines.append("};")
    lines.append("")
    out_inc.parent.mkdir(parents=True, exist_ok=True)
    out_inc.write_text("\n".join(lines), encoding="utf-8")


def emit_entry_asm(out_asm: Path, syms: list[str]) -> None:
    lines = [
        "/* Auto-generated AArch64 BTI+PAC zero-PLT dual-engine GLES thin shim. Do not hand-edit. */",
        "#ifndef DIJUN_GLES_VER",
        "#define DIJUN_GLES_VER 2",
        "#endif",
        "    .text",
        "    .align 4",
        "    .extern g_dijun_gles_targets",
        "    .extern dijun_gles_ensure_slot",
        "",
        ".Lgles_common_dispatch:",
        "    bti c",
        "    adrp x16, :got:g_dijun_gles_targets",
        "    ldr  x16, [x16, :got_lo12:g_dijun_gles_targets]",
        "    add  x16, x16, w15, uxtw #3",
        "    ldar x16, [x16]",
        "    cbz  x16, .Lgles_cold_resolve",
        "    br   x16",
        "",
        ".Lgles_cold_resolve:",
        "    sub sp, sp, #240",
        "    stp x29, x30, [sp, #0]",
        "    stp x0,  x1,  [sp, #16]",
        "    stp x2,  x3,  [sp, #32]",
        "    stp x4,  x5,  [sp, #48]",
        "    stp x6,  x7,  [sp, #64]",
        "    stp x8,  x15, [sp, #80]",
        "    stp q0,  q1,  [sp, #96]",
        "    stp q2,  q3,  [sp, #128]",
        "    stp q4,  q5,  [sp, #160]",
        "    stp q6,  q7,  [sp, #192]",
        "    mov w0, w15",
        "    mov w1, #DIJUN_GLES_VER",
        "    adrp x16, :got:dijun_gles_ensure_slot",
        "    ldr  x16, [x16, :got_lo12:dijun_gles_ensure_slot]",
        "    blr  x16",
        "    mov x16, x0",
        "    ldp q6,  q7,  [sp, #192]",
        "    ldp q4,  q5,  [sp, #160]",
        "    ldp q2,  q3,  [sp, #128]",
        "    ldp q0,  q1,  [sp, #96]",
        "    ldp x8,  x15, [sp, #80]",
        "    ldp x6,  x7,  [sp, #64]",
        "    ldp x4,  x5,  [sp, #48]",
        "    ldp x2,  x3,  [sp, #32]",
        "    ldp x0,  x1,  [sp, #16]",
        "    ldp x29, x30, [sp, #0]",
        "    add sp, sp, #240",
        "    cbz x16, .Lgles_noop",
        "    br  x16",
        "",
        ".Lgles_noop:",
        "    mov x0, #0",
        "    movi v0.2d, #0",
        "    ret",
        "",
    ]

    for idx, sym in enumerate(syms):
        lines.append("    .align 2")
        lines.append(f"    .global {sym}")
        lines.append(f"    .type {sym}, %function")
        lines.append(f"{sym}:")
        lines.append("    bti c")
        lines.append(f"    mov w15, #{idx}")
        lines.append("    b .Lgles_common_dispatch")
        lines.append(f"    .size {sym}, . - {sym}")

    lines.extend([
        "",
        '    .section .note.gnu.property,"a",@note',
        "    .align 3",
        "    .long 4",
        "    .long 16",
        "    .long 5",
        '    .asciz "GNU"',
        "    .long 0xc0000000",
        "    .long 4",
        "    .long 3",
        "    .align 3",
        "",
    ])
    out_asm.parent.mkdir(parents=True, exist_ok=True)
    out_asm.write_text("\n".join(lines), encoding="utf-8")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--glesv2", required=True)
    ap.add_argument("--glesv3", required=True)
    ap.add_argument("--mali-so", required=True)
    ap.add_argument("--out-inc", required=True)
    ap.add_argument("--out-asm", required=True)
    args = ap.parse_args()

    v2_path = Path(args.glesv2)
    v3_path = Path(args.glesv3)
    mali_path = Path(args.mali_so)

    so2, nd2 = read_elf_soname_and_needed(v2_path)
    so3, nd3 = read_elf_soname_and_needed(v3_path)
    if so2 != "libGLESv2_impl.so" or so3 != "libGLESv3_impl.so":
        raise RuntimeError(f"Unexpected SONAMEs: v2={so2} v3={so3}")
    if nd2 != nd3:
        raise RuntimeError(f"DT_NEEDED mismatch: v2={nd2} v3={nd3}")

    f2, nf2 = read_defined_funcs(v2_path)
    f3, nf3 = read_defined_funcs(v3_path)
    if nf2 or nf3:
        raise RuntimeError(f"Unexpected non-function exports: v2={nf2} v3={nf3}")
    if f2 != f3:
        only2 = sorted(set(f2) - set(f3))
        only3 = sorted(set(f3) - set(f2))
        raise RuntimeError(f"Symbol set mismatch between GLESv2 and GLESv3: only2={only2} only3={only3}")
    if len(f2) != 358:
        raise RuntimeError(f"Expected 358 GLES exports, got {len(f2)}")

    mali_funcs, _ = read_defined_funcs(mali_path)
    missing_in_mali = sorted(set(f2) - set(mali_funcs))
    if missing_in_mali:
        raise RuntimeError(f"Symbols missing from OS4 libGLES_mali.so: {missing_in_mali}")

    emit_sym_inc(Path(args.out_inc), f2)
    emit_entry_asm(Path(args.out_asm), f2)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
