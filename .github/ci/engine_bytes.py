"""Require identical relative paths and complete bytes, including archive headers."""
import hashlib
from pathlib import Path
import sys


def manifest(root):
    files = {}
    for path in sorted(root.rglob("*")):
        if path.suffix in (".o", ".obj", ".a") and path.is_file():
            files[path.relative_to(root).as_posix()] = hashlib.sha256(path.read_bytes()).hexdigest()
    archives = sum(name.endswith(".a") for name in files)
    if not archives or len(files) == archives:
        raise ValueError(f"Expected both engine objects and static libraries in {root}")
    digest = hashlib.sha256()
    for name, sha in files.items():
        digest.update(f"{sha}  {name}\n".encode())
    print(f"\n- {root.name}: {len(files) - archives} objects, {archives} libraries, manifest `{digest.hexdigest()}`")
    return files


def identical(old, new):
    before, after = manifest(old), manifest(new)
    for name in sorted(before.keys() | after.keys()):
        if before.get(name) != after.get(name):
            print(f"{name}: {before.get(name, 'missing')} -> {after.get(name, 'missing')}")
    if before != after:
        return False
    print("All relative paths and SHA-256 digests match.")
    return True


if __name__ == "__main__":
    old, new = map(Path, sys.argv[1:])
    sys.exit(0 if identical(old, new) else 1)
