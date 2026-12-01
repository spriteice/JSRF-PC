#!/usr/bin/env python3
"""Split one C file into units, by job, as a pure move.

    python3 tools/split_units.py SPEC [--dry] [--root DIR]

SPEC is a Python file that names the source file, the units to make, and
which of its lines go to each; the tool writes the units, a units header
that the source file and the units share, and the source file without what
went, in the working tree at --root (the current folder by default), and
prints what it made shared. With --dry it writes nothing. Every line is
moved as it was, with only what a move needs: a function or variable that
another file now uses loses its `static` and gets a declaration in the
header; the types, defines and inline functions more than one file uses go
to the header, each with the comment above it; a unit's lines inside an
#if are wrapped in that #if again; and each unit starts with its head
comment and the header's #include. tools/move_check.py then checks the
result: every line taken out arrives somewhere.

What SPEC sets (paths from the tree's root):

  SRC          the file to split.
  HEADER       the units header to write, or, with HEADER_APPEND, to add to.
  HEADER_HEAD  the new header's head comment.
  PRELUDE      (first, last): SRC's lines of #includes and the like, which
               the header takes and SRC replaces with its #include.
  UNITS        [(file, head comment, [(start, end), ...]), ...]: each unit,
               in SRC's folder, and its ranges of SRC. A start or an end is a
               line number or a name (a function, variable, type or #define;
               "kind:name" to choose, kind one of func, data, type, macro):
               a name's start takes the comment above it, its end its last
               line. A head comment of None adds to an existing file.
  AUTO_DATA    True: a static variable outside every range, used by one unit
               only and not by SRC, goes to that unit, and so does a run of
               #defines on adjacent lines that only one unit uses.
  TYPE_NAMES   {variable: tag}: a shared variable of an unnamed struct type
               gets that tag, its struct defined in the header.
  ARRAY_DECL   {variable: "[size]"}: the size for a shared unsized array's
               declaration.
  FORCE_HEADER names whose definitions go to the header anyway.
  NO_HEADER_LINES  lines whose item stays where it is.
  KEEP_LEAD    names whose comment above stays in SRC when they go to the
               header.
  RELOCATE     [(start, end, line)]: comment lines that go with the item at
               that line, before its own comment.
  HEADER_APPEND  True: add to HEADER, which exists, in a block per unit
               headed BLOCK_FMT (default "/* {unit} */"), with the
               declarations whose names match DECL_GROUPS' patterns
               ([(pattern, comment)]) in a group of their own.
  INCLUDES     {unit: [#include lines]}: a unit's own includes, for
               HEADER_APPEND.
  POST         a function given {path: [lines]} before they are written.

It reads C as this project writes it (one declaration or definition at a
time at file scope, braces balanced in each #if branch) and stops, saying
why, at what it can't split: a line given to two units, an item split
between two, a range that opens an #if it doesn't close, or a shared
variable of an unnamed struct type or unsized array not named in
TYPE_NAMES or ARRAY_DECL. Standard library only; its test,
tools/test_split_units.py, splits made-up files and compiles them.
"""
import argparse
import collections
import os
import re
import sys

KEYWORDS = set("""auto break case char const continue default do double else enum extern float for goto if
inline int long register restrict return short signed sizeof static struct switch typedef union unsigned void
volatile while _Bool _Complex _Imaginary _Thread_local _Atomic _Alignas _Alignof _Noreturn _Static_assert
__attribute__ __thread __inline __inline__ __restrict __volatile__ __asm__ asm defined bool""".split())

def strip(src):
    out = []; i = 0; n = len(src)
    while i < n:
        c = src[i]
        if c == '/' and i + 1 < n and src[i+1] == '*':
            j = src.find('*/', i + 2); j = n if j < 0 else j + 2
            out.append(''.join(ch if ch == '\n' else ' ' for ch in src[i:j])); i = j
        elif c == '/' and i + 1 < n and src[i+1] == '/':
            j = src.find('\n', i); j = n if j < 0 else j
            out.append(' ' * (j - i)); i = j
        elif c in '"\'':
            q = c; j = i + 1
            while j < n and src[j] != q and src[j] != '\n':
                if src[j] == '\\': j += 1
                j += 1
            j += 1
            out.append(q + ''.join(ch if ch == '\n' else ' ' for ch in src[i+1:j-1]) + q); i = j
        else:
            out.append(c); i += 1
    return ''.join(out)

IDENT = re.compile(r'[A-Za-z_]\w*')

def comment_open_at_eol(src):
    """Per line: whether a /* comment is still open at its end."""
    out = []; i = 0; n = len(src); inc = False
    while i < n:
        c = src[i]
        if inc:
            if c == '*' and i + 1 < n and src[i+1] == '/': inc = False; i += 2; continue
        elif c == '/' and i + 1 < n and src[i+1] == '*': inc = True; i += 2; continue
        elif c == '/' and i + 1 < n and src[i+1] == '/':
            while i < n and src[i] != '\n': i += 1
            continue
        elif c in '"\'':
            q = c; i += 1
            while i < n and src[i] != q and src[i] != '\n':
                if src[i] == '\\': i += 1
                i += 1
            if i < n and src[i] == q: i += 1
            continue
        if c == '\n': out.append(inc)
        i += 1
    out.append(inc)
    return out

class Item:
    def __init__(self):
        self.typenames = []
    def __repr__(self):
        return f"<{self.kind} {self.a}-{self.b} {self.names} static={self.static}>"

