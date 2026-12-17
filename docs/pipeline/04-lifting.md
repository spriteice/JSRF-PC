# Step 4: x86 to C Lifting

> **From the xboxrecomp toolkit,** by Ned Heller (sp00nznet), written for
> the toolkit's own work, much of it on Burnout 3: Takedown, on Windows with
> Direct3D 11. JSRF-PC keeps it for how the pipeline and runtime work. Where
> it differs from how JSRF-PC is built or changed,
> [building-on-linux.md](../building-on-linux.md) and
> [project-rules.md](../project-rules.md) are right, and this doc is out
> of date there: say so. The generated code is never edited, and a bug is
> fixed where it starts, not stubbed out or guarded around.

## Overview

This is the core of the static recompiler. The lifter takes each x86 instruction from the disassembly output and translates it to equivalent C code. The result is a massive C codebase that, when compiled with a native compiler (MSVC or GCC), produces a Windows executable that behaves identically to the original Xbox code.

For Burnout 3, the lifter translates 2.73 MB of x86 machine code into approximately 4.43 million lines of C across multiple output files.

The key insight is that we don't need to *understand* the code. We translate each instruction mechanically, preserving exact semantics. The C compiler then optimizes the result. Understanding comes later, during debugging, when we selectively replace translated functions with hand-written equivalents.

## Register Model

x86 has 8 general-purpose 32-bit registers. The lifter maps them to C variables:

### Global Registers (shared across all functions)

```c
extern uint32_t g_eax;  // return value, accumulator
extern uint32_t g_ecx;  // 'this' pointer in thiscall, loop counter
extern uint32_t g_edx;  // high dword of mul/div, general purpose
extern uint32_t g_esp;  // stack pointer (points into Xbox memory)
extern uint32_t g_ebx;  // callee-saved, but global for cross-function param passing
extern uint32_t g_esi;  // callee-saved, often 'this' in game code
extern uint32_t g_edi;  // callee-saved, general purpose
```

In generated code files, the `RECOMP_GENERATED_CODE` preprocessor define enables shorthand aliases:

```c
#define eax g_eax
#define ecx g_ecx
#define edx g_edx
#define esp g_esp
#define ebx g_ebx
#define esi g_esi
#define edi g_edi
```

### Why Are Callee-Saved Registers Global?

In standard x86 calling conventions, `ebx`, `esi`, and `edi` are callee-saved -- the called function must preserve their values. You might expect these to be local variables in each translated function.

However, MSVC-compiled Xbox code frequently passes implicit parameters through these registers, especially in optimized builds. For example, many Burnout 3 functions expect `esi` to contain a pointer to the car object (`0x557880`). Making these registers global ensures that values set by the caller are visible to the callee, exactly as on real hardware.

The callee-save contract is enforced by the generated code itself -- the lifter emits `PUSH32(esp, ebx)` at the prologue and `POP32(esp, ebx)` at the epilogue, mirroring what the original x86 code does.

### The EBP Exception

`ebp` is the only register that is **local** to each translated function. Why? Because over 20,000 functions in Burnout 3 use Frame Pointer Omission (FPO), meaning they use `ebp` as a scratch register without saving/restoring it. If `ebp` were global, these functions would corrupt each other's frame pointers.

For the ~200 functions that use SEH (Structured Exception Handling), a special bridge variable `g_seh_ebp` transfers the `ebp` value between the SEH prolog helper and the calling function:

```c
// In __SEH_prolog (sub_00244784):
g_seh_ebp = ebp;   // write bridge

// In the calling function, after call to __SEH_prolog:
ebp = g_seh_ebp;   // read bridge
```

## Memory Access Model

The Xbox has a flat 32-bit address space. All memory accesses in the original code use absolute addresses. The lifter translates these through macros that add a runtime offset:

```c
#define XBOX_PTR(addr) ((uintptr_t)(uint32_t)(addr) + g_xbox_mem_offset)
#define MEM8(addr)     (*(volatile uint8_t  *)XBOX_PTR(addr))
#define MEM16(addr)    (*(volatile uint16_t *)XBOX_PTR(addr))
#define MEM32(addr)    (*(volatile uint32_t *)XBOX_PTR(addr))
#define MEMF(addr)     (*(volatile float    *)XBOX_PTR(addr))
```

