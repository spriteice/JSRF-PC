"""Tests for CI's own scripts, run with the tool tests in CI's GCC job
(.github/ci/linux.sh): fetch.py's tries, launcher/windows/fetch.sh's tries
at each of a file's sources, how tests/run_all.py names a
sanitizer's leak, checks that each known bug names its release and counts
what each tsan.supp entry hides, which tests it runs side by side and which
alone, which options linux.sh takes, how count_warnings.py counts a build's
warnings, how coverage.py adds up the tests' line counts and names the
programs that wrote none, that the tests that end with _exit() write
theirs, how tests/coverage_cc.py keeps each compile's apart, how
launcher/images.sh names each image, when llvm_mingw.py uses its copy
again, and what push_gate.py refuses before a commit or a push."""

import hashlib
import http.server
import importlib.util
import json
import os
import pathlib
import re
import shlex
import shutil
import socket
import subprocess
import sys
import threading
import urllib.error

import pytest

here = pathlib.Path(__file__).resolve().parent
root = here.parents[1]
sys.path.insert(0, str(here))
import fetch  # noqa: E402
import llvm_mingw  # noqa: E402
import count_warnings  # noqa: E402
import engine_bytes  # noqa: E402
import coverage  # noqa: E402
import push_gate  # noqa: E402
import thread_start_stability  # noqa: E402

spec = importlib.util.spec_from_file_location("run_all", root / "tests" / "run_all.py")
run_all = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run_all)

BODY = b"the file CI wants\n" * 1000
SHA256 = hashlib.sha256(BODY).hexdigest()


@pytest.fixture
def server():
    """A server on 127.0.0.1 that answers each GET with the next of its
    answers (a status, or 200 with BODY), and counts the GETs."""
    state = {"answers": [], "gets": 0}

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            state["gets"] += 1
            code = state["answers"].pop(0) if state["answers"] else 200
            self.send_response(code)
            self.send_header("Content-Length", str(len(BODY) if code == 200 else 0))
            self.end_headers()
            if code == 200:
                self.wfile.write(BODY)

        def log_message(self, *args):
            pass

    httpd = http.server.HTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=httpd.serve_forever, daemon=True)
    thread.start()
    state["url"] = "http://127.0.0.1:%d/file" % httpd.server_address[1]
    yield state
    httpd.shutdown()
    httpd.server_close()


def test_fetch_tries_again_after_a_server_error(server, tmp_path):
    server["answers"] = [504, 503]
    path = tmp_path / "file"
    fetch.fetch(server["url"], str(path), SHA256, pause=0)
    assert path.read_bytes() == BODY
    assert server["gets"] == 3
    assert not (tmp_path / "file.part").exists()


def test_fetch_gives_up_after_its_tries(server, tmp_path):
    server["answers"] = [504] * 5
    with pytest.raises(urllib.error.HTTPError):
        fetch.fetch(server["url"], str(tmp_path / "file"), SHA256, pause=0)
    assert server["gets"] == 5
    assert list(tmp_path.iterdir()) == []


def test_fetch_doesnt_try_again_after_a_404(server, tmp_path):
    server["answers"] = [404]
    with pytest.raises(urllib.error.HTTPError):
        fetch.fetch(server["url"], str(tmp_path / "file"), SHA256, pause=0)
    assert server["gets"] == 1


def test_fetch_refuses_the_wrong_sha256(server, tmp_path):
    with pytest.raises(ValueError):
        fetch.fetch(server["url"], str(tmp_path / "file"), "0" * 64, pause=0)
    assert list(tmp_path.iterdir()) == []


def fetch_sh(tmp_path, path, *urls):
    """launcher/windows/fetch.sh fetching BODY to path from urls, with no
    proxy, and a sleep on PATH that writes down its pause instead of
    pausing. Returns the run and the pauses."""
    stub = tmp_path / "stub"
    stub.mkdir(exist_ok=True)
    pauses = stub / "pauses"
    (stub / "sleep").write_text('#!/bin/sh\necho "$1" >> "%s"\n' % pauses)
    (stub / "sleep").chmod(0o755)
    env = {k: v for k, v in os.environ.items() if k.lower() not in ("http_proxy", "https_proxy", "all_proxy")}
    env["PATH"] = "%s%s%s" % (stub, os.pathsep, env.get("PATH", ""))
    r = subprocess.run(["bash", str(root / "launcher/windows/fetch.sh"), str(path), SHA256, *urls],
                       capture_output=True, text=True, env=env)
    return r, pauses.read_text().split() if pauses.exists() else []


def down():
    """A URL on 127.0.0.1 where nothing listens: a server that is down."""
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return "http://127.0.0.1:%d/file" % s.getsockname()[1]


def test_fetch_sh_goes_to_the_next_source(server, tmp_path):
    # The first source down, as archive.ubuntu.com was for GitHub's runners on
    # 11 November 2026: the second gives the file on the first try.
    path = tmp_path / "file"
    r, pauses = fetch_sh(tmp_path, path, down(), server["url"])
    assert r.returncode == 0, r.stderr
    assert path.read_bytes() == BODY
    assert (server["gets"], pauses) == (1, [])
    assert not (tmp_path / "file.part").exists()
    assert r.stdout == "fetch.sh: file from %s\n" % server["url"]


def test_fetch_sh_tries_again_after_a_failure(server, tmp_path):
    server["answers"] = [503, 504]
    path = tmp_path / "file"
    r, pauses = fetch_sh(tmp_path, path, server["url"])
    assert r.returncode == 0, r.stderr
    assert path.read_bytes() == BODY
    assert (server["gets"], pauses) == (3, ["10", "20"])