def parse(path):
    src = open(path, encoding='utf-8').read()
    raw = src.split('\n')
    if raw and raw[-1] == '':
        raw = raw[:-1]
    s = strip(src).split('\n')
    cont = comment_open_at_eol(src)
    items = []
    depth = 0
    i = 0
    n = len(raw)
    ctx = []          # stack of conditional directive line numbers (1-based)
    ctxs = {}
    pending_start = None
    fmacros = set()   # function-like macros defined so far
    while i < n:
        ln = i + 1
        st = s[i].strip()
        if depth == 0 and pending_start is None and st == '':
            i += 1; continue
        if st.startswith('#') and depth == 0 and pending_start is None:
            j = i
            while raw[j].rstrip().endswith('\\') and j + 1 < n:
                j += 1
            while cont[j] and j + 1 < n:       # a comment run on from the line
                j += 1
            it = Item(); it.a = ln; it.b = j + 1; it.kind = 'pp'; it.pp = st[1:].strip()
            it.static = False; it.inline = False; it.isdef = False; it.tls = False
            d = it.pp
            m = re.match(r'(\w+)', d); dname = m.group(1) if m else ''
            it.names = []
            if dname == 'define':
                mm = re.match(r'define\s+(\w+)', d)
                it.names = [mm.group(1)] if mm else []
                it.kind = 'macro'
                if re.match(r'define\s+\w+\(', d):
                    fmacros.add(mm.group(1))
            elif dname in ('if', 'ifdef', 'ifndef'):
                it.kind = 'if'
            elif dname in ('else', 'elif'):
                it.kind = 'else'
            elif dname == 'endif':
                it.kind = 'endif'
            elif dname == 'include':
                it.kind = 'include'
            elif dname == 'undef':
                it.kind = 'undef'; mm = re.match(r'undef\s+(\w+)', d); it.names = [mm.group(1)] if mm else []
            it.ctx = tuple(ctx)
            if it.kind == 'if':
                ctx.append(ln)
            elif it.kind == 'else':
                ctx[-1] = ln     # the line of the #if or #else that opened this branch
            elif it.kind == 'endif':
                ctx.pop()
            items.append(it)
            i = j + 1
            continue
        if st.startswith('#'):
            # directive inside a function or a statement: track nothing (must be balanced)
            i += 1; continue
        if pending_start is None:
            pending_start = ln
            pending_ctx = tuple(ctx)
        mc = re.fullmatch(r'(\w+)\s*\(([^()]*)\)', st)
        if depth == 0 and pending_start == ln and mc and mc.group(1) in fmacros:
            # a function-like macro used as a definition, with no `;`
            # (MENU_NAV_WRAP(00069040) defines sub_00069040): an item alone
            it = Item(); it.a = it.b = ln; it.ctx = pending_ctx; it.pp = None
            it.stext = s[i]; it.kind = 'assert'; it.names = []
            it.static = False; it.inline = False; it.isdef = False; it.tls = False
            items.append(it)
            pending_start = None
            i += 1; continue
        for ch in s[i]:
            if ch == '{': depth += 1
            elif ch == '}': depth -= 1
        endfunc = False
        if depth == 0 and st.endswith('}'):
            hd = ' '.join(s[pending_start-1:ln]).split('{', 1)[0]
            endfunc = (')' in hd and '=' not in hd and not re.search(r'\b(struct|union|enum)\b\s*\w*\s*$', hd.strip()))
        if depth == 0 and (st.endswith(';') or endfunc):
            # a function body ends with '}' ; a declaration with ';'
            while cont[ln-1] and ln < n:        # a comment run on from the line
                ln += 1; i += 1
            it = Item(); it.a = pending_start; it.b = ln; it.ctx = pending_ctx; it.pp = None
            body = '\n'.join(s[pending_start-1:ln])
            it.stext = body
            classify(it, body)
            items.append(it)
            pending_start = None
        i += 1
    if pending_start is not None:
        raise SystemExit(f"split_units: {path}: unterminated item at {pending_start}")
    for it in items:
        it.text = '\n'.join(raw[it.a-1:it.b])
        if it.kind in ('macro', 'if', 'else', 'endif', 'include', 'undef', 'pp'):
            it.stext = '\n'.join(s[it.a-1:it.b])
            body = it.stext
            if it.kind == 'macro':
                body = re.sub(r'^\s*#\s*define\s+\w+', '', body)
            it.refs = set(IDENT.findall(body)) - KEYWORDS
        else:
            it.refs = set(IDENT.findall(it.stext)) - KEYWORDS - set(it.names if it.kind != 'func' else [])
            if it.kind == 'func':
                it.refs.discard(it.names[0])
    return raw, s, items

def top_level_text(body):
    """body with everything inside braces/parens removed (kept as markers)."""
    out = []; d = 0
    for ch in body:
        if ch in '{':
            if d == 0: out.append('{')
            d += 1
        elif ch == '}':
            d -= 1
            if d == 0: out.append('}')
        elif d == 0:
            out.append(ch)
    return ''.join(out)