The `(uint32_t)` cast is critical. Xbox addresses are 32-bit, and arithmetic in the recompiled code can overflow. Without the mask, a 64-bit `uintptr_t` cast would preserve overflow bits, landing the access 4 GB past the mapped region and causing an access violation.

When Xbox memory is mapped at its original addresses (the ideal case), `g_xbox_mem_offset` is 0 and these macros are essentially no-ops.

## Stack Simulation

The Xbox stack lives in Xbox memory. `g_esp` is an Xbox virtual address pointing into mapped memory. Push and pop operations work through the memory macros:

```c
// Push: decrement ESP, then write value
#define PUSH32(sp, val) do {           \
    uint32_t _pv = (uint32_t)(val);    \
    (sp) -= 4;                         \
    MEM32(sp) = _pv;                   \
} while(0)

// Pop: read value, then increment ESP
#define POP32(sp, dst) do {            \
    (dst) = MEM32(sp);                 \
    (sp) += 4;                         \
} while(0)
```

Note that `PUSH32` evaluates the value *before* decrementing `sp`. This matches x86 semantics where `push [esp+N]` reads the operand at the old ESP before adjusting.

The stack is initialized to `XBOX_STACK_TOP` (0x00F7FFF0) -- the top of an 8 MB region allocated in Xbox memory space.

## Instruction Translation

### Data Movement

```
x86:  mov eax, [ecx+0x10]
C:    eax = MEM32(ecx + 0x10);

x86:  mov [esi+0x1B4], eax
C:    MEM32(esi + 0x1B4) = eax;

x86:  mov al, [edx]
C:    SET_LO8(eax, MEM8(edx));

x86:  movzx eax, byte ptr [ecx+3]
C:    eax = ZX8(MEM8(ecx + 3));

x86:  movsx eax, word ptr [esi]
C:    eax = SX16(MEM16(esi));

x86:  lea eax, [ecx+edx*4+0x10]
C:    eax = ecx + edx * 4 + 0x10;

x86:  xchg eax, ecx
C:    { uint32_t _t = eax; eax = ecx; ecx = _t; }
```

### Arithmetic

```
x86:  add eax, ebx
C:    eax = eax + ebx;

x86:  sub ecx, 0x10
C:    ecx = ecx - 0x10;

x86:  imul eax, [esi+8], 0x18
C:    eax = (int32_t)MEM32(esi + 8) * 0x18;

x86:  mul ecx                    ; edx:eax = eax * ecx
C:    { uint64_t _r = (uint64_t)eax * ecx; eax = (uint32_t)_r; edx = (uint32_t)(_r >> 32); }

x86:  div ecx                    ; eax = edx:eax / ecx, edx = remainder
C:    { uint64_t _dv = ((uint64_t)edx << 32) | eax; eax = (uint32_t)(_dv / ecx); edx = (uint32_t)(_dv % ecx); }

x86:  inc edi
C:    edi = edi + 1;

x86:  neg eax
C:    eax = (uint32_t)(-(int32_t)eax);

x86:  not eax
C:    eax = ~eax;
```

### Bitwise Operations

```
x86:  and eax, 0xFF
C:    eax = eax & 0xFF;

x86:  or ecx, 0x80000000
C:    ecx = ecx | 0x80000000;

x86:  xor eax, eax              ; common idiom for "eax = 0"
C:    eax = 0;

x86:  shl eax, 4
C:    eax = eax << 4;

x86:  shr ecx, cl               ; shift by register
C:    ecx = ecx >> (ecx & 31);  ; (note: x86 masks shift count to 0-31)

x86:  sar eax, 1                ; arithmetic shift right
C:    eax = (uint32_t)((int32_t)eax >> 1);

x86:  rol eax, 8
C:    eax = ROL32(eax, 8);

x86:  bswap eax
C:    eax = BSWAP32(eax);
```

### Comparison and Branching