def test_fetch_sh_tries_each_source_each_try(server, tmp_path):
    server["answers"] = [503] * 5
    path = tmp_path / "file"
    r, pauses = fetch_sh(tmp_path, path, down(), server["url"])
    assert r.returncode == 1
    assert "5 tries at each source failed" in r.stderr
    assert (server["gets"], pauses) == (5, ["10", "20", "30", "40"])
    assert not path.exists() and not (tmp_path / "file.part").exists()


def test_fetch_sh_passes_over_a_source_with_another_file(server, tmp_path):
    other = tmp_path / "other"
    other.write_bytes(b"another file")
    path = tmp_path / "file"
    r, pauses = fetch_sh(tmp_path, path, other.as_uri(), server["url"])
    assert r.returncode == 0, r.stderr
    assert path.read_bytes() == BODY
    assert "not the file with SHA-256" in r.stderr
    assert (server["gets"], pauses) == (1, [])


def test_fetch_sh_checks_a_kept_file(server, tmp_path):
    path = tmp_path / "file"
    path.write_bytes(BODY)
    assert fetch_sh(tmp_path, path, server["url"])[0].returncode == 0
    path.write_bytes(b"not it")
    assert fetch_sh(tmp_path, path, server["url"])[0].returncode != 0
    assert server["gets"] == 0


# A leak in apu_mix's lock case (known bug 30), as GCC 11's LeakSanitizer
# reports it in CI's image, and as GCC 13's does on Ubuntu 24.04.
LEAK = """==197==ERROR: LeakSanitizer: detected memory leaks

Direct leak of 48 byte(s) in 1 object(s) allocated from:
    #0 0x7fd35f2bd887 in __interceptor_malloc %s
    #1 0x5655202d524d in cv_lazy_init src/platform/win32_compat.c:129
    #2 0x5655202d6e0d in InitializeConditionVariable src/platform/win32_compat.c:139
    #3 0x5655202d2d66 in qemu_cond_init src/apu/qemu_shim.h:130
    #4 0x5655202d2d66 in main tests/apu_mix/test_main.c:186
    #5 0x7fd35e8edd8f  (/lib/x86_64-linux-gnu/libc.so.6+0x29d8f)

SUMMARY: AddressSanitizer: 48 byte(s) leaked in 1 allocation(s).
"""


@pytest.mark.parametrize("frame0", [
    "libsanitizer/asan/asan_malloc_linux.cpp:145",
    "../../../../src/libsanitizer/asan/asan_malloc_linux.cpp:69",
])
def test_a_leak_is_named_by_its_first_frame_in_the_repository(frame0):
    assert run_all.report_lines(LEAK % frame0) == [
        "SUMMARY: LeakSanitizer: leak from src/platform/win32_compat.c:129 in cv_lazy_init"]


def test_a_leak_with_no_frame_in_the_repository():
    report = LEAK.replace(" src/", " /usr/src/") % "libsanitizer/asan/asan_malloc_linux.cpp:145"
    report = report.replace(" tests/", " /usr/tests/")
    assert run_all.report_lines(report) == ["SUMMARY: LeakSanitizer: leak from outside the repository"]


# A build's output as GCC and clang print it, in the container where the
# repository is warnings.root: our files by absolute path (a header by a
# path through ..), and by relative path; Dear ImGui's, the generated code's
# and SDL's, which aren't counted; and a note and a linker's warning, which
# aren't warnings in a file.
def build_log(repo):
    return "\n".join([
        "[1/9] Building C object xboxrecomp/src/kernel/CMakeFiles/xbox_kernel.dir/kernel_hal.c.o",
        "In file included from %s/src/kernel/kernel_hal.c:3:" % repo,
        "%s/src/kernel/../kernel/kernel.h:480:1: warning: \"/*\" within comment [-Wcomment]" % repo,
        "%s/src/kernel/kernel.h:480:1: warning: \"/*\" within comment [-Wcomment]" % repo,
        "%s/src/kernel/kernel_hal.c:102:13: warning: unused function 'tick' [-Wunused-function]" % repo,
        "%s/src/kernel/kernel_hal.c:102:13: note: declared here" % repo,
        "port/main.c:7:5: warning: unused variable 'x' [-Wunused-variable]",
        "%s/third_party/imgui/imgui.cpp:10:2: warning: something [-Wextra]" % repo,
        "/work/gen/recomp/gen/ci_stubs.c:3:1: warning: generated [-Wpedantic]",
        "/work/sdl-src/src/video/SDL_video.c:5:1: warning: SDL's [-Wunused]",
        "/usr/bin/ld: warning: libfoo.so, needed by libbar.so, not found",
    ])


def test_warnings_counts_ours_once_a_place():
    assert count_warnings.warnings(build_log(count_warnings.root.as_posix())) == [
        "port/main.c:7:5: unused variable 'x' [-Wunused-variable]",
        "src/kernel/kernel.h:480:1: \"/*\" within comment [-Wcomment]",
        "src/kernel/kernel_hal.c:102:13: unused function 'tick' [-Wunused-function]",
    ]


@pytest.mark.parametrize("allowed, code, says", [
    (3, 0, "allows 3"),
    (2, 1, "1 more than allowed"),
    (4, 0, "gcc's line in .github/ci/warnings.txt can come down to 3"),
])
def test_warnings_ratchet(tmp_path, monkeypatch, capsys, allowed, code, says):
    counts = tmp_path / "warnings.txt"
    counts.write_text("# counts\n\ngcc %d\nclang 0\n" % allowed)
    monkeypatch.setattr(count_warnings, "COUNTS", counts)
    log = tmp_path / "build.log"
    log.write_text(build_log(count_warnings.root.as_posix()))
    assert count_warnings.main(["gcc", str(log)]) == code
    assert says in capsys.readouterr().out


