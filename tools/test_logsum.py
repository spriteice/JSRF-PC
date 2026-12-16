"""tools/logsum.py against the lines the engine prints.

CI never runs the game, so each line logsum reads is taken here from the
engine's own source: the printf that prints it, found by a piece of its text,
filled in with values, and read back by logsum. A line reworded, reordered or
dropped in the engine fails here, by name, before a log of it reaches
logsum.
"""
import contextlib
import io
import json
import pathlib
import re

import pytest

from tools import logsum

ROOT = pathlib.Path(__file__).resolve().parents[1]

# A printf conversion: flags, width, precision, length, and the conversion.
CONVERSION = re.compile(r"%([-+ #0]*)(\d*)(\.\d+)?(hh|h|ll|l|L|z|j|t)?([diouxXeEfgGcsp%])")
ESCAPES = {"n": "\n", "r": "\r", "t": "\t", '"': '"', "\\": "\\", "'": "'"}


def _literal_end(text, start):
    """The index just past the C string literal that opens at text[start]."""
    i = start + 1
    while text[i] != '"':
        i += 2 if text[i] == "\\" else 1
    return i + 1


def _unescape(body):
    return re.sub(r"\\(.)", lambda m: ESCAPES[m.group(1)], body)


def _skip_space(text, i, step):
    """Past whitespace and comments, forwards (step 1) or backwards (-1)."""
    while True:
        if step > 0 and text.startswith("/*", i):
            i = text.index("*/", i) + 2
        elif step < 0 and text.startswith("*/", i - 1):
            i = text.rindex("/*", 0, i) - 1
        elif 0 <= i < len(text) and text[i].isspace():
            i += step
        else:
            return i


TAGS = dict(re.findall(r'^#define RL_TAG_(\w+) "([^"]+)"',
                       (ROOT / "src/platform/log_tags.h").read_text(encoding="utf-8"), re.M))


def log_formats(text):
    """Expand literal tags so source-based fixtures also cover legacy payloads."""
    def expand(m):
        spaces = "  " if m[1] else ""
        return f'recomp_log("{spaces}[{TAGS[m[2]]}]'

    text = re.sub(r'\brecomp_log(_i)?\([^,\n]+,\s*(\w+),\s*"', expand, text)
    text = re.sub(r'\brecomp_report(_i)?\(RC_FIELDS\([^;"]*?\),\s*(\w+),\s*"', expand, text)
    return re.sub(r'" RL_TAG_(\w+) "', lambda m: TAGS[m[1]], text)


def c_format(path, anchor):
    """The whole format string of the printf in path whose text holds anchor:
    its string literals joined, with any `#define NAME "..."` of the same file
    between them put in. Where several print it, they must print the same."""
    text = log_formats((ROOT / path).read_text(encoding="utf-8"))
    found = {_format_at(text, m.start()) for m in re.finditer(re.escape(anchor), text)}
    assert len(found) == 1, f"{path}: {len(found) or 'no'} different lines print {anchor!r}, not 1"
    return found.pop()


def _format_at(text, where):
    # Back to the literal's opening quote, then over the literals before it.
    start = where
    while text[start] != '"' or text[start - 1] == "\\":
        start -= 1
    while True:
        i = _skip_space(text, start - 1, -1)
        if text[i] != '"':
            break
        start = i - 1
        while text[start] != '"' or text[start - 1] == "\\":
            start -= 1
    defines = dict(re.findall(r'^#define\s+(\w+)\s+"([^"\n]*)"', text, re.M))
    out, i = [], start
    while True:
        i = _skip_space(text, i, 1)
        if text[i] == '"':
            end = _literal_end(text, i)
            out.append(_unescape(text[i + 1:end - 1]))
            i = end
            continue
        name = re.match(r"\w+", text[i:])
        if not name or name.group() not in defines:
            return "".join(out)
        out.append(defines[name.group()])
        i += name.end()