The lifter pattern-matches `cmp`/`test` + `jcc` pairs into C conditionals:

```
x86:  cmp eax, 0
      jz loc_001234
C:    if (CMP_EQ(eax, 0)) goto loc_001234;

x86:  cmp ecx, ebx
      jb loc_001234
C:    if (CMP_B(ecx, ebx)) goto loc_001234;

x86:  cmp eax, edx
      jge loc_001234
C:    if (CMP_GE(eax, edx)) goto loc_001234;

x86:  test eax, eax
      jnz loc_001234
C:    if (TEST_NZ(eax, eax)) goto loc_001234;

x86:  test al, 0x04
      jz loc_001234
C:    if (TEST_Z(LO8(eax), 0x04)) goto loc_001234;
```

The `CMP_*` macros perform the comparison with proper signedness:

```c
#define CMP_EQ(a, b)  ((uint32_t)(a) == (uint32_t)(b))
#define CMP_B(a, b)   ((uint32_t)(a) <  (uint32_t)(b))   // unsigned below
#define CMP_L(a, b)   ((int32_t)(a)  <  (int32_t)(b))    // signed less
#define CMP_GE(a, b)  ((int32_t)(a)  >= (int32_t)(b))    // signed greater-equal
#define TEST_Z(a, b)  (((uint32_t)(a) & (uint32_t)(b)) == 0)
```

### Function Calls

```
x86:  push eax
      push ecx
      call sub_00012345
      add esp, 8           ; cdecl cleanup
C:    PUSH32(esp, eax);
      PUSH32(esp, ecx);
      PUSH32(esp, 0xDEAD); // dummy return address
      sub_00012345();
      esp += 4;            // pop dummy return address
      esp += 8;            // cdecl stack cleanup

x86:  ret
C:    esp += 4;            // pop return address
      return;
```

All translated functions have signature `void sub_XXXXXXXX(void)`. Arguments are passed through the simulated stack, and return values come back in `g_eax`.

### Indirect Calls (ICALL)

When the target of a `call` is a register or memory operand (not a constant), the lifter emits a dispatch macro:

```
x86:  call eax
C:    PUSH32(esp, 0xDEAD);   // dummy return address
      RECOMP_ICALL(eax);

x86:  call [ecx+0x10]         // vtable dispatch
C:    PUSH32(esp, 0xDEAD);
      RECOMP_ICALL(MEM32(ecx + 0x10));
```

The `RECOMP_ICALL` macro implements a 3-tier lookup:

```c
#define RECOMP_ICALL(xbox_va) do {                                  \
    uint32_t _va = (uint32_t)(xbox_va);                             \
    /* Record in trace ring buffer */                               \
    g_icall_trace[g_icall_trace_idx & (ICALL_TRACE_SIZE-1)] = _va;  \
    g_icall_trace_idx++;                                            \
    g_icall_count++;                                                \
    /* Early-out: garbage VA range */                               \
    if (_va >= 0x00400000 && _va < 0xFE000000) {                    \
        g_esp += 4; eax = 0; break;                                \
    }                                                               \
    /* Tier 1: manual overrides (hand-written replacements) */      \
    recomp_func_t _fn = recomp_lookup_manual(_va);                  \
    /* Tier 2: auto-generated dispatch table (binary search) */     \
    if (!_fn) _fn = recomp_lookup(_va);                             \
    /* Tier 3: kernel bridge (synthetic VAs at 0xFE000000+) */      \
    if (!_fn) _fn = recomp_lookup_kernel(_va);                      \
    if (_fn) _fn();                                                 \
    else { g_esp += 4; eax = 0; }  /* pop dummy ret addr */        \
} while(0)
```

If lookup fails, the dummy return address is popped from the stack to prevent stack leaks. Without this, each failed indirect call would leak 4 bytes of stack space per frame.

## FPU (x87 Floating Point)

The lifter uses eight thread-local `RecompFp` registers and a shared
`g_fp_top`. A push decrements TOP modulo eight. A pop increments it.
A value left in ST(0) survives a translated call.

