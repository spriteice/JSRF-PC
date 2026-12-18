"""Build whole port overrides against a test's game calls and guest RAM."""
import os
import pathlib
import re
import shlex
import shutil
import subprocess

root = pathlib.Path(__file__).resolve().parents[1]
overrides = root / "port/overrides"
includes = [overrides, root / "port", root / "src", root / "src/kernel",
            root / "src/input", root / "src/nv2a_gl", root / "src/platform"]


def unresolved(objects):
    """Resolve the overrides, fixture and inline guest memory accessors together."""
    candidates = ("llvm-nm", "x86_64-w64-mingw32-nm", "nm") if os.name == "nt" else ("nm", "llvm-nm")
    nm = next(filter(None, map(shutil.which, candidates)), None)
    if not nm:
        raise SystemExit("override tests require GNU nm or llvm-nm on PATH")
    # GNU and LLVM nm both support POSIX output. Pass just the object names
    # so file headings never contain spaces or a Windows drive prefix.
    output = subprocess.check_output([nm, "-g", "-P", *(o.name for o in objects)],
                                     cwd=objects[0].parent, text=True)
    needed, defined = set(), set()
    for line in output.splitlines():
        fields = line.split()
        if len(fields) >= 2 and not fields[0].endswith(":"):
            (needed if fields[1] == "U" else defined).add(fields[0])
    if "unexpected_call" not in defined or not needed:
        raise SystemExit(f"cannot read the override and fixture symbols with {nm} -g -P")
    return needed - defined


# The overrides declare translated functions locally. Runtime declarations
# also live in the headers. Keep the whole prototype, including callbacks,
# array bounds and return type. Anything unrecognised stays a link error.
# Only explicit externs may be indented (e.g. a block-scope declaration
# in runtime.c). This excludes return statements inside inline helpers.
prototype = re.compile(r"^(?:[ \t]*(extern)\s+)?((?:\w+[ \t]+)+\**(\w+)\s*\([^;{}]*\))\s*;", re.M)


def uncommented(source):
    return re.sub(r"/\*.*?\*/|//[^\n]*", " ", source.read_text(encoding="utf-8"), flags=re.S)


def project_headers(sources, directory):
    headers = {}
    for source in sources:
        for name in re.findall(r'^[ \t]*#\s*include\s*"([^"]+)"', uncommented(source), re.M):
            for folder in [source.parent, *includes, directory]:
                if (folder / name).is_file():
                    headers[name] = folder / name
                    break
    return headers


def write_stubs(path, units, missing):
    declarations = {}
    headers = project_headers(units, path.parent)
    # Leave conditional includes (e.g. Windows headers) to overrides.h.
    shared = project_headers([overrides / "overrides.h"], path.parent)
    for source in [*units, *headers.values(), *shared.values()]:
        for external, signature, name in prototype.findall(uncommented(source)):
            if source.suffix == ".c" and not external:
                continue
            if name in missing:
                declarations[name] = signature

    with path.open("w", encoding="utf-8") as out:
        for name in headers:
            out.write(f'#include "{name}"\n')
        out.write('_Noreturn void unexpected_call(const char *name);\n')
        for signature in declarations.values():
            out.write(f'{signature} {{ unexpected_call(__func__); }}\n')


def build(exe, test, *names, support=()):
    """Link support sources as-is. Only scan the override units for game stubs."""
    directory = pathlib.Path(exe).parent
    gen = directory / "recomp/gen"
    gen.mkdir(parents=True)
    shutil.copyfile(root / "templates/runtime/recomp_types.h", gen / "recomp_types.h")
    cc = shlex.split(os.environ.get("CC", "gcc"))
    flags = ["-O2", "-std=gnu11", "-DNDEBUG", "-Wall", "-Wextra", "-pthread",
             "-isystem", directory, *(f"-I{d}" for d in includes),
             *(f"-I{source.parent}" for source in support)]
    units = [overrides / name for name in (*names, "runtime.c")]
    production = [*units, *support, root / "src/platform/recomp_log.c", root / "src/platform/switches.c"]
    objects = []
    for source in [*production, root / "tests/override_guest.c", test]:
        obj = directory / (source.stem + ".o")
        warnings = [] if source in production else ["-Werror"]
        subprocess.run([*cc, *flags, *warnings, "-c", source, "-o", obj], cwd=root, check=True)
        objects.append(obj)
    stubs = directory / "stubs.c"
    write_stubs(stubs, units, unresolved(objects))
    subprocess.run([*cc, *flags, "-Werror", "-Wno-unused-parameter", stubs, *objects,
                    "-lm", "-o", exe], cwd=root, check=True)