def render(path, anchor, *values):
    """The line(s) the printf prints with these values, one for each of its
    conversions: a C format turned into Python's, its length modifiers
    dropped."""
    fmt = c_format(path, anchor)
    convs = [m.group(5) for m in CONVERSION.finditer(fmt) if m.group(5) != "%"]
    assert len(convs) == len(values), \
        f"{path}: {anchor!r} takes {len(convs)} values ({''.join(convs)}), the test gives {len(values)}"
    py = CONVERSION.sub(lambda m: "%" + m.group(1) + m.group(2) + (m.group(3) or "")
                        + {"u": "d", "i": "d", "p": "s"}.get(m.group(5), m.group(5)), fmt)
    return py % values


def one_line(text):
    """A printed line without its newline: logsum reads the log line by line."""
    assert text.count("\n") <= 1 and not text.rstrip("\n").count("\n"), repr(text)
    return text.rstrip("\n")


# Each line logsum reads, as the engine prints it: (file, a piece of its
# text, its values). The values are kept apart from logsum's own patterns, so
# the tests below say what logsum must make of them.
GL = "src/nv2a_gl/nv2a_gl.c"
PACE_FILE = "src/nv2a_gl/nv2a_pace.c"
PROF_FILE = "src/nv2a_gl/nv2a_prof.c"
PRESENT_FILE = "src/nv2a_gl/nv2a_present.c"
TEX_FILE = "src/nv2a_gl/nv2a_tex_cache.c"
PACE = (GL, "[PACE] %llu frames paced at the flip",
        600, 3, 21.5, 1, 2.5, 0, 10, 580, 7, 2, 1, 600)
SPIN = (GL, "; spinning the last %.2f ms", 1.25, 2.5, 4, 0.75)
HITCH = (PACE_FILE, "[HITCH] frame %u: ", 1234, 41.7, 812, 3, 12.5, 6.0, ", pipelines 1.0 ms", 5, 8.25, 20.0, 2)
FENCE = ("src/kernel/nv2a_pb_fence.c", "[NV2A] waits for a fence: ", 7, 1500.0, 12.5, 3)
TMAKE = (GL, "[GL] %u textures made in ", 120, 900.0, 600.0, 300.0, 7.5, 33.0, 40, 50.0, 80, 550.0)
GL_DRAWS = (GL, "  [GL] %u draws, %llu triangles", 30000, *([0] * 23), *([""] * 8), *([0] * 6))
QUEUE = ("src/kernel/nv2a_device.c", "[NV2A] queue: %lu flushes", 900, 600, 64.0, 512.0, 2)
APU_LINE = ("src/apu/apu_core.c", "VOICE_ON, ")
APU_VALUES = (0, 1, 0, "", "", "running", 0, 0, 5, 6, "not run", 70, 41, 29, 3, 4, 5, 6, 7, 8)
# The prefix the 10 s report gives the APU's line (its mcpx_apu_debug_print).
APU = ("src/kernel/kernel_bridge.c", '"  [APU] ")')
CPU_HEAD = ("port/cpuprof.c", "[CPUPROF] the last %.1f s", 10.0, "")
CPU_THREAD = ("port/cpuprof.c", "[CPUPROF]   thread %d (%s) %.0f%% of a core", 4242, "jsrf_recomp", 93.0, 9100)
CPU_THREAD_BARE = ("port/cpuprof.c", "[CPUPROF]   thread %d (%s) %lu samples:", 4343, "exited", 800)
CPU_FN = ("port/cpuprof.c", "%s %s %.1f%%")
GLPROF_SHARE = (PROF_FILE, "[GLPROF]   draws in all", 40.5, 12.0, 3.0, 9.5, 20.0)
GLPROF_WALK = (PROF_FILE, "[GLPROF]   pushbuffer walk", 85.0, 1800)
GLPROF_FPS = (PROF_FILE, "[GLPROF]   %.1f fps, ", 60.0, 60.0, 300.0, 9000.0)
CARD = (PROF_FILE, "the card, by its own clock: %d frames", 590, 4.5, 9.0, 16.7, 20.0, 1, "", 0.05)
CLOCK = "src/nv2a_gl/nv2a_display_clock.c"
DISPLAY_PACED = (CLOCK, "%lu paced by it, %.2f ms into a refresh", 598, 2.0, 0.25, 1)
DISPLAY_BY_GAME = (CLOCK, '"by the game\'s clock (%s)"', "the counts don't agree")
DISPLAY = (CLOCK, "[PACE] the display: %.3f Hz")
DISPLAY_COUNTS = (600, 590, 2, 2, 1, 1, 1, 1, 2, 12, 0.5)
DISPLAY_NOT = (CLOCK, "[PACE] the display: frames paced by the game's clock",
               "RECOMP_PACE_DISPLAY=0", 12, 0.5)