def test_warnings_at_zero_fails_on_any(tmp_path, monkeypatch):
    counts = tmp_path / "warnings.txt"
    counts.write_text("gcc 0\n")
    monkeypatch.setattr(count_warnings, "COUNTS", counts)
    clean, dirty = tmp_path / "clean.log", tmp_path / "dirty.log"
    clean.write_text("[1/1] Linking C executable jsrf_recomp\n")
    dirty.write_text("port/main.c:7:5: warning: unused variable 'x' [-Wunused-variable]\n")
    assert count_warnings.main(["gcc", str(clean)]) == 0
    assert count_warnings.main(["gcc", str(dirty)]) == 1


def test_warnings_txt_has_every_job():
    assert set(count_warnings.counts()) == {"gcc", "gcc-debug", "clang", "windows"}


def test_each_known_line_names_its_release(tmp_path, monkeypatch):
    (tmp_path / "tests").mkdir()
    monkeypatch.setattr(run_all, "root", tmp_path)
    known = tmp_path / "tests" / "known-failures.txt"
    known.write_text("# a comment\n\napu_pacing | apu_pacing *: late | b3 | known bug 22\n")
    assert run_all.known("known-failures.txt") == {"apu_pacing": [("apu_pacing *: late", "known bug 22")]}
    for line in ("apu_pacing | apu_pacing *: late | known bug 22",
                 "apu_pacing | apu_pacing *: late | later | known bug 22"):
        known.write_text(line + "\n")
        with pytest.raises(SystemExit):
            run_all.known("known-failures.txt")


THREAD_PASS = ("early: guest addresses A/B next=C\nreverse: guest addresses A/B next=C\n"
               "thread_start_memory: all cases pass\n")


@pytest.mark.parametrize("code,output", [
    (2, ""), (77, "skipped"), (1, THREAD_PASS), (0, ""),
    (0, "thread_start_memory: all cases pass\n"), (0, THREAD_PASS),
])
def test_thread_start_stability_counts_only_consecutive_passes(code, output, monkeypatch, capsys):
    calls = 0

    def run(args, **kwargs):
        nonlocal calls
        assert args == [sys.executable, str(root / "tests/thread_start_memory/run.py")]
        assert kwargs["env"]["TEST_NO_SKIPS"] == "1"
        calls += 1
        if calls == 2:
            return subprocess.CompletedProcess(args, code, output)
        return subprocess.CompletedProcess(args, 0, THREAD_PASS)

    monkeypatch.setattr(subprocess, "run", run)
    if code or output != THREAD_PASS:
        with pytest.raises(SystemExit):
            thread_start_stability.check("revision")
        assert calls == 2
        assert "consecutive passes" not in capsys.readouterr().out
    else:
        thread_start_stability.check("revision")
        assert calls == 20
        assert "20/20 consecutive passes" in capsys.readouterr().out


def test_a_skipped_test_is_counted_apart(tmp_path, monkeypatch, capsys):
    tests = tmp_path / "tests"
    for name, code in (("passes", 0), ("skips", run_all.SKIPPED)):
        (tests / name).mkdir(parents=True)
        (tests / name / "run.py").write_text("import sys\nprint('%s: here')\nsys.exit(%d)\n" % (name, code))
    for name in ("known-failures.txt", "asan-known.txt", "tsan.supp"):
        (tests / name).write_text("")
    monkeypatch.setattr(run_all, "root", tmp_path)
    assert run_all.main([]) == 0
    out = capsys.readouterr().out
    assert "skip  skips" in out
    assert "run_all: 1 passed, 1 skipped, 0 known failures, 0 failed" in out


def test_no_skips_holds_each_test_to_its_runs_on_line(tmp_path, monkeypatch, capsys):
    # With --no-skips, a test fails if it skips where its run.py says it
    # runs (Linux and Windows, without a "Runs on:" line), or runs where it
    # says it doesn't; and the tests are given TEST_NO_SKIPS.
    tests = tmp_path / "tests"
    for name, line, code in (("passes", "", 0), ("elsewhere", "Runs on: Windows\n", run_all.SKIPPED),
                             ("stale", "Runs on: Windows\n", 0), ("stops", "", run_all.SKIPPED)):
        (tests / name).mkdir(parents=True)
        (tests / name / "run.py").write_text(
            '"""A test.\n%s"""\nimport os, sys\nprint("%s:", os.environ.get("TEST_NO_SKIPS"))\n'
            "sys.exit(%d)\n" % (line, name, code))
    for name in ("known-failures.txt", "asan-known.txt", "tsan.supp"):
        (tests / name).write_text("")
    monkeypatch.setattr(run_all, "root", tmp_path)
    monkeypatch.setattr(run_all, "HERE", "Linux")
    assert run_all.main([]) == 0
    out = capsys.readouterr().out
    assert "run_all: 2 passed, 2 skipped, 0 known failures, 0 failed" in out
    assert run_all.main(["--no-skips"]) == 1
    out = capsys.readouterr().out
    assert re.findall(r"^(\S+) +(\S+)", out, re.M)[:4] == [
        ("skip", "elsewhere"), ("ok", "passes"), ("FAIL", "stale"), ("FAIL", "stops")]
    assert "ran on Linux, which its run.py's Runs on: line leaves out" in out
    assert "skipped on Linux, which its run.py says it runs on" in out
    assert "stale: 1" in out
    assert "run_all: 1 passed, 1 skipped, 0 known failures, 2 failed: stale, stops" in out