On x86 and x86-64 with GCC or Clang, and with 32-bit MSVC, the registers
hold the ten bytes of an extended value. The helpers in
`templates/runtime/recomp_types.h` load decoded operands onto the host
x87 for one operation. They save and restore the host control word,
mask exceptions and apply the guest precision and rounding fields.
A register copy preserves every bit. Arithmetic rounds the significand
to 24, 53 or 64 bits while retaining the extended exponent range.
A store rounds again at the destination width, using the rounding mode
at the store. This matters even at JSRF's usual 53-bit precision,
especially for subnormal results.

```c
// fld dword ptr [esi+0x18]
fp_push_double(MEMF(esi + 0x18));
// fadd st(0), st(1)
fp_top() = recomp_fp_add(fp_top(), fp_st1(), g_fp_control_word);
// fstp dword ptr [edi+0x20]
MEMWF(edi + 0x20, recomp_fp_to_float(fp_top(), g_fp_control_word));
fp_pop();
```

The existing transcendental, remainder and scaling helpers use a binary64
interface. The trig helpers still use Intel's 66-bit pi for range reduction.
Tool hosts without inline x87, including 64-bit MSVC, retain the older
binary64 stack and its precision limits. The Windows engine uses llvm-mingw.

## SSE/MMX

Some XDK library code uses SSE instructions (the Xbox Pentium III supports SSE1). These are translated to explicit `__m128` operations or scalar equivalents:

```
x86:  movaps xmm0, [eax]
C:    __m128 xmm0 = _mm_load_ps((float*)XBOX_PTR(eax));

x86:  mulps xmm0, xmm1
C:    xmm0 = _mm_mul_ps(xmm0, xmm1);
```

In practice, SSE usage in Xbox games is limited. Most math uses x87 FPU.

`rcpss` and `rsqrtss` (and their packed forms) only approximate 1/x and
1/sqrt(x), and Intel leaves the exact bits to the processor: AMD's answer
differently from Intel's. JSRF uses them unrefined, so the bits steer its
physics and depth. The runtime doesn't run the host's instruction:
`recomp_rcpss` and `recomp_rsqrtss` (templates/runtime/recomp_types.h) work
out the Pentium III's answers in integers, the same on every processor, and
an `[SSE]` line at the start says whether the host's own would differ.

The SSE arithmetic the C compiles to runs under
the host thread's MXCSR, so the kernel gives every thread that runs the
game's code the Xbox's modes, 0x1F80 (rounding to nearest, nothing flushed
to zero), where it takes the guest lock (src/kernel/kernel_float.c). An
`[SSE]` line for each thread says what it found, and another says when host
code changed the modes and they were put back.

## Jump Tables (Switch Statements)