# What the presenter's 10 s report names its window (ps_line's caller).
PRESENT_WINDOW = "the last 10 s"
PRESENT_HZ = (PRESENT_FILE, "on screen for 1 refresh %llu", PRESENT_WINDOW, 590, 10, 560, 25, 3, 1, 1, 59.94)
PRESENT_NO_HZ = (PRESENT_FILE, "on screen under 14 ms %llu", PRESENT_WINDOW, 590, 10, 5, 570, 10, 4, 1)


def apu_line():
    return render(*APU_LINE, render(*APU), *APU_VALUES)


def display_line(paced):
    """The display's line in a [PACE] report, paced as the engine says it."""
    counts = DISPLAY_COUNTS
    return render(*DISPLAY, 59.998, counts[0], render(*paced), *counts[1:])


def test_pace():
    m = logsum.PACE.search(render(*PACE))
    assert m.groups() == ("600", "3", "10", "580", "7", "2", "1")


def test_pace_spin():
    m = logsum.SPIN.search(render(*PACE) + render(*SPIN))
    assert m.groups() == ("1.25", "2.50", "4", "0.75")


def test_hitch():
    m = logsum.HITCH.match(one_line(render(*HITCH)))
    assert m.groups() == ("1234", "41.7", "812", "3", "12.5", "5", "8.2", "20.0", "2")


def test_fence():
    assert logsum.FENCE.search(render(*FENCE)).groups() == ("7", "1500", "12.5", "3")


def test_textures_made():
    m = logsum.TMAKE.search(render(*TMAKE))
    assert m.groups() == ("120", "900", "600", "300", "7.50", "33.0", "40", "50", "80", "550")


def test_gl_draws():
    first = render(*GL_DRAWS).splitlines()[0]
    assert logsum.GL_DRAWS.search(first).group(1) == "30000"


def test_queue():
    assert logsum.QUEUE.search(render(*QUEUE)).groups() == ("600", "64")


def test_apu():
    assert logsum.APU.search(apu_line()).group(1) == "41"


def test_cpu_profile():
    assert logsum.CPU_HEAD.search(render(*CPU_HEAD)).group(1) == "10.0"
    line = render(*CPU_THREAD) + render(*CPU_FN, "", "sub_00191440", 41.5) + render(*CPU_FN, ",", "gl_method", 9.0)
    m = logsum.CPU_THREAD.search(line)
    assert m.groups()[:4] == ("4242", "jsrf_recomp", "93", "9100")
    bare = logsum.CPU_THREAD.search(render(*CPU_THREAD_BARE))
    assert bare.groups()[:4] == ("4343", "exited", None, "800")


def test_gl_profile():
    assert logsum.GLPROF_SHARE.search(render(*GLPROF_SHARE)).groups() == ("40.5", "9.5", "20.0")
    assert logsum.GLPROF_WALK.search(render(*GLPROF_WALK)).groups() == ("85.0", "1800")
    assert logsum.GLPROF_FPS.search(render(*GLPROF_FPS)).group(1) == "60.0"
    assert logsum.CARD.search(render(*CARD)).groups() == ("590", "4.5", "9.0")


def test_display():
    m = logsum.DISPLAY.search(display_line(DISPLAY_PACED))
    assert m.group(1, 2, 5, 6) == ("59.998", "600", "12", "0.500")
    assert m.group(4).split() == ["590", "2", "2", "1", "1", "1", "1", "2"]
    assert logsum.DISPLAY_PACED.match(m.group(3)).groups() == ("598", "2.00", "0.25", "1")
    m = logsum.DISPLAY.search(display_line(DISPLAY_BY_GAME))
    assert m.group(3) == "by the game's clock (the counts don't agree)"
    assert logsum.DISPLAY_NOT.search(render(*DISPLAY_NOT)).groups() == ("RECOMP_PACE_DISPLAY=0", "12")