def test_the_lines_name_only_their_own_words(tmp_path):
    (tmp_path / "odd").mkdir()
    (tmp_path / "odd" / "run.py").write_text('"""A test.\nRuns on: macOS\n"""\n')
    with pytest.raises(SystemExit):
        run_all.runs_on(tmp_path / "odd")
    (tmp_path / "odd" / "run.py").write_text('"""A test.\nRuns on: Linux, Windows\n"""\n')
    assert run_all.runs_on(tmp_path / "odd") == {"Linux", "Windows"}
    assert run_all.runs_alone(tmp_path / "odd") == set()
    (tmp_path / "odd" / "run.py").write_text('"""A test.\nRuns alone: clocks\n"""\n')
    with pytest.raises(SystemExit):
        run_all.runs_alone(tmp_path / "odd")
    (tmp_path / "odd" / "run.py").write_text('"""A test.\nRuns alone: timing, threads\n"""\n')
    assert run_all.runs_alone(tmp_path / "odd") == {"threads", "timing"}


def test_side_by_side_leaves_out_the_tests_that_run_alone(tmp_path, monkeypatch, capsys):
    # A test whose run.py has a "Runs alone:" line runs only with --alone;
    # --side-by-side runs the rest, and --tsan those whose line says
    # threads. The line goes, not the words: "helper" times through a
    # function with another name, which the words can't find.
    tests = tmp_path / "tests"
    sources = {"threads": ("worker.c", "pthread_create(&t, 0, run, 0);", "threads"),
               "clock": ("clock.c", "clock_gettime(CLOCK_MONOTONIC, &now);", "timing"),
               "sleeps": ("run.py", "import time\ntime.perf_counter()\n", "timing"),
               "helper": ("helper.c", "double t = engine_now_ms();", "timing"),
               "plain": ("maths.c", "int add(int a, int b) { return a + b; }", "")}
    for name, (source, text, why) in sources.items():
        (tests / name).mkdir(parents=True)
        (tests / name / source).write_text(text)
        doc = '"""A test.\n%s"""\n' % ("Runs alone: %s\n" % why if why else "")
        with open(tests / name / "run.py", "r+" if source == "run.py" else "w") as f:
            body = f.read() if source == "run.py" else ""
            f.seek(0)
            f.write(doc + body + "\nprint('%s: here')\n" % name)
    for name in ("known-failures.txt", "asan-known.txt", "tsan.supp"):
        (tests / name).write_text("")
    monkeypatch.setattr(run_all, "root", tmp_path)
    assert run_all.main(["--side-by-side"]) == 0
    out = capsys.readouterr().out
    assert re.findall(r"^ok +(\S+)", out, re.M) == ["plain"]
    assert "run_all --side-by-side: 1 passed, 0 skipped, 0 known failures, 0 failed" in out
    assert run_all.main(["--alone"]) == 0
    out = capsys.readouterr().out
    assert re.findall(r"^ok +(\S+)", out, re.M) == ["clock", "helper", "sleeps", "threads"]
    assert "run_all --alone: 4 passed" in out
    assert run_all.main(["--tsan"]) == 0
    assert re.findall(r"^ok +(\S+)", capsys.readouterr().out, re.M) == ["threads"]
    for refused in (["--side-by-side", "--alone"], ["--alone", "plain"]):
        assert run_all.main(refused) == 2


@pytest.mark.parametrize("source, text, line, what", [
    ("clock.c", "double t = host_clock_seconds();", "",
     "tests/t/clock.c has host_clock_seconds, and its run.py's \"Runs alone:\" line doesn't say timing"),
    ("clock.c", "clock_gettime(CLOCK_MONOTONIC, &now);", "",
     "tests/t/clock.c has clock_gettime, and its run.py's \"Runs alone:\" line doesn't say timing"),
    ("worker.c", "pthread_create(&t, 0, run, 0); usleep(10);", "Runs alone: timing\n",
     "tests/t/worker.c has pthread_create, and its run.py's \"Runs alone:\" line doesn't say threads"),
])
def test_the_run_stops_if_a_runs_alone_line_leaves_out_its_words(tmp_path, monkeypatch, source,
                                                                  text, line, what):
    # A test whose own files start threads, or read the clock or sleep, says
    # so in its line, or nothing runs: whichever tests were asked for.
    tests = tmp_path / "tests"
    for name in ("t", "other"):
        (tests / name).mkdir(parents=True)
    (tests / "t" / source).write_text(text)
    (tests / "t" / "run.py").write_text('"""A test.\n%s"""\n' % line)
    (tests / "other" / "run.py").write_text('"""Another."""\n')
    for name in ("known-failures.txt", "asan-known.txt", "tsan.supp"):
        (tests / name).write_text("")
    monkeypatch.setattr(run_all, "root", tmp_path)
    for args in ([], ["other"], ["--side-by-side"]):
        with pytest.raises(SystemExit, match=re.escape(what)):
            run_all.main(args)


def test_each_tests_runs_alone_line_says_what_its_words_find():
    # The repository's own tests: each line says what the words find, some
    # tests run alone and some side by side, and those --tsan runs are among
    # those --alone runs.
    tests = sorted(pathlib.Path(p).parent for p in (root / "tests").glob("*/run.py"))
    assert run_all.unsaid(tests) == []
    alone = {t.name for t in tests if run_all.runs_alone(t)}
    threads = {t.name for t in tests if "threads" in run_all.runs_alone(t)}
    assert threads and threads <= alone and len(alone) < len(tests)


@pytest.mark.parametrize("args", [["clang", "--no-coverage"], ["gcc", "--alone"], ["tsan"]])
def test_linux_sh_refuses_an_option_its_job_doesnt_take(args):
    # Before it builds or downloads anything.
    run = subprocess.run(["bash", str(root / ".github" / "ci" / "linux.sh"), *args],
                         capture_output=True, text=True)
    assert run.returncode == 2
    assert "linux.sh" in run.stderr and not run.stdout


