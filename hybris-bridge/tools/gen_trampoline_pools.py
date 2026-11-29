#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Deterministic generator for static read-only AArch64 trampoline slot pools.
Zero runtime JIT / execmem; every slot begins with `bti c` and passes through
the zero-SP-delta TPIDR_EL0 domain switcher.
"""
import argparse
import sys
from pathlib import Path

sys.dont_write_bytecode = True


def emit_pool_asm(out_path: Path, bionic_slots: int, host_slots: int) -> None:
    if not (0 < bionic_slots <= 65536) or not (0 < host_slots <= 65536):
        raise ValueError("slot counts must fit in 16-bit movz immediate (1..65536)")

    lines = [
        "/* Auto-generated deterministic static trampoline pools. Do not hand-edit. */",
        "    .text",
        "    .align 4",
        "    .extern dijun_tramp_bionic_dispatch",
        "    .extern dijun_tramp_host_dispatch",
        "",
    ]

    for kind, count, disp in [
        ("bionic", bionic_slots, "dijun_tramp_bionic_dispatch"),
        ("host", host_slots, "dijun_tramp_host_dispatch"),
    ]:
        for i in range(count):
            lines.append("    .align 2")
            lines.append(f"dijun_tramp_{kind}_{i}:")
            lines.append("    bti c")
            lines.append(f"    mov w15, #{i}")
            lines.append(f"    b {disp}")

        lines.append("")
        lines.append('    .section .data.rel.ro,"aw",@progbits')
        lines.append("    .align 3")
        lines.append(f"    .global g_dijun_{kind}_tramp_stubs")
        lines.append(f"    .hidden g_dijun_{kind}_tramp_stubs")
        lines.append(f"    .type g_dijun_{kind}_tramp_stubs, %object")
        lines.append(f"g_dijun_{kind}_tramp_stubs:")
        for i in range(count):
            lines.append(f"    .xword dijun_tramp_{kind}_{i}")
        lines.append(f"    .size g_dijun_{kind}_tramp_stubs, {count * 8}")
        lines.append("    .text")
        lines.append("")

    lines.extend([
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
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text("\n".join(lines), encoding="utf-8")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--bionic-slots", type=int, default=4096)
    ap.add_argument("--host-slots", type=int, default=1024)
    args = ap.parse_args()
    emit_pool_asm(Path(args.out), args.bionic_slots, args.host_slots)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