def test_present_window():
    text = (ROOT / PRESENT_FILE).read_text(encoding="utf-8")
    assert f'ps_line("{PRESENT_WINDOW}", ' in text


@pytest.mark.parametrize("site,held", [(PRESENT_HZ, (560, 25, 3, 1, 1)), (PRESENT_NO_HZ, (5, 570, 10, 4, 1))])
def test_present(site, held):
    m = logsum.PRESENT.search(render(*site))
    assert m.group(1, 2) == ("590", "10")
    assert tuple(int(x) for x in m.groups()[3:8]) == held


def pace(frames, late, held19, held30, longer):
    """A [PACE] report, the run so far: frames on time but those held."""
    on_time = frames - held19 - held30 - longer
    return render(GL, "[PACE] %llu frames paced at the flip", frames, late, 21.5, 0, 0.0, 0,
                  0, on_time, held19, held30, longer, frames) + "\n"


def linux_run():
    """A run on the Ally X, as its log has it: the start, the settings, two
    hitches, four reports (the last at exit) with what follows each."""
    rt = "src/nv2a_gl/nv2a_gfx_gl.c"
    target = " %d:%ux%u%s%s %.1f MB"
    return "".join([
        render("port/main.c", "=== JSRF-PC %s", "b1.4"),
        render("port/developer.c", "[DEV] %s=%s from ", "RECOMP_GL_PROFILE", "1"),
        render(GL, "[WIN] SDL window (%s video)", "x11", "1280x800", "", ""),
        render(GL, "  [GL] %s | %s | GLSL %s", "4.6 (Compatibility Profile) Mesa 25.0", "AMD Radeon", "4.60"),
        render(GL, "[GL] anti-aliasing: SMAA", "off", 4, "the settings", 8, ""),
        render(GL, "[GL] anisotropic filtering: %dx from %s", 16, "the settings", 16),
        render(rt, "[GL] %d render targets, ", 2, 0, 1, 6.0,
               render(rt, target, 1, 1280, 960, "", " +depth", 4.7) + render(rt, target, 2, 640, 480, "", " no depth", 1.2)),
        render(TEX_FILE, "  [GL] DXT textures handed to the device as they are"),
        render("src/nv2a_gl/nv2a_display_clock.c", "[WIN] %s\\n",
               render("src/nv2a_gl/nv2a_display_clock.c", "the display refreshes at %.3f Hz", 59.998, "frames are paced by it")),
        render(PACE_FILE, "[HITCH] frame %u: ", 100, 41.7, 812, 3, 12.5, 6.0, "", 5, 8.25, 20.0, 2),
        pace(300, 2, 1, 0, 0),
        render(*GL_DRAWS), render(*QUEUE), display_line(DISPLAY_PACED), apu_line(),
        render(PACE_FILE, "[HITCH] frame %u: ", 450, 60.2, 900, 9, 30.0, 10.0, "", 12, 20.0, 10.2, 0),
        render(*CPU_HEAD), render(*CPU_THREAD), render(*CPU_FN, "", "sub_00191440", 41.5), "\n",
        render(*CPU_THREAD_BARE), render(*CPU_FN, "", "gl_method", 30.0), "\n",
        render(*GLPROF_SHARE), render(*GLPROF_WALK), render(*GLPROF_FPS), render(*CARD),
        pace(900, 50, 3, 1, 0),
        render(GL, "  [GL] %u draws, %llu triangles", 90000, *([0] * 23), *([""] * 8), *([0] * 6)),
        pace(1500, 51, 4, 1, 0),
        pace(1600, 51, 4, 1, 0),
        render(*SPIN), "\n",
    ])