def test_engine_bytes(tmp_path):
    old, new = tmp_path / "old", tmp_path / "new"
    for root in (old, new):
        (root / "kernel").mkdir(parents=True)
        (root / "kernel" / "a.o").write_bytes(b"elf")
        (root / "a.obj").write_bytes(b"coff")
        (root / "lib.a").write_bytes(b"archive")
    (new / "jsrf_recomp.exe").write_bytes(b"linked output")
    assert engine_bytes.identical(old, new)
    (new / "lib.a").write_bytes(b"Archive")
    assert not engine_bytes.identical(old, new)
    (new / "lib.a").write_bytes(b"archive")
    (new / "kernel" / "a.o").rename(new / "a.o")
    assert not engine_bytes.identical(old, new)
    (new / "a.o").rename(new / "kernel" / "a.o")
    (new / "a.obj").unlink()
    assert not engine_bytes.identical(old, new)
    assert not engine_bytes.identical(new, old)


@pytest.mark.parametrize("only", [None, "a.obj", "lib.a"])
def test_engine_bytes_rejects_incomplete_builds(tmp_path, only):
    if only:
        (tmp_path / only).write_bytes(b"partial")
    with pytest.raises(ValueError):
        engine_bytes.identical(tmp_path, tmp_path)


def test_each_tsan_group_names_its_release_or_design():
    supp = "\n".join([
        "# The file's own comment, with no entries.",
        "",
        "# Known bug 20. Fixed by b3.",
        "race:^a$",
        "race:^b$",
        "",
        "# By design: a fence word.",
        "race:^c$",
        "",
        "# Known bug 25. Fixed by 1.0, as far as it goes.",
        "race:^d$",
        "",
        "# Known bug 26, no release.",
        "race:^e$",
        "",
        "# Known bug 27. Fixed by someday.",
        "race:^f$",
    ])
    assert [p.split(":")[0] for p in run_all.supp_releases(supp)] == ["14", "17"]
    assert run_all.supp_releases((root / "tests" / "tsan.supp").read_text(encoding="utf-8")) == []


def test_each_tsan_entry_hides_at_most_its_line():
    supp = "\n".join([
        "# Known bug 20. Fixed by b3.",
        "race_top:^a$",
        "#   hides at most: one 3, two 40000",
        "race:^b$",
        "",
        "# hides at most: one 2",
        "race:^c$",
        "#   hides at most: one x",
    ])
    limits, problems = run_all.supp_limits(supp)
    assert limits == {"race_top:^a$": {"one": 3, "two": 40000}, "race:^b$": {}, "race:^c$": {}}
    assert [p.split(":")[0] for p in problems] == ["6", "8"]
    limits, problems = run_all.supp_limits((root / "tests" / "tsan.supp").read_text(encoding="utf-8"))
    assert problems == []
    # Fixing a race removes its entry. Check every remaining suppression
    # without requiring any particular bug to stay on the list.
    assert limits and all(limits.values())


def test_tsan_hidden_reports_summed_over_a_tests_programs():
    reports = "\n".join([
        "WARNING: ThreadSanitizer: data race (pid=1)",
        "SUMMARY: ThreadSanitizer: data race x.c:1 in f",
        "ThreadSanitizer: Matched 5 suppressions (pid=1):",
        "2 race_top:^recomp_mmio_write$",
        "3 race:^s_hc$",
        "ThreadSanitizer: reported 1 warnings",
        "ThreadSanitizer: Matched 4 suppressions (pid=2):",
        "4 race_top:^recomp_mmio_write$",
    ])
    assert run_all.hidden(reports) == {"race_top:^recomp_mmio_write$": 6, "race:^s_hc$": 3}


def test_coverage_merges_each_tests_counts(tmp_path, monkeypatch):
    # Two tests build src/a.c, each reaching a line of it; port/b.c is
    # built and not run; the generated code and the system's headers aren't
    # ours.
    (tmp_path / "one").mkdir()
    (tmp_path / "two").mkdir()
    (tmp_path / "one" / "a.gcno").write_bytes(b"")
    (tmp_path / "two" / "a.gcno").write_bytes(b"")
    (tmp_path / "two" / "-.gcno").write_bytes(b"")
    cwd = coverage.root.as_posix()
    reports = {
        "one": [{"current_working_directory": cwd, "files": [
            {"file": "src/a.c", "lines": [{"line_number": 1, "count": 3}, {"line_number": 2, "count": 0}]},
            {"file": "/usr/include/stdio.h", "lines": [{"line_number": 9, "count": 1}]}]}],
        "two": [{"current_working_directory": cwd + "/tests", "files": [
            {"file": "../src/a.c", "lines": [{"line_number": 2, "count": 1}, {"line_number": 3, "count": 0}]},
            {"file": "../port/b.c", "lines": [{"line_number": 5, "count": 0}]},
            {"file": "../port/recomp/gen/f.c", "lines": [{"line_number": 1, "count": 1}]}]}],
    }
    monkeypatch.setattr(coverage, "gcov", lambda note: None if note.name == "-.gcno" else reports[note.parent.name])
    found, unread, _ = coverage.coverage(tmp_path)
    assert found == {"src/a.c": (2, 3), "port/b.c": (0, 1)}
    assert unread == ["two/-.gcno"]


@pytest.mark.skipif(os.name == "nt" or not shutil.which("gcc") or not shutil.which("gcov"),
                    reason="GCC's line counts, as CI's GCC job has them")
