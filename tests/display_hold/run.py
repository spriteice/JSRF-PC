"""Compile the skip prompt's hold on the game's letting go of its display set,
and drive it without the game.

Cut by text: from port/overrides/, whose files don't link on their own:
from overrides.h, GARG and the display holder's fields, with shared layouts
from game_layout.h; from runtime.c, guest_call with guest_call_cdecl; and
from prompts.c, the display set's names (VIEW_NOW to BOX_ZERO_RA),
s_let_go_held with disp_holder, and disp_loading to
sub_00025740 (with disp_let_go_held), unchanged.

test_main.c calls the hook as the game's code does (the group and word
pushed, the return address, the call, then the caller takes the two off),
against a stand-in of the game's own sub_00025740 that ends in a plain
`ret`, and checks the stack after each call: where the game's runs, where
the letting go is held back while the set loads (known bug 87), and the
held letting go done once the load is over. Requires GCC on PATH, or CC.
"""
import os
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "gcc"))
overrides = root / "port/overrides"
header = (overrides / "overrides.h").read_text(encoding="utf-8")
runtime = (overrides / "runtime.c").read_text(encoding="utf-8")
prompts = (overrides / "prompts.c").read_text(encoding="utf-8")
here = root / "tests/display_hold"


def cut(text, start, end):
    return text[text.index(start):text.index(end, text.index(start))]


def through(text, start, last):
    """From start to the end of the line that holds last."""
    return text[text.index(start):text.index("\n", text.index(last, text.index(start))) + 1]


garg = re.search(r"^#define GARG\(n\).*$", header, re.M).group(0)
source = ("""
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "platform/recomp_log.h"
#include "game_layout.h"
#include "kernel/xbox_guest_span.h"
#define TEST_RAM 0x400000u
#define xbox_guest_span(va, bytes) xbox_guest_span_in(TEST_RAM, (va), (bytes))
#include <stdlib.h>
#include <string.h>
static ptrdiff_t g_xbox_mem_offset;
static uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi;
static int g_fp_top;
static double g_fp_stack[8];
#define MEM32(a) (*(uint32_t *)((uint8_t *)g_xbox_mem_offset + (uint32_t)(a)))
static double jsrf_now(void) { return 1.0; }
""" + garg + "\n"
    + cut(runtime, "/* A call of the game's code as its own code makes one", "/* ---- sub_00013A80")
    + through(header, "#define DISP_ACTOR ", "#define DISP_SERVING ")
    + cut(prompts, "#define VIEW_NOW ", "extern void sub_001BAA00(void);")
    + cut(prompts, "static int s_let_go_held;", "uint32_t disp_models(void)\n{")
    + cut(prompts, "static int disp_loading(uint32_t holder)", "/* The display set's A")
    + (here / "test_main.c").read_text(encoding="utf-8"))

with tempfile.TemporaryDirectory(prefix="display_hold-") as directory:
    exe = str(pathlib.Path(directory) / "display_hold")
    subprocess.run(cc + ["-O2", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                         f"-I{root / 'src'}", f"-I{root / 'port'}",
                         "-x", "c", "-", str(root / "src/platform/recomp_log.c"), "-o", exe],
                   cwd=root, input=source, text=True, check=True)
    run = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    text = run.stdout + run.stderr
    print(text, end="")
    if run.returncode != 0 or "display_hold: all cases pass" not in text:
        sys.exit(f"display_hold: exit {run.returncode}")