def windows_run():
    return "".join([
        render("port/main.c", "=== JSRF-PC %s", "b1.4"),
        render(GL, "[WIN] SDL window (%s video)", "windows", "1920x1080", "", ""),
        render("port/developer.c", "[DEV] Log to file off: nothing"),
        pace(600, 0, 0, 0, 0), render(*PRESENT_HZ),
        pace(1200, 10, 0, 0, 0),
        pace(1800, 10, 0, 0, 0),
    ])


def test_scale_at_a_wide_shape(tmp_path):
    """A widened frame is as wide as its shape: the scale is its height's."""
    rt = "src/nv2a_gl/nv2a_gfx_gl.c"
    target = " %d:%ux%u%s%s %.1f MB"
    log = tmp_path / "last-run.log"
    log.write_text("".join([
        render("port/main.c", "=== JSRF-PC %s", "c5d2b19-aspect"),
        render(rt, "[GL] %d render targets, ", 1, 0, 1, 13.1, render(rt, target, 1, 3413, 1440, "", " +depth", 13.1)),
        pace(300, 0, 0, 0, 0),
    ]), encoding="utf-8")
    run, = logsum.parse(str(log))
    assert "render scale 3x (target 1: 3413x1440)" in run["info"]


def test_a_log(tmp_path):
    log = tmp_path / "last-run.log"
    log.write_text(linux_run() + windows_run(), encoding="utf-8")
    linux, windows = logsum.parse(str(log))

    assert linux["version"] == "b1.4" and linux["dev"] == ["RECOMP_GL_PROFILE=1"]
    assert linux["info"][0].startswith("[WIN] SDL window (x11 video)")
    assert any(i.startswith("[GL] 4.6") for i in linux["info"])
    assert "render scale 2x (target 1: 1280x960)" in linux["info"]
    assert "DXT textures handed to the device as they are" in linux["info"]
    assert linux["display"] == ["the display refreshes at 59.998 Hz by the kernel's count: frames are paced by it"]
    rows = linux["windows"]
    assert [r["frames"] for r in rows] == [300, 600, 600, 100]
    assert [r["late"] for r in rows] == [2, 48, 1, 0]
    assert [r["held"] for r in rows] == [1, 3, 1, 0]
    assert [r["worst"] for r in rows] == [41.7, 60.2, None, None]
    assert rows[0]["draws"] == 30000 and rows[1]["draws"] == 60000
    assert rows[0]["queue_kb"] == 600 * 64 and rows[0]["voices"] == 41
    assert rows[0]["display"].startswith("60.00 Hz: 598 of 600 paced")
    game, gpu = logsum.classify(rows[1]["window"]["cpu"])
    assert (game["tid"], gpu["tid"]) == ("4242", "4343")
    assert rows[1]["window"]["card"] == [(590, 4.5, 9.0)]
    assert linux["spin"].group(1) == "1.25"
    assert not windows["dev"] and windows["windows_os"] and windows["notes"]
    # Held on screen, at 59.94 Hz: two refreshes or more (19 ms or longer).
    assert [r["window"]["present"] for r in windows["windows"]] == [(590, 10, 25 + 3 + 1 + 1), None, None]

    out = logsum.report(str(log), [linux, windows])
    assert "| 2 | 600 | 48 | 8.0 | 3 | 1 | 60 | 100 |" in out
    assert "**Finish line (Ally X, at most 5% late and 3 held in 10 s):** 1 of 2 reports over 5% late" in out
    assert "- frame 450: 60.2 ms, 900 draws" in out
    assert "**Finish line (Windows, under 1% late):** 1 of 1 reports at 1% or more" in out