def test_tests_that_end_with_exit_write_their_counts(tmp_path):
    # kernel_clock, usb_interrupt and file_apc end with _exit(), as threads
    # they start run on. Built for coverage (run_all.py --coverage), each
    # writes its line counts first: every .gcno its compiles left has its
    # .gcda beside it, where without the dump there were none.
    names = ["kernel_clock", "usb_interrupt", "file_apc"]
    run = subprocess.run([sys.executable, str(root / "tests" / "run_all.py"), "--coverage",
                          str(tmp_path), *names], capture_output=True, text=True)
    assert "run_all --coverage: 3 passed" in run.stdout, run.stdout
    for name in names:
        notes = sorted((tmp_path / name).glob("*.gcno"))
        assert notes, name
        assert [n.name for n in notes if not n.with_suffix(".gcda").exists()] == [], name


def test_coverage_cc_names_each_compile_apart(tmp_path):
    # tests/coverage_cc.py, run_all.py --coverage's compiler, runs the
    # compiler it is given (a command, as CC is) with the other arguments, its
    # own two options wherever a run.py put them (developer's run.py puts
    # -pthread straight after the compiler's name), and a -dumpdir in the
    # test's counts folder new for each call. The compiler here prints what
    # it was given.
    counts = (tmp_path / "counts").as_posix()
    printer = shlex.join([sys.executable, "-c", "import json, sys; print(json.dumps(sys.argv[1:]))"])

    def call(*args):
        run = subprocess.run([str(root / "tests" / "coverage_cc.py"), *args],
                             capture_output=True, text=True, check=True)
        return json.loads(run.stdout)

    first = call("-pthread", "--coverage-counts=" + counts, "--coverage-compiler=" + printer,
                 "--coverage", "-c", "a.c", "-o", "a.o")
    second = call("--coverage-counts=" + counts, "--coverage-compiler=" + printer, "a.c")
    assert first[:-1] == ["-pthread", "--coverage", "-c", "a.c", "-o", "a.o", "-dumpdir"]
    assert second[:-1] == ["a.c", "-dumpdir"]
    for args in (first, second):
        assert re.fullmatch(re.escape(counts) + "/[0-9a-f]{12}-", args[-1])
    assert first[-1] != second[-1]
    without = subprocess.run([str(root / "tests" / "coverage_cc.py"), "a.c"],
                             capture_output=True, text=True)
    assert without.returncode != 0 and "usage" in without.stderr


@pytest.mark.skipif(os.name == "nt" or not shutil.which("gcc") or not shutil.which("gcov"),
                    reason="GCC's line counts, as CI's GCC job has them")
def test_coverage_cc_keeps_each_programs_counts(tmp_path):
    # Two programs built from the same file through coverage_cc.py, each
    # running a line of it the other doesn't: both lines are counted. With
    # one -dumpdir for both, as run_all.py had, CI's GCC (11) kept only the
    # last program's counts ("overwriting an existing profile data with a
    # different timestamp"), and line 4 read as never run.
    (tmp_path / "lib.c").write_text("int lib(int x)\n{\n    if (x)\n        return 1;\n    return 2;\n}\n")
    for name, arg, result in (("a", 1, 1), ("b", 0, 2)):
        (tmp_path / (name + ".c")).write_text(
            "int lib(int);\nint main(void) { return lib(%d) != %d; }\n" % (arg, result))
    counts = tmp_path / "counts"
    counts.mkdir()
    cc = [str(root / "tests" / "coverage_cc.py"), "--coverage-counts=" + counts.as_posix(),
          "--coverage-compiler=gcc", "--coverage"]
    for name in ("a", "b"):
        subprocess.run(cc + [name + ".c", "lib.c", "-o", name], cwd=tmp_path, check=True)
        subprocess.run([str(tmp_path / name)], check=True)
    reached = set()
    for note in counts.glob("*lib.gcno"):
        for report in coverage.gcov(note) or []:
            for f in report["files"]:
                reached |= {line["line_number"] for line in f["lines"] if line["count"]}
    assert {4, 5} <= reached


def test_coverage_names_programs_that_wrote_no_counts(tmp_path, monkeypatch):
    # A program that ended without its exit handlers (an _exit, a crash, a
    # timeout) left .gcno files with no .gcda beside them: their files of
    # src/ and port/ with code are named, by test. Not a compile whose
    # program wrote its counts, a file with no code (a table, as
    # nv2a_uniforms.c is), or a file not ours.
    cwd = coverage.root.as_posix()
    notes = {
        ("clock", "1-timer"): [{"file": "src/kernel/timer.c", "functions": [{"name": "f"}]},
                               {"file": "src/platform/check.h", "functions": [{"name": "g"}]},
                               {"file": "tests/clock/test_main.c", "functions": [{"name": "main"}]}],
        ("clock", "1-table"): [{"file": "src/gl/table.c", "functions": []}],
        ("apu", "2-mix"): [{"file": "src/apu/mix.c", "functions": [{"name": "h"}]}],
    }
    for (test, name), files in notes.items():
        (tmp_path / test).mkdir(exist_ok=True)
        (tmp_path / test / (name + ".gcno")).write_bytes(b"")
        for f in files:
            f["lines"] = [{"line_number": 1, "count": 0}]
    (tmp_path / "apu" / "2-mix.gcda").write_bytes(b"")
    monkeypatch.setattr(coverage, "gcov", lambda note: [{"current_working_directory": cwd,
                                                         "files": notes[note.parent.name, note.stem]}])
    found, unread, uncounted = coverage.coverage(tmp_path)
    assert uncounted == [("clock", "src/kernel/timer.c"), ("clock", "src/platform/check.h")]
    assert found["src/kernel/timer.c"] == (0, 1) and unread == []


