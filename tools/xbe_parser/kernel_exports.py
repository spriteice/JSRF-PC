"""Read the same export records the C preprocessor expands in the kernel."""

from dataclasses import dataclass
from pathlib import Path
import re
from typing import FrozenSet, Optional


@dataclass(frozen=True)
class Export:
    name: str
    convention: Optional[str] = None  # None for data, including unmapped data
    arg_bytes: int = 0
    bridged: bool = False
    flags: FrozenSet[str] = frozenset()
    timeout_arg: int = -1
    storage: Optional[str] = None

    @property
    def is_data(self):
        return self.convention is None


def read_exports(path):
    exports = {}
    names = set()
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("//"):
            continue
        match = re.fullmatch(r"KERNEL_(FUNCTION|DATA)\((.+)\)", line)
        if not match:
            raise ValueError(f"{path}:{number}: invalid kernel export")
        fields = [part.strip() for part in match[2].split(",")]
        ordinal, name = int(fields[0]), fields[1]
        if ordinal in exports or name in names:
            raise ValueError(f"{path}:{number}: duplicate ordinal or name in {line}")
        names.add(name)
        if match[1] == "DATA":
            slot, = fields[2:]
            exports[ordinal] = Export(name, storage=None if slot == "-1" else slot)
        else:
            cc, size, route, flags, timeout = fields[2:]
            if cc not in ("STDCALL", "FASTCALL", "CDECL") or route not in ("BRIDGE", "STUB"):
                raise ValueError(f"{path}:{number}: invalid convention or route in {line}")
            policy = frozenset(f.strip() for f in flags.split("|")) if flags != "0" else frozenset()
            exports[ordinal] = Export(name, cc, int(size), route == "BRIDGE", policy, int(timeout))
    return exports


EXPORTS = read_exports(Path(__file__).with_suffix(".inc"))
KERNEL_EXPORTS = {ordinal: entry.name for ordinal, entry in EXPORTS.items()}
