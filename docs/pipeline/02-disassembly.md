# Step 2: Disassembly and Function Detection

> **From the xboxrecomp toolkit,** by Ned Heller (sp00nznet), written for
> the toolkit's own work, much of it on Burnout 3: Takedown, on Windows with
> Direct3D 11. JSRF-PC keeps it for how the pipeline and runtime work. Where
> it differs from how JSRF-PC is built or changed,
> [building-on-linux.md](../building-on-linux.md) and
> [project-rules.md](../project-rules.md) are right, and this doc is out
> of date there: say so. The generated code is never edited, and a bug is
> fixed where it starts, not stubbed out or guarded around.

## Why a Custom Disassembler?

Tools like IDA Pro and Ghidra are excellent for interactive reverse engineering, but they are not designed for pipeline automation. The static recompiler needs structured, machine-readable output -- JSON files containing every function boundary, every cross-reference, and every string location. This output feeds directly into the lifter (Step 4) which translates x86 instructions to C code.

A custom disassembler also lets us tune heuristics specifically for Xbox executables. We know the compiler (MSVC from the XDK), the calling conventions (cdecl, stdcall, thiscall), and the optimization settings (LTCG for library code, standard for game code). These constraints dramatically improve function detection accuracy.

## Disassembly Engine: Capstone