def classify(it, body):
    it.static = False; it.inline = False; it.isdef = False; it.names = []; it.tls = False
    flat = ' '.join(body.split())
    head = flat.split('{', 1)[0]
    toks = IDENT.findall(head)
    it.static = 'static' in toks
    it.inline = 'inline' in toks or '__inline' in toks or '__inline__' in toks
    it.tls = any(t in ('__thread', '_Thread_local', 'RECOMP_TLS', 'THREAD_LOCAL') for t in toks)
    # remove __attribute__((...)) groups
    def drop_attr(t):
        while True:
            m = re.search(r'__attribute__\s*\(\(', t)
            if not m: return t
            d = 0; k = m.start()
            j = m.end() - 2
            while j < len(t):
                if t[j] == '(': d += 1
                elif t[j] == ')':
                    d -= 1
                    if d == 0: break
                j += 1
            t = t[:k] + ' ' + t[j+1:]
    h = drop_attr(head)
    is_typedef = re.match(r'\s*typedef\b', h) is not None
    is_func = (not is_typedef and re.search(r'\)\s*(?:\w+\s*)*\{', drop_attr(flat)) is not None
               and flat.rstrip().endswith('}') and not re.match(r'\s*(static\s+)?(const\s+)?(struct|union|enum)\b[^(]*\{', h))
    if _Static(h):
        it.kind = 'assert'; return
    if is_func:
        m = re.search(r'([A-Za-z_]\w*)\s*\([^()]*(?:\([^()]*\)[^()]*)*\)\s*(?:\w+\s*)*$', h.strip())
        it.kind = 'func'; it.isdef = True
        it.names = [m.group(1)] if m else ['?']
        return
    tl = top_level_text(flat)
    # struct/union/enum definition with or without declarators
    if is_typedef:
        it.kind = 'type'
        names = []
        mt = re.match(r'\s*typedef\s+(?:const\s+)?(?:struct|union|enum)\s+(\w+)', h)
        if mt: names.append(mt.group(1))
        # typedef name: last identifier before ';' at top level, or function-pointer typedef
        mf = re.search(r'\(\s*\*\s*(\w+)\s*\)', tl)
        if mf and '{' not in tl.split(mf.group(0))[0][-1:]:
            names.append(mf.group(1))
        else:
            mm = re.findall(r'(\w+)\s*(?:\[[^\]]*\])*\s*[;,]', tl)
            names += mm
        if re.search(r'\benum\b', h):
            names += enum_consts(flat)
        it.names = names
        return
    me = re.match(r'\s*(?:static\s+)?(?:const\s+)?(struct|union|enum)\s*(\w*)\s*\{', flat)
    if me:
        tag = me.group(2)
        after = tl.split('}', 1)[1] if '}' in tl else ''
        decls = declarator_names(after)
        names = []
        if me.group(1) == 'enum':
            names += enum_consts(flat)
        if decls:
            it.kind = 'data'; it.isdef = True
            it.names = decls
            it.typenames = ([tag] if tag else []) + names
        else:
            it.kind = 'type'; it.names = ([tag] if tag else []) + names
        return
    # prototype or data
    if re.search(r'\bextern\b', h):
        it.kind = 'extern'; it.names = declarator_names(tl)
        return
    # function prototype: name ( ... ) ;  at top level (not a function pointer variable)
    mp = re.match(r'^(.*?)\b([A-Za-z_]\w*)\s*\(([^()]|\([^()]*\))*\)\s*(?:__attribute__\s*\(\(.*\)\)\s*)*;\s*$', drop_attr(flat))
    if mp and '=' not in flat.split('(')[0]:
        pre = flat.split(mp.group(2))[0]
        if not pre.rstrip().endswith('(*') and not re.search(r'\(\s*\*\s*$', pre):
            it.kind = 'proto'; it.names = [mp.group(2)]
            return
    it.kind = 'data'; it.isdef = True
    it.names = declarator_names(tl)

def _Static(h):
    return h.strip().startswith('_Static_assert')

def enum_consts(flat):
    inner = flat[flat.find('{')+1: flat.rfind('}')]
    out = []
    d = 0; cur = ''
    parts = []
    for ch in inner:
        if ch in '([': d += 1
        elif ch in ')]': d -= 1
        if ch == ',' and d == 0:
            parts.append(cur); cur = ''
        else:
            cur += ch
    parts.append(cur)
    for p in parts:
        m = re.match(r'\s*([A-Za-z_]\w*)', p)
        if m: out.append(m.group(1))
    return out

def declarator_names(tl):
    """names declared by a top-level declaration (text with braces collapsed)."""
    t = tl.strip().rstrip(';')
    # drop initializers at top level
    parts = []; d = 0; cur = ''
    for ch in t:
        if ch in '([': d += 1
        elif ch in ')]': d -= 1
        if ch == ',' and d == 0:
            parts.append(cur); cur = ''
        else:
            cur += ch
    parts.append(cur)
    names = []
    for p in parts:
        p = p.split('=')[0]
        p = re.sub(r'__attribute__\s*\(\(.*?\)\)', ' ', p)
        p = re.sub(r'\[[^\]]*\]', ' ', p)
        mf = re.search(r'\(\s*\*\s*(\w+)\s*\)', p)
        if mf:
            names.append(mf.group(1)); continue
        ids = [x for x in IDENT.findall(p) if x not in KEYWORDS]
        if ids:
            names.append(ids[-1])
    return names


# ---------------------------------------------------------------- the split
def uses_of(stext):
    """identifiers used, skipping member names after . or ->"""
    out = set()
    for m in IDENT.finditer(stext):
        k = m.start() - 1
        while k >= 0 and stext[k] in ' \t\n':
            k -= 1
        if k >= 0 and (stext[k] == '.' or (stext[k] == '>' and k > 0 and stext[k-1] == '-')):
            continue
        out.add(m.group(0))
    return out - KEYWORDS

def drop_static(line):
    return re.sub(r'\bstatic\s+', '', line, count=1)

