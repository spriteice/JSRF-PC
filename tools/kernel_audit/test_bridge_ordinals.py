"""Compare the shared export records with nxdk and the production bridges."""

from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools import validate_ordinals
from tools.kernel_audit import coverage, gen_ordinal_remap
from tools.xbe_parser.kernel_exports import EXPORTS
from tools.xbe_parser.xbe_parser import KERNEL_EXPORTS


def test_abi_matches_nxdk():
    # Read the independent CC0 import library definition, never a dump of our table.
    reference = Path(__file__).with_name("xboxkrnl.exe.def")
    expected = {}
    for line in reference.read_text(encoding="utf-8").splitlines():
        if "NONAME" not in line:
            continue
        symbol, marker, number, noname, *kind = line.split()
        assert marker == "@" and noname == "NONAME" and kind in ([], ["DATA"])
        ordinal = int(number)
        assert ordinal not in expected
        if kind:
            abi = (symbol, None, 0)
        elif "@" in symbol:
            name, size = symbol.rsplit("@", 1)
            cc = "FASTCALL" if name.startswith("@") else "STDCALL"
            abi = (name.lstrip("@"), cc, int(size))
        else:
            abi = (symbol, "CDECL", 0)
        expected[ordinal] = abi
    assert set(expected) == set(range(1, 379)) - set(range(367, 374))
    assert {o: (e.name, e.convention, e.arg_bytes) for o, e in EXPORTS.items()} == expected
    assert KERNEL_EXPORTS == {o: abi[0] for o, abi in expected.items()}
    assert gen_ordinal_remap.canonical_name_to_ordinal() == {n: o for o, n in KERNEL_EXPORTS.items()}


def test_bridges_and_arguments():
    source = "\n".join(p.read_text(encoding="utf-8") for p in (ROOT / "src/kernel").glob("*.c"))
    bridges = re.findall(r"^(?:static )?void bridge_([A-Z]\w*)\(void\)\s*\{", source, re.M)
    assert sorted(bridges) == sorted(e.name for e in EXPORTS.values() if e.bridged)
    for ordinal, e in EXPORTS.items():
        assert e.arg_bytes % 4 == 0
        if e.bridged:
            assert not e.is_data
        if not e.bridged or e.convention != "FASTCALL":
            continue
        body = re.search(r"^(?:static )?void bridge_%s\(void\)\s*\{(.*?)\n\}" % e.name,
                         source, re.S | re.M)
        assert body, e.name
        # KfRaiseIrql once read an unrelated stack word instead of ECX.
        if e.arg_bytes <= 8:
            assert "STACK_ARG" not in body[1], (ordinal, e.name)


def test_wait_policy():
    expected = {
        "K_BLOCK": {99, 158, 159, 190, 202, 219, 233, 234, 235, 236, 258, 277},
        "K_LOG_WAIT": {99, 158, 159, 160, 161, 233, 234, 235, 277},
        "K_LOG_SIGNAL": {119, 145, 149, 150, 205, 222, 225},
        "K_LEAF": {160, 161, 277, 294},
        "K_STALL_ONLY": {224, 231, 255},
        "K_SPIN": {277},
    }
    for flag, ordinals in expected.items():
        assert {o for o, e in EXPORTS.items() if flag in e.flags} == ordinals
    for e in EXPORTS.values():
        assert e.flags <= expected.keys()
        assert not e.flags or e.bridged
        if e.timeout_arg != -1:
            assert "K_LOG_WAIT" in e.flags and 0 <= e.timeout_arg < e.arg_bytes // 4
    assert {o: e.timeout_arg for o, e in EXPORTS.items() if e.timeout_arg != -1} == {
        99: 2, 158: 6, 159: 4, 233: 2, 234: 2, 235: 5,
    }


# Which export each KDATA slot is the storage for. The slot names are ours, so
# the mapping cannot be derived from the export table and has to be stated.
KDATA_OWNER = {
    "KDATA_EVENT_OBJ_TYPE": "ExEventObjectType",
    "KDATA_MUTANT_OBJ_TYPE": "ExMutantObjectType",
    "KDATA_SEMAPHORE_OBJ_TYPE": "ExSemaphoreObjectType",
    "KDATA_TIMER_OBJ_TYPE": "ExTimerObjectType",
    "KDATA_DISK_MODEL_STR": "HalDiskModelNumber",
    "KDATA_DISK_SERIAL_STR": "HalDiskSerialNumber",
    "KDATA_DISK_CACHE_PARTS": "HalDiskCachePartitionCount",
    "KDATA_IO_COMPLETION_TYPE": "IoCompletionObjectType",
    "KDATA_IO_DEVICE_TYPE": "IoDeviceObjectType",
    "KDATA_FILE_OBJ_TYPE": "IoFileObjectType",
    "KDATA_TICK_COUNT": "KeTickCount",
    "KDATA_TIME_INCREMENT": "KeTimeIncrement",
    "KDATA_LAUNCH_DATA_PAGE": "LaunchDataPage",
    "KDATA_THREAD_OBJ_TYPE": "PsThreadObjectType",
    "KDATA_HARDWARE_INFO": "XboxHardwareInfo",
    "KDATA_HD_KEY": "XboxHDKey",
    "KDATA_KRNL_VERSION": "XboxKrnlVersion",
    "KDATA_SIGNATURE_KEY": "XboxSignatureKey",
    "KDATA_XE_IMAGE_FILENAME": "XeImageFileName",
    "KDATA_LAN_KEY": "XboxLANKey",
    "KDATA_ALT_SIGNATURE_KEYS": "XboxAlternateSignatureKeys",
    "KDATA_XE_PUBLIC_KEY": "XePublicKeyData",
    "KDATA_BOOT_SMC_VIDEO": "HalBootSMCVideoMode",
    "KDATA_IDEX_CHANNEL": "IdexChannelObject",
}


def test_data_storage():
    slots = [(e.storage, e.name) for e in EXPORTS.values() if e.storage is not None]
    assert sorted(slots) == sorted(KDATA_OWNER.items())
    assert {o for o, e in EXPORTS.items() if e.is_data and e.storage is None} == {
        88, 89, 102, 120, 154, 162, 240, 245, 249, 321,
    }


def test_coverage_and_docs():
    imports = [{"ordinal": o, "name": name} for o, name in KERNEL_EXPORTS.items()]
    covered, wrap, data, todo, sizes = coverage.classify(imports)
    assert sizes == {o for o, e in EXPORTS.items() if not e.is_data}
    assert len(covered) == 175 + 24
    assert len(wrap) + len(todo) == 162
    assert len(data) == 10
    assert validate_ordinals.doc_rows()
    assert validate_ordinals.main() == 0


if __name__ == "__main__":
    # Discovered rather than listed: this file has been appended to before, and
    # a test defined after a hand-written call list is silently never run.
    _tests = [v for k, v in sorted(globals().items())
              if k.startswith("test_") and callable(v)]
    for _t in _tests:
        _t()
    print("all passed (%d checks)" % len(_tests))
