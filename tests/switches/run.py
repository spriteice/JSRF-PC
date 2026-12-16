"""The switch registry (src/platform/switches.h, CODEBASE.md R10): its table,
switch_list.h, and every read of it in the engine, by text; then the
registry itself, compiled with test_main.c and run with a few switches set
(test_main.c says what each case checks).

By text, in src/ and port/, and in the stubs tools/recomp/translator.py
writes:

  - each SWITCH line is well formed: a name, FLAG, NUM or TEXT, a default
    only for a NUM (one atoi() and atof() read), and what it does; the names
    in the C locale's order, as sort(1) gives them, each once
  - Developer rows match docs/playing.md by page, value, label and order
  - each read is one its switch's kind has: sw_text a TEXT's, sw_int and
    sw_num a NUM's, sw_given any kind's; a read through a helper that takes
    the switch (a RecompSwitch parameter) is the read the helper makes
  - each switch in the table is named somewhere (SW_<name>), so none is left
    over from code gone; Win32's own SW_ macros (ShowWindow's) aren't ours
  - only switches.c may call getenv or change the process environment,
    apart from src/nv2a_gl/test_*.c, the renderer's own test programs

Requires GCC on PATH, including MinGW on Windows. CC, when set, is the
compiler instead of gcc.
Runs alone: threads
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
failures = []

LINE = re.compile(r'^SWITCH\((?P<name>[A-Z][A-Z0-9_]*),\s+(?P<kind>FLAG|NUM|TEXT),\s+'
                  r'(?P<default>NULL|"[^"\\]*"),\s+"(?P<about>(?:[^"\\]|\\.)+)"'
                  r'(?:, DEV(?P<platform>_LINUX|_DESKTOP)?\((?P<page>LOGGING|ENGINE|PERFORMANCE|EXPERIMENTAL), '
                  r'"(?P<value>[^"]+)", (?P<order>\d+), (?P<label>NULL|"[^"]+")\))?\)$')
pages = {"LOGGING": "Logging", "ENGINE": "Engine switches",
         "PERFORMANCE": "Performance", "EXPERIMENTAL": "Experimental"}
rows = {page: [] for page in pages}
table = {}
names = []
for number, line in enumerate((root / "src/platform/switch_list.h").read_text(encoding="utf-8")
                              .splitlines(), 1):
    if not line.startswith("SWITCH("):
        continue
    m = LINE.match(line)
    if not m:
        failures.append(f"switch_list.h:{number}: invalid SWITCH declaration or Developer row")
        continue
    name, kind, default = m["name"], m["kind"], m["default"]
    if m["page"]:
        page, value, order = m["page"], m["value"], int(m["order"])
        if page in ("LOGGING", "ENGINE"):
            if order or m["label"] != "NULL":
                failures.append(f"{name}: named rows use order 0 and NULL")
            row = name if value == "1" else f"{name}={value}"
        else:
            if not order or m["label"] == "NULL":
                failures.append(f"{name}: expected display order and label")
            linux = "Linux, " if m["platform"] == "_LINUX" else ""
            row = f'**{m["label"][1:-1]}** ({linux}`{name}={value}`)'
        rows[page].append((order, name.replace("_", " "), row))
    if default != "NULL" and kind != "NUM":
        failures.append(f"{name}: a {kind} with a default, {default}")
    if default != "NULL" and not re.fullmatch(r'"-?[0-9]+(\.[0-9]+)?"', default):
        failures.append(f"{name}: its default, {default}, isn't a number")
    if name in table:
        failures.append(f"{name}: in the table twice")
    table[name] = kind
    names.append(name)
if names != sorted(names, key=lambda n: n.encode()):
    first = next(a for a, b in zip(names, sorted(names, key=lambda n: n.encode())) if a != b)
    failures.append(f"switch_list.h: not in the names' order, from {first}")
# The two set differences below check actual coverage as switches retire.
if not table:
    failures.append("switch_list.h: no switch declarations found")


# Each Developer subsection gives the exact rows, including the switches
# behind plain labels. Compare in both directions to catch retired rows.
guide = (root / "docs/playing.md").read_text(encoding="utf-8").split("- **Developer:**", 1)[1]
for page, title in pages.items():
    section = guide.split(f"  - **{title}:**", 1)[1].split("\n  - **", 1)[0]
    if page in ("LOGGING", "ENGINE"):
        documented = re.findall(r"`((?:JSRF|RECOMP)_[^`]+)`", section)
    else:
        documented = re.findall(r"\*\*[^*]+\*\* \((?:Linux, )?`[^`]+`\)", section)
    expected = [row for _, _, row in sorted(rows[page])]
    if documented != expected:
        failures.append(f"docs/playing.md: {title} lists {documented}, expected {expected}")


def code(path):
    """A file's text without its comments and string literals, which may
    name a function or a switch without calling or reading it."""
    text = path.read_text(encoding="utf-8", errors="replace")
    return re.sub(r'/\*.*?\*/|//[^\n]*|"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'',
                  lambda m: re.sub(r"[^\n]", " ", m.group(0)), text, flags=re.S)


sources = sorted(p for top in ("src", "port") for p in (root / top).rglob("*")
                 if p.suffix in (".c", ".cpp", ".h") and p.is_file())
registry = {root / "src/platform/switches.c", root / "src/platform/switches.h",
            root / "src/platform/switch_list.h"}
FITS = {"sw_given": {"FLAG", "NUM", "TEXT"}, "sw_int": {"NUM"}, "sw_num": {"NUM"}, "sw_text": {"TEXT"}}
READ = re.compile(r"\b(sw_given|sw_int|sw_num|sw_text)\(\s*SW_([A-Z0-9_]+)\s*\)")
# A helper that takes a switch and reads it: static int switch_on(RecompSwitch s) { ... sw_text(s) ...
HELPER = re.compile(r"\b(\w+)\s*\(\s*RecompSwitch\s+(\w+)[^)]*\)\s*\{")
WIN32 = {"SW_SHOWNA", "SW_SHOWMINNOACTIVE", "SW_HIDE", "SW_SHOW", "SW_SHOWNORMAL", "SW_MINIMIZE",
         "SW_RESTORE", "SW_SHOWNOACTIVATE", "SW_SHOWMINIMIZED", "SW_SHOWMAXIMIZED", "SW_MAXIMIZE"}
named = set()
reads = 0
texts = {p: code(p) for p in sources if p not in registry}
stubs = (root / "tools/recomp/translator.py").read_text(encoding="utf-8")
texts[root / "tools/recomp/translator.py"] = "\n".join(re.findall(r'"([^"\n]*sw_\w+\(SW_[^"\n]*)"', stubs))
for path, text in texts.items():
    rel = path.relative_to(root).as_posix()
    helpers = {}
    for m in HELPER.finditer(text):
        body = text[m.end():text.find("\n}", m.end())]
        read = re.search(r"\b(sw_given|sw_int|sw_num|sw_text)\(\s*" + m[2] + r"\s*\)", body)
        if read:
            helpers[m[1]] = read[1]
    for m in READ.finditer(text):
        reads += 1
        line = text.count("\n", 0, m.start()) + 1
        kind = table.get(m[2])
        if kind is None:
            failures.append(f"{rel}:{line}: {m[1]}(SW_{m[2]}): not in the table")
        elif kind not in FITS[m[1]]:
            failures.append(f"{rel}:{line}: {m[1]}(SW_{m[2]}): a {kind}, which {m[1]} doesn't read")
    for helper, accessor in helpers.items():
        for m in re.finditer(r"\b" + helper + r"\(\s*SW_([A-Z0-9_]+)", text):
            reads += 1
            kind = table.get(m[1])
            line = text.count("\n", 0, m.start()) + 1
            if kind is not None and kind not in FITS[accessor]:
                failures.append(f"{rel}:{line}: {helper}(SW_{m[1]}) reads it with {accessor}: a {kind}")
    named |= {n for n in re.findall(r"\bSW_([A-Z][A-Z0-9_]*)", text) if "SW_" + n not in WIN32}
    if rel.startswith("src/nv2a_gl/test_"):
        continue
    for m in re.finditer(r"\b(getenv|setenv|unsetenv|putenv|_putenv_s)\s*\(", text):
        line = text.count("\n", 0, m.start()) + 1
        failures.append(f"{rel}:{line}: {m[1]}(), not the registry (src/platform/switches.h)")
for name in sorted(set(table) - named):
    failures.append(f"{name}: in the table, and named nowhere")
for name in sorted(named - set(table) - {"COUNT", "KIND_FLAG", "KIND_NUM", "KIND_TEXT"}):
    failures.append(f"SW_{name}: named, and not in the table")
if reads < len(table):
    failures.append(f"only {reads} reads found, for {len(table)} switches: the scan is broken")
print(f"switches: {len(table)} in the table, {reads} reads in the engine")

with tempfile.TemporaryDirectory(prefix="switches-") as directory:
    exe = str(pathlib.Path(directory) / "switches.exe")
    subprocess.run(cc + ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread", "-Isrc",
                         "tests/switches/test_main.c", "src/platform/switches.c",
                         "src/platform/recomp_log.c", "-lm", "-o", exe],
                   cwd=root, check=True)
    env = {k: v for k, v in os.environ.items()
           if k not in ("RECOMP_ACK_SLEEP_US", "RECOMP_APU_XTLK_GAIN", "JSRF_TASK_DUMP")}
    env.update(RECOMP_VBLANK_HZ="75", JSRF_CAM_LOG="0", JSRF_SETTINGS_FILE="/a/settings.cfg")
    try:
        run = subprocess.run([exe], env=env, capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        sys.exit("switches: no end in 60 s")
    print(run.stdout + run.stderr, end="")
    if run.returncode != 0 or "switches: all cases pass" not in run.stdout:
        failures.append(f"test_main.c: exit {run.returncode}")
    if f"switches: {len(table)} in the table" not in run.stdout:
        failures.append(f"SW_COUNT isn't switch_list.h's {len(table)} lines")
    refused = [line for line in run.stderr.splitlines() if "after the start: not changed" in line]
    if len(refused) != 1 or "JSRF_CAM_LOG=" not in refused[0] or not refused[0].startswith("[CHECK]"):
        failures.append(f"the puts after the seal: {len(refused)} lines, not one [CHECK] line for the first")

for failure in failures[:40]:
    print(f"switches: FAIL: {failure}")
if failures:
    sys.exit(f"switches: {len(failures)} failed")
print("switches: ok")