def run(spec):
    SRC = spec['SRC']; HEADER = spec['HEADER']
    raw, s, items = parse(SRC)
    n = len(raw)
    # Lines an item holds (a comment run on from its last line among them):
    # never the comment above the next one.
    covered = set()
    for it in items:
        covered.update(range(it.a, it.b + 1))
    SRCU = os.path.basename(SRC)
    unit_of = [SRCU] * (n + 2)
    units = [SRCU] + [u[0] for u in spec['UNITS']]
    heads = {u[0]: u[1] for u in spec['UNITS']}
    chunks = {u: [] for u in units}
    def resolve(x, end):
        if isinstance(x, int):
            if not 1 <= x <= n:
                raise SystemExit(f"split_units: {SRC} has no line {x}")
            return x
        kind = None
        if ':' in x: kind, x = x.split(':', 1)
        cands = [it for it in items if x in it.names and (kind is None or it.kind == kind)
                 and it.kind not in ('pp', 'if', 'else', 'endif', 'include')]
        if kind is None:
            defs = [it for it in cands if it.kind in ('func', 'data', 'type', 'macro')]
            cands = defs or cands
        if not cands: raise SystemExit(f"split_units: no item named {x}")
        it = cands[0]
        if end: return it.b
        k = it.a - 1
        while k >= 1 and raw[k-1].strip() != '' and s[k-1].strip() == '' and k not in covered:
            k -= 1
        return k + 1
    spec['UNITS'] = [(p_, h_, [(resolve(a, False), resolve(b, True)) for a, b in r_]) for p_, h_, r_ in spec['UNITS']]
    for path, head, ranges in spec['UNITS']:
        for a, b in ranges:
            for ln in range(a, b + 1):
                if unit_of[ln] != SRCU:
                    raise SystemExit(f"split_units: line {ln} assigned twice")
                unit_of[ln] = path
            chunks[path].append((a, b))
    # RELOCATE: [(a, b, target_line)]: comment lines a..b go with the item
    # that starts at target_line, just before its lead comment.
    reloc = spec.get('RELOCATE', [])
    for a, b, tgt in reloc:
        for ln in range(a, b + 1):
            unit_of[ln] = unit_of[tgt]
    pa, pb = spec['PRELUDE']           # the include block: to the header
    prelude_lines = set(range(pa, pb + 1))
    for it in items:
        it.unit = unit_of[it.a]
        if unit_of[it.b] != it.unit:
            raise SystemExit(f"split_units: item {it} straddles units {it.unit} / {unit_of[it.b]}")
        it.uses = uses_of(it.stext) - set(it.names if it.kind in ('func', 'data', 'proto', 'extern') else [])
        if it.kind == 'macro':
            it.uses = uses_of(re.sub(r'^\s*#\s*define\s+\w+', '', it.stext))
        if it.kind == 'func':
            it.uses.discard(it.names[0])
    # conditional context: directive lines open at each line
    open_at = [None] * (n + 2)
    stack = []
    pp_by_line = {it.a: it for it in items if it.kind in ('if', 'else', 'endif')}
    for ln in range(1, n + 1):
        open_at[ln] = tuple(tuple(x) for x in stack)
        it = pp_by_line.get(ln)
        if it:
            if it.kind == 'if': stack.append([ln])
            elif it.kind == 'else': stack[-1].append(ln)
            elif it.kind == 'endif': stack.pop()
    def balanced(a, b):
        return open_at[a] == (open_at[b + 1] if b + 1 <= n else ())
    # AUTO_DATA: a static the source file defines outside every range, used
    # by one unit only and not by the source file, goes to that unit, with
    # the comment lines directly above it, so that it stays static.
    if spec.get('AUTO_DATA'):
        users_of = collections.defaultdict(set)
        for it in items:
            for nm in it.uses:
                users_of[nm].add(it.unit)
        for it in items:
            if it.kind != 'data' or it.unit != SRCU or it.a in prelude_lines or not it.static:
                continue
            us = set()
            for nm in it.names:
                us |= users_of.get(nm, set())
            if len(us) != 1 or SRCU in us:
                continue
            u = next(iter(us))
            k = it.a - 1
            while k >= 1 and raw[k-1].strip() != '' and s[k-1].strip() == '' and k not in covered and unit_of[k] == SRCU:
                k -= 1
            if not balanced(k + 1, it.b):
                continue
            for ln in range(k + 1, it.b + 1):
                unit_of[ln] = u
            for it2 in items:
                if k + 1 <= it2.a <= it.b:
                    it2.unit = u
            chunks[u].append((k + 1, it.b))
            print(f"AUTO_DATA: {' '.join(it.names)} ({it.a}) to {u}")
        # A run of #defines on adjacent lines, outside every range, that one
        # unit alone uses (and not the source file): to that unit, with the
        # comment lines directly above the run. By where the data above went.
        users_of = collections.defaultdict(set)
        for it in items:
            for nm in it.uses:
                users_of[nm].add(it.unit)
        runs = []
        for it in items:
            if it.kind != 'macro' or it.unit != SRCU or it.a in prelude_lines:
                if runs and runs[-1] and it.kind != 'macro': runs.append([])
                continue
            if runs and runs[-1] and runs[-1][-1].b + 1 == it.a:
                runs[-1].append(it)
            else:
                runs.append([it])
        for run_ in runs:
            if not run_: continue
            us = set()
            for it in run_:
                for nm in it.names:
                    us |= users_of.get(nm, set())
            if len(us) != 1 or SRCU in us:
                continue
            u = next(iter(us))
            first, last = run_[0], run_[-1]
            k = first.a - 1
            while k >= 1 and raw[k-1].strip() != '' and s[k-1].strip() == '' and k not in covered and unit_of[k] == SRCU:
                k -= 1
            if not balanced(k + 1, last.b):
                continue
            for ln in range(k + 1, last.b + 1):
                unit_of[ln] = u
            for it2 in items:
                if k + 1 <= it2.a <= last.b:
                    it2.unit = u
            chunks[u].append((k + 1, last.b))
            print(f"AUTO_DATA: #define {' '.join(nm for it in run_ for nm in it.names)} ({first.a}) to {u}")
        for u in chunks:
            chunks[u].sort()
    # leading comment block of each item
    def lead(it):
        a = it.a
        k = a - 1
        while k >= 1 and raw[k-1].strip() != '' and s[k-1].strip() == '' and k not in covered and unit_of[k] == it.unit:
            k -= 1
        return k + 1
    # check each unit chunk is balanced
    for u in units[1:]:
        for a, b in chunks[u]:
            if open_at[a] != open_at[b + 1] if b + 1 <= n else open_at[a] != ():
                raise SystemExit(f"split_units: {u}: chunk {a}-{b} isn't balanced: {open_at[a]} vs {open_at[min(b+1,n)]}")
    byname = collections.defaultdict(list)
    for it in items:
        if it.kind in ('func', 'data', 'type', 'macro', 'proto', 'extern'):
            for nm in it.names:
                byname[nm].append(it)
            for nm in it.typenames:
                byname[nm].append(it)
    # usage per unit
    def unit_uses(u, header):
        acc = set()
        for it in items:
            if it.unit == u and it not in header and it.a not in prelude_lines:
                acc |= it.uses
        # close over header items
        seen = set(); todo = list(acc)
        while todo:
            x = todo.pop()
            for it in byname.get(x, []):
                if it in header and id(it) not in seen:
                    seen.add(id(it)); 
                    for y in it.uses:
                        if y not in acc:
                            acc.add(y); todo.append(y)
        return acc
    movable = [it for it in items if it.a not in prelude_lines and it.a not in spec.get('NO_HEADER_LINES', []) and (
        it.kind in ('type', 'macro', 'assert', 'undef') or (it.kind == 'func' and it.static and it.inline))]
    header = set(it for it in items if it.a in prelude_lines)
    for nm in spec.get('FORCE_HEADER', []):
        for it in byname[nm]:
            header.add(it)
    tnames = spec.get('TYPE_NAMES', {})
    extra_uses = set()
    def decl_uses(it):
        if it.kind == 'data' and any(nm in tnames for nm in it.names):
            return it.uses
        head = it.stext.split('{', 1)[0] if it.kind == 'func' else it.stext
        if it.kind == 'data':
            d = 0; cut = len(head)
            for k, ch in enumerate(head):
                if ch in '([{': d += 1
                elif ch in ')]}': d -= 1
                elif ch == '=' and d == 0: cut = k; break
            head = head[:cut]
        return uses_of(head)
    outer = True
    while outer:
      outer = False
      changed = True
      while changed:
        changed = False
        uu = {u: unit_uses(u, header) for u in units}
        hdr_uses = set(extra_uses)
        for it in header:
            hdr_uses |= it.uses
        for it in movable:
            if it in header: continue
            names = set(it.names) | set(it.typenames)
            if it.kind == 'undef':
                names = set(it.names)
            used_elsewhere = any(names & uu[u] for u in units if u != it.unit)
            if used_elsewhere or names & hdr_uses:
                header.add(it); changed = True
      uu = {u: unit_uses(u, header) for u in units}
      hdr_uses = set(extra_uses)
      for it in header:
          hdr_uses |= it.uses
      # shared statics
      shared = {}
      defs = [it for it in items if it.kind in ('func', 'data') and it not in header]
      for it in defs:
          for nm in it.names:
              users = [u for u in units if u != it.unit and nm in uu[u]]
              if users or nm in hdr_uses:
                  shared[nm] = (it, users)
      new_extra = set(extra_uses)
      for nm, (it, users) in shared.items():
          new_extra |= decl_uses(it)
      if new_extra != extra_uses:
          extra_uses = new_extra; outer = True
    # anonymous struct data shared: need a type name
    problems = []
    for nm, (it, users) in shared.items():
        if it.kind == 'data' and re.match(r'\s*(static\s+)?(const\s+)?(volatile\s+)?(struct|union)\s*\{', it.stext) and nm not in tnames:
            problems.append(f"anonymous struct data shared: {nm} ({it.a}) used by {users}")
        if it.kind == 'data' and re.search(r'\[\s*\]', it.stext.split('=')[0]):
            if nm not in spec.get('ARRAY_DECL', {}):
                problems.append(f"unsized array shared: {nm} ({it.a}) used by {users}")
    if problems:
        raise SystemExit("split_units: " + "\n".join(problems))
    return dict(raw=raw, s=s, items=items, units=units, unit_of=unit_of, chunks=chunks, header=header,
                shared=shared, open_at=open_at, lead=lead, prelude=(pa, pb), byname=byname, uu=uu,
                reloc=reloc)