@pytest.mark.parametrize("groups, recipe", [
    ("linux tests", "launcher/image.sh"),
    ("conformance", "launcher/image-386.sh"),
])
def test_images_named_for_their_recipe(groups, recipe):
    # launcher/images.sh's name needs no Docker: the groups, and the SHA-256
    # of the recipe that makes the image.
    sha = hashlib.sha256((root / recipe).read_bytes()).hexdigest()
    out = subprocess.run(["bash", str(root / "launcher/images.sh"), "name", groups],
                         capture_output=True, text=True, check=True).stdout.strip()
    assert out == "ghcr.io/spriteice/jsrf-pc-build:%s-%s" % (groups.replace(" ", "-"), sha)


def test_conformance_image_is_alone():
    r = subprocess.run(["bash", str(root / "launcher/images.sh"), "name", "conformance tests"],
                       capture_output=True, text=True)
    assert r.returncode == 2 and "usage" in r.stderr


def test_llvm_mingw_uses_a_whole_checked_copy_again(tmp_path, monkeypatch, capsys):
    # A tiny stand-in for the release's zip, by its own SHA-256.
    import io
    import zipfile
    blob = io.BytesIO()
    with zipfile.ZipFile(blob, "w") as z:
        z.writestr("tc/bin/gcc.exe", b"clang")
    data = blob.getvalue()
    monkeypatch.setattr(llvm_mingw, "NAME", "tc")
    monkeypatch.setattr(llvm_mingw, "SHA256", hashlib.sha256(data).hexdigest())
    fetched = []

    def fake_fetch(url, path, sha256):
        fetched.append(url)
        pathlib.Path(path).write_bytes(data)
    monkeypatch.setattr(llvm_mingw, "fetch", fake_fetch)
    unpacked = []
    real = zipfile.ZipFile.extractall
    monkeypatch.setattr(zipfile.ZipFile, "extractall",
                        lambda self, where: (unpacked.append(where), real(self, where)))
    d = str(tmp_path)
    bin_path = str((tmp_path / "tc" / "bin").resolve())

    assert llvm_mingw.main([d]) == 0                        # fetched, unpacked
    assert (len(fetched), len(unpacked)) == (1, 1)
    assert llvm_mingw.main([d]) == 0                        # both kept
    assert (len(fetched), len(unpacked)) == (1, 1)
    (tmp_path / "tc.unpacked").unlink()                     # an unpack cut short
    (tmp_path / "tc" / "bin" / "stale").write_text("x")
    assert llvm_mingw.main([d]) == 0                        # the zip kept, unpacked afresh
    assert (len(fetched), len(unpacked)) == (1, 2)
    assert not (tmp_path / "tc" / "bin" / "stale").exists()
    (tmp_path / "tc.zip").write_bytes(b"not it")            # a zip without the SHA-256
    assert llvm_mingw.main([d]) == 0                        # the marker still holds
    (tmp_path / "tc.unpacked").write_text("another\n")
    assert llvm_mingw.main([d]) == 0                        # fetched and unpacked again
    assert (len(fetched), len(unpacked)) == (2, 3)
    assert capsys.readouterr().out.split() == [bin_path] * 5


# push_gate.py, on a repository made here with a bare "origin" beside it.
# What it must refuse is put together from pieces, so that this file, which
# the gate reads like any other, holds none of it whole.
LINK = "https://claude" + ".ai/code/" + "session_" + "01Ab" * 6
TRAILER = "Claude-" + "Session" + ": see the thread"
WORD = "Zebedee"
GIT_ENV = {"GIT_CONFIG_GLOBAL": os.devnull, "GIT_CONFIG_NOSYSTEM": "1",
           "GIT_AUTHOR_NAME": "A Tester", "GIT_AUTHOR_EMAIL": "tester@example.invalid",
           "GIT_COMMITTER_NAME": "A Tester", "GIT_COMMITTER_EMAIL": "tester@example.invalid"}