`FunctionTranslator` indexes the [measured slot ranges](02-disassembly.md#functionsjson)
from `functions.json` before recovering function boundaries. Linear decoding
stops before each table and resumes at its exclusive end. Control-flow walks
need a separate entry or branch to reach the other side. Even a decode
restarted at a switch target cannot read a partial instruction across a
table boundary. Older databases without ranges retain the previous decoding
behavior until the finder runs again.

The lifter still reads the pointers from the image to resolve destinations.
For example, a two-way dispatch can produce the following branches.

```
x86:  cmp eax, 1
      ja loc_default
      jmp [eax*4 + 0x0036C100]   ; jump table
      ; table at 0x0036C100: 0x001234, 0x001250

C:    if (eax > 1) goto loc_default;
      uint32_t target = MEM32(eax * 4 + 0x0036C100);
      if (target == 0x001234) goto loc_001234;
      if (target == 0x001250) goto loc_001250;
      RECOMP_ITAIL(target);
      return;
```

Keeping the slots out of instruction decoding prevents pointer bytes from
creating calls, unresolved stubs or `RECOMP_UNIMPL` sites.

## Output Files

### Generated Code Structure

The lifter produces several output files:

**recomp_XXXX.c** (split files):
```c
#define RECOMP_GENERATED_CODE
#include "recomp_types.h"
#include "gen/recomp_funcs.h"

void sub_00011000(void) {
    uint32_t ebp;
    PUSH32(esp, ebp);
    ebp = esp;
    esp -= 0x10;
    eax = MEM32(ecx + 0x10);
    if (CMP_EQ(eax, 0)) goto loc_00011020;
    eax = MEM32(eax + 4);
    PUSH32(esp, eax);
    PUSH32(esp, 0xDEAD);
    sub_00012340();
    esp += 4;
    esp += 4;
loc_00011020:
    esp = ebp;
    POP32(esp, ebp);
    esp += 4; // pop return address
    return;
}

void sub_00011050(void) {
    // ... next function ...
}
```

**recomp_funcs.h**: Forward declarations for all translated functions:
```c
void sub_00011000(void);
void sub_00011050(void);
void sub_000110E0(void);
// ... 22,095 declarations ...
```

**recomp_dispatch.c**: Binary-searchable lookup table mapping Xbox VAs to function pointers:
```c
static const struct { uint32_t va; recomp_func_t fn; } dispatch_table[] = {
    { 0x00011000, sub_00011000 },
    { 0x00011050, sub_00011050 },
    { 0x000110E0, sub_000110E0 },
    // ... sorted by VA for binary search ...
};
static const size_t dispatch_table_size = 22097;
```

### Splitting

With 22,095 functions, a single C file would be enormous and slow to compile. The `--split N` option distributes functions across multiple files, each containing at most N functions:

```bash
py -3 -m tools.recomp "default.xbe" --all --split 1000
```

This produces `recomp_0000.c` through `recomp_0022.c` (23 files for Burnout 3).

## Code Size

The translation is intentionally verbose -- it prioritizes correctness over readability. Each x86 instruction becomes 1-3 lines of C. For Burnout 3:

- Input: 2.73 MB of x86 (approximately 650,000 instructions)
- Output: 4.43 million lines of C
- Compile time: ~65 seconds with MSVC (Release, full optimization)

The C compiler's optimizer eliminates most of the overhead. The final binary is roughly 2-3x the size of the original x86 code, which is acceptable.

## Invocation

```bash
py -3 -m tools.recomp "path/to/default.xbe" --all --split 1000
```

Options:
- `--all`: translate all detected functions (default: only translate functions reachable from entry point)
- `--split N`: maximum functions per output file
- `--gen-dir <dir>`: where to write the split files (default: `src/game/recomp/gen/`; JSRF-PC uses `port/recomp/gen`)
- `--verbose`: print per-function translation progress

JSRF-PC's full command, with the options this game needs, is in
[building-on-linux.md, step 4](../building-on-linux.md#steps).

The output directory is typically gitignored because the generated files are large (200+ MB total) and can be regenerated from the XBE at any time.

## After Generation

The generated files are used as they come out, and never patched
([project-rules.md](../project-rules.md), Where code goes 3). Each kind of
change the toolkit once made by hand to them has its place:

- A function written by hand goes in `port/` (Where code goes 6), and
  `--exclude-manual port/overrides` leaves its generated body out.
- A trace on a function's entry comes from `--trace-functions`.
- A jump table the lifter got wrong, or any other wrong code, is fixed in the
  lifter, and the code is made again.
- Hand-written code reads the game's globals through the memory macros, at
  named addresses (as `MEM32(D3D_DEVICE)` in port/overrides/), so
  nothing is declared in the generated files.

## Limitations

1. **Self-modifying code**: the lifter assumes code is static. Xbox games rarely use self-modifying code, but some copy protection schemes do.

2. **FS segment**: x86 `fs:` segment overrides (used for Thread Information Block access) are dropped. The lifter translates `mov eax, fs:[0x28]` as `MEM32(0x28)`, which reads from the wrong memory. This affects ~35 instructions in Burnout 3.

3. **Precise flag behavior**: the `CMP_*` macros handle common flag patterns, but exotic sequences (e.g., using carry flag from arithmetic to feed into a conditional branch 10 instructions later) may require manual intervention.

4. **Exception handling**: the original code uses SEH for error recovery (e.g., catching access violations from bad pointers). The translated code cannot use SEH in the same way because it's not real x86 code. A Vectored Exception Handler (VEH) partially bridges this gap.