def emit(spec, R, write=True):
    raw, s, items, units = R['raw'], R['s'], R['items'], R['units']
    header, shared, open_at, lead = R['header'], R['shared'], R['open_at'], R['lead']
    unit_of = R['unit_of']; byname = R['byname']
    SRC = spec['SRC']; SRCU = units[0]; HEADER = spec['HEADER']
    tnames = spec.get('TYPE_NAMES', {})
    n = len(raw)
    directive = {it.a: it for it in items if it.kind in ('if', 'else', 'endif')}
    def dtext(ln):
        it = directive[ln]; return raw[it.a-1:it.b]
    drop = set()                     # lines not emitted where they are
    repl = {}                        # line -> replacement list of lines
    hdr_items = sorted(header, key=lambda it: it.a)
    pa, pb = R['prelude']
    keep_lead = set(spec.get('KEEP_LEAD', []))
    def hlead(it):
        return it.a if set(it.names) & keep_lead else lead(it)
    R['hlead'] = hlead
    for it in hdr_items:
        if pa <= it.a <= pb: continue
        for ln in range(hlead(it), it.b + 1):
            drop.add(ln)
    append = spec.get('HEADER_APPEND', False)
    hdr_names = set()
    if append:
        for hit in parse(HEADER)[2]:
            hdr_names |= set(hit.names) | set(hit.typenames)
    else:
        for ln in range(pa, pb + 1):
            drop.add(ln)
        repl[pa] = ['#include "%s"' % os.path.basename(HEADER)]
        drop.discard(pa)
    hdr_unit = {}                    # id(header item) -> the block it goes in
    gen_decls = []                   # (line, ctx, text)
    hdr_extra = {}                   # item.a -> replacement text lines for header items
    relocate = collections.defaultdict(list)   # unit -> proto lines to put at its top
    shared_items = {}
    for nm, (it, users) in shared.items():
        shared_items.setdefault(id(it), it)
    def first_static_line(it):
        for ln in range(it.a, it.b + 1):
            if re.search(r'\bstatic\b', s[ln-1]):
                return ln
        return None
    defined_in = {}
    for it in items:
        if it.kind in ('func', 'data'):
            for nm in it.names:
                defined_in.setdefault(nm, []).append(it)
    report = collections.defaultdict(list)
    for it in sorted(shared_items.values(), key=lambda x: x.a):
        names = [nm for nm in it.names if nm in shared]
        if it.kind == 'data' and any(nm in tnames for nm in it.names):
            nm = names[0]; tag = tnames[nm]
            whole = '\n'.join(raw[it.a-1:it.b])
            m = re.match(r'(\s*)static\s+((?:const\s+|volatile\s+)*)(struct|union)\s*\{(.*)\}\s*([^;{}]*?);(\s*(?:/\*[^\n]*\*/|//[^\n]*)?)$',
                         whole, re.S)
            if not m: raise SystemExit(f"split_units: can't name {nm}'s struct at {it.a}-{it.b}: {whole!r}")
            q = m.group(2)
            declr = m.group(5)
            bare = declr.split('=')[0].strip()
            body = (m.group(1) + '%s %s {%s};%s' % (m.group(3), tag, m.group(4), m.group(6))).split('\n')
            ind = m.group(1)             # the struct's own, not its last field line's
            hdr_extra[it.a] = (it, body, lead(it))
            for ln in range(lead(it), it.b + 1):
                drop.add(ln)
            repl[it.b] = [ind + '%s%s %s %s;' % (q, m.group(3), tag, declr)]
            drop.discard(it.b)
            gen_decls.append((it.a, open_at[it.a], 'extern %s%s %s %s;' % (q, m.group(3), tag, bare), it.unit, nm))
            report[it.unit].append(f"{nm} (struct {tag})")
            continue
        sl = first_static_line(it)
        if sl is not None and it.static:
            repl.setdefault(sl, [raw[sl-1]])
            repl[sl] = [drop_static(repl[sl][0])]
        # declaration
        if it.kind == 'func':
            protos = [p for p in byname[it.names[0]] if p.kind == 'proto']
            if protos and append:
                for p in protos:
                    if p.static:
                        psl = first_static_line(p); repl[psl] = [drop_static(raw[psl-1])]
                    if p.unit != it.unit:
                        for ln in range(p.a, p.b + 1): drop.add(ln)
                hd = ' '.join(s[it.a-1:it.b]).split('{', 1)[0]
                hd = drop_static(' '.join(hd.split()))
                gen_decls.append((it.a, open_at[it.a], hd.strip() + ';', it.unit, it.names[0]))
            elif protos:
                for p in protos:
                    if p.static:
                        psl = first_static_line(p)
                        repl[psl] = [drop_static(raw[psl-1])]
                    header.add(p); hdr_unit[id(p)] = it.unit
                    for ln in range(hlead(p), p.b + 1):
                        drop.add(ln)
                    break
                # other protos stay (static removed)
                for p in protos[1:]:
                    if p.static:
                        psl = first_static_line(p); repl[psl] = [drop_static(raw[psl-1])]
            else:
                hd = ' '.join(s[it.a-1:it.b]).split('{', 1)[0]
                hd = drop_static(' '.join(hd.split()))
                gen_decls.append((it.a, open_at[it.a], hd.strip() + ';', it.unit, it.names[0]))
        else:
            t = ' '.join(' '.join(s[it.a-1:it.b]).split())
            # cut the initializer at top level
            d = 0; cut = len(t)
            for k, ch in enumerate(t):
                if ch in '([{': d += 1
                elif ch in ')]}': d -= 1
                elif ch == '=' and d == 0: cut = k; break
                elif ch == ';' and d == 0: cut = k; break
            t2 = drop_static(t.rstrip().rstrip(';'))
            # the type before the first declarator, then each declarator
            first = it.names[0]
            mfirst = re.search(r'(\(\s*)?[\*\s]*\b%s\b' % re.escape(first), t2)
            prefix = t2[:mfirst.start()].strip()
            rest = t2[mfirst.start():]
            parts = []; d = 0; cur = ''
            for ch in rest:
                if ch in '([{': d += 1
                elif ch in ')]}': d -= 1
                if ch == ',' and d == 0:
                    parts.append(cur); cur = ''
                else:
                    cur += ch
            parts.append(cur)
            declared = {}
            for part in parts:
                dd = 0; cutp = len(part)
                for k, ch in enumerate(part):
                    if ch in '([{': dd += 1
                    elif ch in ')]}': dd -= 1
                    elif ch == '=' and dd == 0: cutp = k; break
                dcl = part[:cutp].strip()
                for nm2 in it.names:
                    if re.search(r'\b%s\b' % re.escape(nm2), dcl):
                        declared[nm2] = dcl
            needs_decl = True
            for nm2 in names:
                if not needs_decl: break
                dcl = declared.get(nm2, nm2)
                if nm2 in spec.get('ARRAY_DECL', {}):
                    dcl = re.sub(r'\b%s\s*\[\s*\]' % nm2, nm2 + spec['ARRAY_DECL'][nm2], dcl)
                gen_decls.append((it.a, open_at[it.a], 'extern %s %s;' % (prefix, dcl), it.unit, nm2))
            # duplicate tentative definitions in other units go
            for nm in names:
                for other in defined_in.get(nm, []):
                    if other is not it and other.unit != it.unit:
                        for ln in range(other.a, other.b + 1): drop.add(ln)
                    elif other is not it:
                        osl = first_static_line(other)
                        if osl: repl[osl] = [drop_static(raw[osl-1])]
        report[it.unit].extend(names)
    # declarations of names defined outside this file, used by a unit that
    # doesn't hold one: a copy in the header
    uu = R['uu']
    have = set()
    for it in items:
        if it.kind not in ('proto', 'extern') or it.static: continue
        for nm in it.names:
            if any(d.kind in ('func', 'data') for d in defined_in.get(nm, [])):
                continue          # defined here: the shared logic declares it
            users = [u for u in units if u != it.unit and nm in uu[u]
                     and not any(q.unit == u for q in byname[nm] if q.kind in ('proto', 'extern'))]
            if users and nm not in have and nm not in hdr_names:
                have.add(nm)
                txt = ' '.join(' '.join(s[it.a-1:it.b]).split())
                gen_decls.append((it.a, open_at[it.a], txt, ('ext', tuple(users)), nm))
    gen_decls = [g for g in gen_decls if g[4] not in hdr_names or isinstance(g[3], tuple)]
    # static protos whose function isn't shared and lives in another unit: relocate
    for it in items:
        if it.kind != 'proto' or not it.static or it in header: continue
        nm = it.names[0]
        if nm in shared: continue
        fdef = [d for d in defined_in.get(nm, []) if d.kind == 'func']
        if fdef and fdef[0].unit != it.unit:
            for ln in range(it.a, it.b + 1): drop.add(ln)
            relocate[fdef[0].unit].append((open_at[it.a], raw[it.a-1:it.b]))
    def wrap_open(ctx):
        out = []
        for level in ctx:
            for dl in level:
                out += dtext(dl)
        return out
    def wrap_close(ctx):
        return ['#endif' for _ in ctx]
    # An #if block whose every line went (to the header, or to another unit)
    # goes too, rather than stay behind empty.
    stack = []
    for it in sorted([x for x in items if x.kind in ('if', 'else', 'endif')], key=lambda x: x.a):
        if it.kind == 'if': stack.append([it])
        elif it.kind == 'else': stack[-1].append(it)
        else:
            grp = stack.pop() + [it]
            home = unit_of[grp[0].a]
            dl = set(ln for g in grp for ln in range(g.a, g.b + 1))
            inner = [ln for ln in range(grp[0].a, it.b + 1) if ln not in dl]
            gone = [ln for ln in inner if ln in drop or unit_of[ln] != home]
            if gone and all(ln in gone or raw[ln-1].strip() == '' for ln in inner):
                drop.update(dl)
                drop.update(ln for ln in inner if unit_of[ln] == home)
    reloc_lines = set(); before = collections.defaultdict(list)
    for a, b, tgt in R['reloc']:
        tit = [it for it in items if it.a == tgt]
        if len(tit) != 1: raise SystemExit(f"split_units: RELOCATE: no one item starts at {tgt}")
        before[lead(tit[0])].extend(range(a, b + 1))
        reloc_lines.update(range(a, b + 1))
    def ordered(lines):
        out = []
        for ln in lines:
            if ln in reloc_lines: continue
            out.extend(before.get(ln, []))
            out.append(ln)
        return out
    def body_lines(lines_iter, wrap):
        out = []; cur_ctx = ()
        prev = None
        for ln in lines_iter:
            if ln in drop: continue
            if wrap:
                c = open_at[ln]
                if (prev is not None and ln != prev + 1 and out and out[-1].strip() != '' and raw[ln-1].strip() != '' and ln not in before
                        and any(unit_of[k] != unit_of[ln] for k in range(min(prev, ln) + 1, max(prev, ln)))):
                    out.append('')
                if prev is None or ln != prev + 1 or c != cur_ctx:
                    if c != cur_ctx:
                        out += wrap_close(cur_ctx)
                        out += wrap_open(c)
                        cur_ctx = c
                prev = ln
                # directive lines inside the chunk move the context with them
                if ln in directive:
                    out += repl.get(ln, raw[ln-1:ln])
                    # after the directive, the context is open_at[ln+1]
                    cur_ctx = open_at[ln + 1] if ln + 1 <= n else ()
                    continue
            elif raw[ln-1].strip() == '' and out and out[-1].strip() == '' and prev is not None and ln != prev + 1:
                prev = ln
                continue                 # a blank left on both sides of a chunk that went
            prev = ln
            out += repl.get(ln, raw[ln-1:ln])
        if wrap:
            out += wrap_close(cur_ctx)
        return out
    files = {}
    # source file
    src_lines = ordered([ln for ln in range(1, n + 1) if unit_of[ln] == SRCU])
    files[SRC] = body_lines(src_lines, False)
    srcdir = os.path.dirname(SRC)
    heads = {u[0]: u[1] for u in spec['UNITS']}
    hinc = '#include "%s"' % os.path.basename(HEADER)
    prelude_incs = [raw[ln-1] for ln in range(pa, pb + 1) if re.match(r'\s*#\s*include', raw[ln-1])]
    ext_for = collections.defaultdict(list)          # unit -> copied declarations
    for g in gen_decls:
        if isinstance(g[3], tuple) and append:
            for u in g[3][1]:
                ext_for[u].append(g)
    if append:
        gen_decls = [g for g in gen_decls if not isinstance(g[3], tuple)]
    for path in units[1:]:
        lines = ordered([ln for ln in range(1, n + 1) if unit_of[ln] == path])
        target = os.path.join(srcdir, path)
        if heads[path] is None:                      # an existing file: append
            out = open(target, encoding='utf-8').read().split('\n')
            while out and out[-1].strip() == '': out.pop()
            out = add_includes(out, spec.get('INCLUDES', {}).get(path, [hinc]))
            out.append('')
        else:
            out = heads[path].rstrip('\n').split('\n') + ['']
            if append:
                incs = spec.get('INCLUDES', {}).get(path, prelude_incs)
                out += incs + ([hinc] if hinc not in incs else [])
            else:
                out += [hinc]
            out.append('')
        if relocate.get(path):
            for ctx, pl in relocate[path]:
                out += wrap_open(ctx) + pl + wrap_close(ctx)
            out.append('')
        if ext_for.get(path):
            for a, c, text, u, nm in sorted(ext_for[path], key=lambda g: g[0]):
                out += wrap_open(c) + [text] + wrap_close(c)
            out.append('')
        b = body_lines(lines, True)
        while b and b[0].strip() == '': b.pop(0)
        out += b
        files[target] = out
    if append:
        files[HEADER] = append_header(spec, R, header, hdr_unit, hdr_extra, gen_decls, repl,
                                      wrap_open, wrap_close, units)
        if 'POST' in spec: spec['POST'](files)
        if write:
            for p, lines in files.items():
                with open(p, 'w', encoding='utf-8') as f:
                    f.write('\n'.join(lines) + '\n')
        return files, report
    # header
    guard = re.sub(r'\W', '_', os.path.basename(HEADER)).upper()
    h = spec['HEADER_HEAD'].rstrip('\n').split('\n') + ['', '#ifndef %s' % guard, '#define %s' % guard, '']
    h += raw[pa-1:pb]
    hs = sorted(header, key=lambda it: it.a)
    hlines = []
    for it in hs:
        if pa <= it.a <= pb: continue
        hlines.append((it.a, open_at[it.a], raw[hlead(it)-1:it.a-1] + [repl.get(ln, [raw[ln-1]])[0] if ln in repl else raw[ln-1] for ln in range(it.a, it.b + 1)],
                       hlead(it), it.b))
    for a, (it, body, la) in hdr_extra.items():
        hlines.append((a, open_at[a], raw[la-1:it.a-1] + body, la, it.b))
    hlines.sort(key=lambda x: x[0])
    out = spaced_entries(h, hlines, wrap_open, wrap_close)
    cur = ()
    out += ['', '/* Shared between the units since the split. */']
    for a, c, text, _u, _nm in sorted(gen_decls, key=lambda x: x[0]):
        if c != cur:
            out += wrap_close(cur) + wrap_open(c); cur = c
        out.append(text)
    out += wrap_close(cur)
    h += out + ['', '#endif /* %s */' % guard]
    files[HEADER] = h
    if 'POST' in spec: spec['POST'](files)
    if write:
        for p, lines in files.items():
            with open(p, 'w', encoding='utf-8') as f:
                f.write('\n'.join(lines) + '\n')
    return files, report