def run_git(repo, *args, stdin=None):
    done = subprocess.run(("git",) + args, cwd=repo, env={**os.environ, **GIT_ENV},
                          input=stdin, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    assert done.returncode == 0, done.stderr.decode()
    return done.stdout.decode()


@pytest.fixture
def gate(tmp_path, monkeypatch):
    """A clone on main, one commit behind nothing: `commit` adds one (signed
    unless told otherwise, by a gpgsig header the way git writes one, which
    is all the gate looks for), and `run` gives the gate's exit code and
    lines."""
    for name, value in GIT_ENV.items():
        monkeypatch.setenv(name, value)
    origin, work = tmp_path / "origin.git", tmp_path / "work"
    run_git(tmp_path, "init", "-q", "--bare", "-b", "main", str(origin))
    run_git(tmp_path, "init", "-q", "-b", "main", str(work))
    (work / ".gitignore").write_text("*.log\nport/recomp/\n")
    (work / "README.md").write_text("The game.\n")
    (work / "a.c").write_text("int a;\n")
    run_git(work, "add", "-A")
    run_git(work, "commit", "-q", "-m", "The start")
    run_git(work, "remote", "add", "origin", str(origin))
    run_git(work, "push", "-q", "origin", "main")
    run_git(work, "fetch", "-q", "origin")
    words = tmp_path / "words.txt"
    words.write_text("# words the repository mustn't hold\n%s\n" % WORD)
    monkeypatch.chdir(work)

    class Gate:
        repo = work
        remote = origin
        words_file = words

        @staticmethod
        def commit(message, signed=True, force=()):
            run_git(work, "add", "-A")
            for path in force:
                run_git(work, "add", "-f", path)
            run_git(work, "commit", "-q", "-m", message)
            if signed:
                raw = run_git(work, "cat-file", "-p", "HEAD")
                header, _, body = raw.partition("\n\n")
                header += ("\ngpgsig -----BEGIN SSH SIGNATURE-----\n made for the test\n"
                           " -----END SSH SIGNATURE-----")
                new = run_git(work, "hash-object", "-t", "commit", "-w", "--stdin",
                              stdin=(header + "\n\n" + body).encode()).strip()
                run_git(work, "update-ref", "refs/heads/main", new)

        @staticmethod
        def run(*args, capsys):
            code = push_gate.main(["--words", str(words)] + list(args))
            return code, capsys.readouterr().out.splitlines()

    return Gate


def test_push_gate_says_nothing_of_a_signed_clean_commit(gate, capsys):
    (gate.repo / "a.c").write_text("int a;\nint session_table;\n")
    gate.commit("Engine: a second int\n\nCo-Authored-By: Claude <noreply@anthropic.com>")
    assert gate.run(capsys=capsys) == (0, [])


def test_push_gate_finds_an_unsigned_commit(gate, capsys):
    (gate.repo / "a.c").write_text("int b;\n")
    gate.commit("Engine: b", signed=False)
    code, lines = gate.run(capsys=capsys)
    assert code == 1 and len(lines) == 1 and lines[0].endswith(": unsigned")


@pytest.mark.parametrize("message, what", [
    ("Engine: b\n\n" + LINK, "a Claude link"),
    ("Engine: b\n\n" + TRAILER, "a Claude-Session line"),
    ("Engine: b, as %s asked" % WORD.lower(), "1 of the words file's words"),
])
def test_push_gate_reads_each_message(gate, capsys, message, what):
    (gate.repo / "a.c").write_text("int b;\n")
    gate.commit(message)
    code, lines = gate.run(capsys=capsys)
    assert code == 1 and any(line.endswith("its message has " + what) for line in lines)
    assert WORD.lower() not in "\n".join(lines).lower()


def test_push_gate_reads_what_a_commit_adds_not_what_it_takes_out(gate, capsys):
    (gate.repo / "a.c").write_text("int a; /* for %s */\n" % WORD)
    gate.commit("Engine: a comment")
    code, lines = gate.run(capsys=capsys)
    assert code == 1 and lines == [lines[0]] and "a.c adds 1 of the words" in lines[0]
    # The next push takes the word out again: nothing to say of that commit.
    run_git(gate.repo, "push", "-q", "origin", "main")
    run_git(gate.repo, "fetch", "-q", "origin")
    (gate.repo / "a.c").write_text("int a;\n")
    gate.commit("Engine: the comment goes")
    assert gate.run(capsys=capsys) == (0, [])


def test_push_gate_finds_a_file_gitignore_keeps_out(gate, capsys):
    (gate.repo / "last-run.log").write_text("a log\n")
    (gate.repo / "port" / "recomp" / "gen").mkdir(parents=True)
    (gate.repo / "port" / "recomp" / "gen" / "f.c").write_text("int f;\n")
    gate.commit("Oops", force=("last-run.log", "port/recomp/gen/f.c"))
    code, lines = gate.run(capsys=capsys)
    assert code == 1
    assert sorted(line.split(": ", 1)[1] for line in lines) == [
        "last-run.log is a file .gitignore keeps out",
        "port/recomp/gen/f.c is a file .gitignore keeps out"]


def test_push_gate_keeps_the_readme_for_a_release(gate, capsys):
    (gate.repo / "README.md").write_text("The game, with a new feature.\n")
    gate.commit("Renderer: a new feature")
    code, lines = gate.run(capsys=capsys)
    assert code == 1 and "README.md changes" in lines[0]
    assert gate.run("--release", capsys=capsys) == (0, [])


def test_push_gate_asks_the_remote_for_main(gate, capsys, tmp_path):
    other = tmp_path / "other"
    run_git(tmp_path, "clone", "-q", str(gate.remote), str(other))
    (other / "b.c").write_text("int b;\n")
    run_git(other, "add", "-A")
    run_git(other, "commit", "-q", "-m", "Someone else's push")
    run_git(other, "push", "-q", "origin", "main")
    (gate.repo / "a.c").write_text("int c;\n")
    gate.commit("Engine: c")
    code, lines = gate.run(capsys=capsys)
    assert code == 1 and "on the remote it is" in lines[0]


def test_push_gate_with_nothing_to_push(gate, capsys):
    code, lines = gate.run(capsys=capsys)
    assert code == 1 and "nothing to push" in lines[0]


def test_push_gate_on_what_is_staged(gate, capsys, tmp_path):
    message = tmp_path / "message.txt"
    message.write_text("Engine: d\n")
    (gate.repo / "a.c").write_text("int d;\n")
    run_git(gate.repo, "add", "-A")
    assert gate.run("--staged", "--message", str(message), capsys=capsys) == (0, [])
    message.write_text("Engine: d\n\n" + LINK + "\n")
    (gate.repo / "notes.txt").write_text("thanks, %s\n" % WORD)
    run_git(gate.repo, "add", "-A")
    code, lines = gate.run("--staged", "--message", str(message), capsys=capsys)
    assert code == 1 and lines == [
        "staged: its message has a Claude link",
        "staged: its message has a session's id",
        "staged: notes.txt adds 1 of the words file's words"]


def test_push_gate_checks_nothing_without_its_words(gate, capsys):
    gate.words_file.write_text("# none\n")
    code, lines = gate.run(capsys=capsys)
    assert code == 1 and "nothing was checked" in lines[0]
    gate.words_file.unlink()
    code, lines = gate.run(capsys=capsys)
    assert code == 1 and "nothing was checked" in lines[0]