The disassembler uses [Capstone](https://www.capstone-engine.org/), a lightweight multi-architecture disassembly framework. For Xbox recompilation, we use Capstone in x86-32 mode:

```python
from capstone import Cs, CS_ARCH_X86, CS_MODE_32

md = Cs(CS_ARCH_X86, CS_MODE_32)
md.detail = True  # Enable operand details

for insn in md.disasm(code_bytes, start_va):
    print(f"0x{insn.address:08X}  {insn.mnemonic}  {insn.op_str}")
```

Capstone gives us:
- Instruction mnemonic and operands
- Operand types (register, immediate, memory)
- Memory operand decomposition (base + index*scale + displacement)
- Instruction groups (call, jump, return, interrupt)

## Disassembly Strategies

### Linear Sweep

The simplest approach: start at the beginning of .text and decode every byte sequentially. This works because MSVC-compiled code is densely packed with no gaps between functions (the linker fills alignment padding with `int 3` / `0xCC` bytes).

```
Linear sweep:
  0x00011000: push ebp           -- start of function
  0x00011001: mov ebp, esp
  0x00011003: sub esp, 0x10
  ...
  0x0001104A: ret
  0x0001104B: int3               -- padding
  0x0001104C: int3
  0x0001104D: int3
  0x0001104E: int3
  0x0001104F: int3
  0x00011050: push ebp           -- next function
```

**Advantage**: Simple, covers all code.
**Problem**: Data embedded in code (jump tables, constants) will be misinterpreted as instructions, and the resulting garbage can desynchronize the decoder for subsequent real instructions.

### Recursive Descent

Start at known entry points (the XBE entry point, kernel thunk targets) and follow the control flow graph:

1. Decode the instruction at the current address
2. If it's a `call`, add the target to the work queue
3. If it's a conditional branch, add both the taken and not-taken paths
4. If it's an unconditional jump, follow only the target
5. If it's a `ret` or `int 3`, stop this path
6. Continue until the work queue is empty

```python
work_queue = {entry_point}
visited = set()

while work_queue:
    addr = work_queue.pop()
    if addr in visited or not in_text_section(addr):
        continue
    visited.add(addr)

    insn = decode(addr)
    if insn.is_call():
        work_queue.add(insn.target)
        work_queue.add(addr + insn.size)
    elif insn.is_cond_branch():
        work_queue.add(insn.target)
        work_queue.add(addr + insn.size)
    elif insn.is_uncond_jump():
        work_queue.add(insn.target)
    elif insn.is_ret():
        pass  # end of path
    else:
        work_queue.add(addr + insn.size)
```

**Advantage**: Only visits reachable code, never misinterprets data as code.
**Problem**: Misses unreachable functions (dead code, functions only called via vtables or function pointers).

### Combined Approach

The production disassembler uses both:

1. Recursive descent from the entry point to find all reachable code
2. Linear sweep to find functions missed by recursive descent
3. Cross-validation: if linear sweep finds a valid-looking function prologue that recursive descent missed, add it

This combined approach achieves near-complete coverage. For Burnout 3, it identifies 22,095 functions across the 2.73 MB .text section.

## Function Detection Strategies

Finding where functions start and end is harder than it sounds. The disassembler uses multiple heuristics:

### Call Target Analysis

Every `call` instruction (opcode `0xE8` for near calls) provides a direct function address. This is the most reliable method. For Burnout 3, call target analysis alone finds roughly 15,000 functions.

```python
for insn in all_instructions:
    if insn.mnemonic == 'call' and insn.operand_type == IMMEDIATE:
        functions.add(insn.target)
```

### Prologue Pattern Matching

MSVC generates predictable function prologues:

**Standard frame:**
```asm
push ebp
mov ebp, esp
sub esp, <frame_size>
```

**FPO (Frame Pointer Omission):**
```asm
sub esp, <frame_size>
push ebx            ; callee-saved registers
push esi
push edi
```

**SEH (Structured Exception Handling):**
```asm
push <handler_offset>
call __SEH_prolog    ; 0x00244784 in Burnout 3
```

**Naked/leaf functions:**
```asm
mov eax, [esp+4]     ; no prologue at all, just starts working
```

The disassembler scans for these patterns at addresses not already identified as mid-function. Prologue matching catches functions that are never called directly (only through vtables or function pointers).

### Function starts after a return

A prologue or a constant return just after a `ret` can be another path
through the same function. The finder checks aligned starts past padding
first, then starts immediately after returns. Each sweep visits candidates
in address order and tracks the furthest end of all bodies seen so far.

An alias can share another function's code. Its provisional limit can also
extend across several unrelated functions. The finder measures each alias
with the same branch and switch walk it uses for ordinary functions. It
measures each new start immediately, so later return paths stay inside the
body and a separate function at its end remains eligible. Only bodies that
start earlier can exclude a candidate. A table pointer to the prologue
itself leaves it eligible for promotion to an ordinary function.

### Final alias boundaries

The finder records an exclusive upper limit when it discovers an alternate
entry. Later passes can add ordinary starts and shorten existing bodies.
For example, a branch that used to keep a later block in the body may now
leave it, so the body can end at a return before the new start.

Each time the finder builds aliases it looks up the enclosing ordinary
function again. Aliases inside it can overlap each other up to its current
end. In a gap, the next ordinary start and the section's backed bytes
limit the search, with just enough zero fill to finish a crossing
instruction. The finder always respects a shorter recorded limit.

When another alias occurs before that limit, the finder walks the first
body through fallthrough, forward branches and switch arms. If the body
ends before or at the next entry, that entry bounds the alias as usual.
If the walk reaches through the entry, the first function becomes a
`gap_owner` with the measured end. Interior entries remain callable and
share that end. This keeps a comparison with its conditional branch and
lets a nested switch reach its local labels. Ownership is recomputed on
each pass so a later ordinary start can still shorten the body.

The finder applies these bounds before following tail jumps. A reachable
branch across a new boundary can therefore give its target a callable
entry. The translator handles fallthrough into the next entry. The finder
counts instructions and collects calls only within the resulting ranges.

### Checking weak function starts

The gap prologue, immediate, switch follower and data pointer passes share
one check before accepting a start. It applies to alternate entries inside
known bodies too. A run of padding can decode all the way to the next
function's return, so a successful decode alone cannot establish an entry.

The finder checks the original bytes for MSVC's `int3`, `nop` and no-op
`lea` fillers. It treats `mov edi, edi` as padding only two bytes past a
dword boundary. An aligned hot-patch prologue remains eligible. Only a
boundary search advances past padding. An immediate or pointer naming a
pad supplies no evidence for the code beyond it.

Each pass indexes the measured switch ranges and extends them through
the data the follower walk can identify, including byte indices, adjacent
tables and the CRT's `VC20XC00` exception handler signature. A reference
into the middle of that data is excluded too. The end is exclusive, so
the handler or another function packed immediately afterwards still
gets the usual body and coverage checks.

### Address-taken tail thunks

JSRF registers an exit callback that loads `ecx` and jumps directly to a
destructor. The gap prologue pass finds the destructor after the finder
has already scanned the immediate that names the callback.

The finder saves unresolved thunk addresses with their jump destinations.
After building late entries and following their branches, it rechecks
only thunks whose destinations now match an exact function start. The
thunk must still pass the weak entry checks and lie in a gap. Each new
batch can establish destinations for another batch. A chain with no
independently discovered destination stays unresolved.

### Jump Table Analysis

MSVC can embed a switch's array of case addresses in the code section.
For example, this dispatch uses 16 pointers starting at `arms`.

```asm
cmp eax, 15              ; switch variable range check
ja default_case
jmp [eax*4 + arms]
```

After the linear sweep, `DisasmEngine.resync_jump_tables` checks the
comparison on the index register. A `ja` guard allows indices through the
compared value, while `jae` excludes it. Between the comparison and branch
the finder accepts one memory store (`mov`) or a 32-bit register `pop`
that preserves the index. Since `pop` changes ESP, it cannot preserve an
ESP index. In a two-level switch the guard sizes a byte lookup. The highest
slot selected by those bytes gives the last pointer in the table.

The finder checks that the full table fits and its targets point into
the same section. It removes instructions decoded over those slots and
resumes decoding at the end. This works for two-entry switches and keeps
the preceding return intact even when its bytes resemble another target.
Without a recognized guard, as in masked copy loops, the finder still
scans for at least three pointers and can recover a table indexed from
its last slot or starting one slot past the displacement.

### Cross-Reference Building

Cross-references (xrefs) track every place a given address is referenced -- called, jumped to, or used as data. For Burnout 3, the disassembler builds 163,787 cross-references.

Xrefs are categorized:
- **Code→Code call**: `call 0x001234` at address X (X calls the function at 0x001234)
- **Code→Code jump**: `jmp 0x001234` (control flow within or between functions)
- **Code→Data read**: `mov eax, [0x004D5370]` (reads from a global variable)
- **Code→Data write**: `mov [0x004D5370], eax` (writes to a global variable)
- **Data→Code**: a function pointer stored in .rdata (vtable entry, callback)
- **Data→Data**: a pointer stored in a data section (linked list, pointer array)

Xrefs are essential for function identification (Step 3) and debugging (Step 6). When you see a crash at address X, the xref database tells you every function that calls X and every global variable X touches.

## Challenges

### Variable-Length Instructions

x86 instructions range from 1 to 15 bytes. If the disassembler starts decoding at the wrong offset (even by 1 byte), it will produce a completely different and wrong instruction stream. This is why data embedded in code is so dangerous -- it throws off the alignment.

MSVC mitigates this by aligning functions to 16-byte boundaries and filling gaps with `int 3` (0xCC), which is a single-byte instruction. The disassembler uses 0xCC bytes as synchronization points.

### Statically Linked Libraries

The .text section contains not just game code but also:
- C Runtime (CRT): ~200 functions (memcpy, malloc, printf, etc.)
- D3D8 LTCG: Direct3D 8 wrapper compiled with Link-Time Code Generation
- RenderWare 3.7: Criterion's custom engine fork (~3,000+ functions)
- XDK utilities: XMV decoder, DSOUND, XONLINE, etc.

All of this code is baked into the .text section with no clear boundaries. The function identification step (Step 3) addresses categorizing these, but the disassembler must first correctly detect all function boundaries regardless of origin.

### LTCG (Link-Time Code Generation)

Some XDK libraries are compiled with LTCG, which allows the compiler to inline and reorganize code across translation unit boundaries. This produces:
- Functions that don't follow standard prologue patterns
- Code interleaved from different source files
- Aggressive register allocation that doesn't match standard calling conventions

LTCG code requires more aggressive heuristics -- relying on call targets and return instructions rather than prologue patterns.

### Computed Jumps

Beyond switch statement jump tables, some code uses computed jumps for optimization:

```asm
lea eax, [func_table]
add eax, ecx
jmp eax
```

These must be analyzed to determine all possible targets. If the range is unknown, the disassembler logs a warning and the lifter may need a manual override.

## Output Files

The disassembler writes the analysis as JSON files.

### functions.json

```json
[
  {
    "start": "0x00011000",
    "end": "0x0001104A",
    "size": 74,
    "name": "sub_00011000",
    "section": ".text",
    "jump_table_ranges": [["0x00011020", "0x00011028"]]
  }
]
```

This example shows selected fields. Each function or alias that overlaps
a measured jump table carries the full slot range in `jump_table_ranges`.
Each pair gives the first slot's address and the exclusive end in hex.
The function keeps its original extent. Padding, guessed trailers and
unmeasured dispatches contribute no ranges.

### labels.json

Labels are intra-function branch targets -- addresses that are jumped to but are not function entries:

```json
{
  "labels": {
    "0x00011020": {"function": "0x00011000", "type": "branch_target"},
    "0x00011035": {"function": "0x00011000", "type": "jump_table_case"},
    ...
  }
}
```

### xrefs.json

```json
{
  "xrefs": [
    {"from": "0x001D2810", "to": "0x00011000", "type": "call"},
    {"from": "0x00015600", "to": "0x004D5370", "type": "data_read"},
    ...
  ],
  "count": 163787
}
```

### strings.json

All ASCII and Unicode strings found in .rdata, with their cross-references:

```json
{
  "strings": [
    {
      "address": "0x0036C100",
      "value": "RwEngineInit",
      "encoding": "ascii",
      "xrefs": ["0x00145670", "0x00145690"]
    },
    ...
  ]
}
```

## Invocation

```bash
py -3 -m tools.disasm "path/to/default.xbe" --text-only
```

The `--text-only` flag restricts disassembly to the .text section (game code). Without it, the tool also processes the named library sections (XMV, DSOUND, etc.), which adds time but increases coverage for games that call library code via indirect jumps.

Additional options:
- `--output-dir <dir>`: where to write JSON files (default: `output/`)
- `--verbose`: print progress and statistics
- `--dump-asm`: also write a human-readable assembly listing (.asm file)

## Verification

After disassembly, sanity-check the results:

1. **Function count**: should be in the thousands for a large game. Burnout 3 has 22,095 functions in 2.73 MB of code -- roughly one function per 130 bytes on average.
2. **Coverage**: the total bytes covered by identified functions should be close to the section size. Gaps are expected (alignment padding, embedded data), but large unexplained gaps suggest missed functions.
3. **Entry point**: the decoded entry point from Step 1 should appear as a function in the output.
4. **No overlaps**: no two functions should claim the same address range. If they do, the function boundary detection has a bug.