def add_includes(lines, incs):
    """Add the #include lines not there already after the file's include block."""
    have = set()
    for l in lines:
        m = re.match(r'\s*#\s*include\s*[<"]([^>"]+)[>"]', l)
        if m: have.add(m.group(1))
    want = []
    for inc in incs:
        m = re.match(r'\s*#\s*include\s*[<"]([^>"]+)[>"]', inc)
        if m and m.group(1) not in have:
            want.append(inc); have.add(m.group(1))
    if not want:
        return lines
    s = strip('\n'.join(lines)).split('\n')
    depth = 0; at = None
    for i, l in enumerate(s):
        st = l.strip()
        if not st: continue
        if st.startswith('#'):
            d = st[1:].strip()
            if re.match(r'if(n?def)?\b', d): depth += 1
            elif d.startswith('endif'): depth -= 1
            if depth == 0 and (d.startswith('include') or d.startswith('endif')) and (at is not None or d.startswith('include')):
                at = i + 1
            continue
        break
    if at is None: raise SystemExit("split_units: no include block")
    return lines[:at] + want + lines[at:]


def spaced_entries(before, entries, wrap_open, wrap_close):
    """The header's items, each (line, context, lines, first line, last line)
    in the source, in its order: a blank line between two items only where
    the source had something between them, as it had."""
    out = []; cur = (); prev_last = None
    for a, c, body, first, last in sorted(entries, key=lambda x: x[0]):
        adjacent = prev_last is not None and first == prev_last + 1
        if c != cur:
            out += wrap_close(cur)
        above = out[-1] if out else (before[-1] if before else '')
        if body and body[0].strip() and not adjacent and above.strip():
            out.append('')
        if c != cur:
            out += wrap_open(c); cur = c
        out += body
        prev_last = last
    return out + wrap_close(cur)