def test_json_holds_what_the_table_shows(tmp_path):
    log = tmp_path / "last-run.log"
    log.write_text(linux_run() + windows_run(), encoding="utf-8")
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        assert logsum.main(["logsum.py", "--json", str(log)]) == 0
    linux, windows = json.loads(out.getvalue())["logs"][0]["runs"]
    # Each report's numbers, formatted as the table formats them, make its row.
    table = logsum.report(str(log), logsum.parse(str(log)))
    for run in (linux, windows):
        for i, v in enumerate(run["reports"], 1):
            cells = [i, v["frames"], v["late"], logsum.fmt(v["late_pct"], "{:.1f}"), v["held"], v["held30"],
                     logsum.fmt(v["worst_ms"], "{:.0f}", "<25"), logsum.fmt(v["draws_per_frame"], "{:.0f}"),
                     logsum.fmt(v["kwords_per_frame"], "{:.0f}"), logsum.fmt(v["voices"])]
            assert "| " + " | ".join(map(str, cells)) + " |" in table

    assert (linux["device"], windows["device"]) == ("linux", "windows")
    assert linux["version"] == "b1.4" and linux["dev"] == ["RECOMP_GL_PROFILE=1"] and windows["notes"]
    second = linux["reports"][1]
    assert (second["game_thread"]["tid"], second["gpu_thread"]["tid"]) == (4242, 4343)
    assert (second["game_thread"]["core_pct"], second["gpu_thread"]["core_pct"]) == (93, None)
    assert second["game_thread"]["top"][0] == ["sub_00191440", 41.5]
    assert list(second["gpu_split"]) == list(logsum.SPLIT)
    assert second["card"] == {"avg_ms": 4.5, "worst_ms": 9.0}
    assert linux["reports"][0]["display"].startswith("60.00 Hz: 598 of 600 paced")
    assert linux["totals"] == {"frames": 1600, "late": 51, "late_pct": 100.0 * 51 / 1600, "held": 5, "reports": 4}
    assert linux["finish_line"] == {"device": "linux", "reports": 2, "left_out": 2, "over_late": 1,
                                    "over_held": 0, "most_held": 3}
    assert windows["finish_line"] == {"device": "windows", "reports": 1, "left_out": 2, "over_late": 1}
    assert [(f["frame"], f["ms"], f["dxt"]) for f in linux["slow_frames"]] == [(450, 60.2, 0)]
    assert linux["pacing_spin"] == {"last_ms": 1.25, "most_ms": 2.5, "widened": 4, "sleep_past_ms": 0.75}
    assert linux["textures_made"] is None and linux["fence_waits"] is None
    assert windows["reports"][0]["present"] == {"shown": 590, "replaced": 10, "held": 25 + 3 + 1 + 1}
    assert windows["reports"][1]["present"] is None


def test_no_run(tmp_path):
    log = tmp_path / "empty.log"
    log.write_text("a log from before the first start\n", encoding="utf-8")
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        assert logsum.main(["logsum.py", str(log)]) == 0
    assert "No run in this log" in out.getvalue()


def test_named_counters_override_prose_and_keep_window_semantics(tmp_path):
    log = tmp_path / "last-run.log"
    log.write_text(
        "=== JSRF-PC b3 ===\n"
        "@I{pace frames=100 late=2 under14=0 normal=99 held19=1 held30=0 longer=0}   [PACE] new\n"
        "@I{renderer draws=500}   [GL] 1 draws, 0 triangles, 0 clears, 0 presents\n"
        "@I{audio voice_on=20}   [APU] new\n"
        "@I{lock_audio voice_on=24}   [LOCK] APU: snapshot\n"
        "@I{frozen_audio voice_on=25}   [FROZEN] APU: snapshot\n"
        "@I{pace frames=250 late=3 under14=0 normal=247 held19=2 held30=1 longer=0}   [PACE] new\n"
        "@I{renderer draws=800}   [GL] new\n"
        "@I{audio voice_on=26}   [APU] new\n"
        "@I{queue bytes=600000}   [NV2A] new\n"
        "@I{fence asleep=2 us=1250 max_us=980 spun=3}   [NV2A] new\n"
        "@I{timer passes=17} detail\n", encoding="utf-8")
    run, = logsum.parse(log)
    first, second = run["windows"]
    assert first["draws"] == 500
    assert second["frames"] == 150 and second["late"] == 1 and second["held"] == 2
    assert second["draws"] == 300 and second["voices"] == 6
    assert logsum.values(second)["kwords_per_frame"] == 1
    assert run["fence"] == [2, 1.25, .98, 3]
    assert logsum.run_json(run)["counters"][-1] == {"line": 12, "values": {"timer.passes": 17}}