BLOCK_RE = re.compile(r'^/\* [\w./]+\.c\b[^*]*\*/\s*$')

def append_header(spec, R, header, hdr_unit, hdr_extra, gen_decls, repl, wrap_open, wrap_close, units):
    """Add the shared items and declarations to an existing header, a block
    a unit (BLOCK_FMT, '/* {unit} */'), into that unit's block if it has one."""
    raw, open_at, lead = R['raw'], R['open_at'], R['lead']
    pa, pb = R['prelude']
    HEADER = spec['HEADER']
    fmt = spec.get('BLOCK_FMT', '/* {unit} */')
    groups = spec.get('DECL_GROUPS', [])
    per = collections.defaultdict(list)          # unit -> [(a, ctx, lines)]
    for it in header:
        if pa <= it.a <= pb: continue
        u = hdr_unit.get(id(it), it.unit)
        per[u].append((it.a, open_at[it.a], raw[R['hlead'](it)-1:it.a-1] +
                       [repl[ln][0] if ln in repl else raw[ln-1] for ln in range(it.a, it.b + 1)],
                       R['hlead'](it), it.b))
    for a, (it, body, la) in hdr_extra.items():
        per[it.unit].append((a, open_at[a], raw[la-1:it.a-1] + body, la, it.b))
    decls = collections.defaultdict(list)
    for a, c, text, u, nm in gen_decls:
        decls[u].append((a, c, text, nm))
    def ctx_lines(entries, spaced):
        if spaced:
            return spaced_entries([], entries, wrap_open, wrap_close)
        out = []; cur = ()
        for a, c, body in sorted(entries, key=lambda x: x[0]):
            if c != cur:
                out += wrap_close(cur) + wrap_open(c); cur = c
            out += body
        return out + wrap_close(cur)
    hl = open(HEADER, encoding='utf-8').read().split('\n')
    while hl and hl[-1].strip() == '': hl.pop()
    for u in units:
        if not per.get(u) and not decls.get(u): continue
        body = ctx_lines(per.get(u, []), True)
        plain = [d for d in decls.get(u, []) if not any(re.match(g, d[3]) for g, _ in groups)]
        if plain:
            if body: body.append('')
            body += ctx_lines([(a, c, [t]) for a, c, t, nm in plain], False)
        for g, comment in groups:
            mine = [d for d in decls.get(u, []) if re.match(g, d[3])]
            if mine:
                if body: body.append('')
                body += ['/* %s */' % comment] + ctx_lines([(a, c, [t]) for a, c, t, nm in mine], False)
        heading = fmt.format(unit=u)
        endif = max(i for i, l in enumerate(hl) if l.startswith('#endif'))
        if heading in hl:
            k = hl.index(heading) + 1
            while k < endif and not BLOCK_RE.match(hl[k]): k += 1
            while hl[k-1].strip() == '': k -= 1
            hl[k:k] = [''] + body
        else:
            k = endif
            while hl[k-1].strip() == '': k -= 1
            hl[k:k] = ['', heading, ''] + body
    return hl


def main(argv):
    parser = argparse.ArgumentParser(prog="split_units.py",
                                     description="Split one C file into units, as a pure move.")
    parser.add_argument("spec")
    parser.add_argument("--dry", action="store_true", help="write nothing")
    parser.add_argument("--root", default=".", help="the tree's root (default: here)")
    args = parser.parse_args(argv[1:])
    spec = {}
    with open(args.spec, encoding="utf-8") as f:
        code = f.read()
    os.chdir(args.root)
    exec(compile(code, args.spec, "exec"), spec)
    R = run(spec)
    files, report = emit(spec, R, write=not args.dry)
    for u, names in report.items():
        print(f"{u}: shares {len(names)}: {' '.join(names)}")
    print("header items:", len(R['header']))
    for p, lines in files.items():
        print(p, len(lines))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
