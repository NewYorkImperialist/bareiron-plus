#!/usr/bin/python3 -I
"""Decode the bareiron board's panic backtraces from serial.log.

server-alert.sh starts this in the background when it sees a crash. It finds
every panic block (Guru Meditation, abort(), assert, task watchdog, stack
overflow, brownout) written to serial.log since the last run, decodes the
backtraces, the PC/EXCVADDR registers and the task watchdog's task lines with
the local xtensa addr2line, and then:
  - writes crashes/<timestamp>.txt (decode + raw panic text + the serial lines before it)
  - appends a short decoded backtrace to alerts.log
  - shows a macOS notification naming the top app frame's function

Which firmware.elf: the panic (and the boot banner before it) prints the first
9 hex digits of the running ELF's SHA256; that is matched against
releases/*/firmware.elf, so an auto-rollback swap of CURRENT/PREVIOUS cannot
mislabel the crash. If no SHA is found or none matches, it uses CURRENT when
releases/FLASHED_AT is older than the crash window, else decodes against both
CURRENT and PREVIOUS and labels each.

Read-only on the board side: it never opens the serial port, flashes, or
talks to the network. Nothing leaves this Mac.

  /usr/bin/python3 -I crash-decode.py                  what server-alert.sh runs
  /usr/bin/python3 -I crash-decode.py --base DIR       use DIR/serial.log, DIR/alerts.log, DIR/crashes
  options: --releases DIR  --from OFFSET  --no-notify  --settle SECONDS  --stdout
"""
import argparse, fcntl, glob, hashlib, json, mmap, os, re, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLBIN = os.path.expanduser("~/.platformio/packages/toolchain-xtensa-esp-elf/bin")
ROM_ELF_DIR = os.path.expanduser("~/.platformio/packages/tool-esp-rom-elfs")
CONTEXT_LINES = 40
FIRST_RUN_LOOKBACK = 256 * 1024   # no state yet: only look at the last 256 KB
CRASH_WINDOW = 150                # server-alert runs every 120 s; slack for slow runs

START_RE = re.compile(
    r"Guru Meditation Error|abort\(\) was called|assert failed:|"
    r"task_wdt: Task watchdog got triggered|\*\*\*ERROR\*\*\* A stack overflow|"
    r"Stack smashing protect failure|CORRUPT HEAP|Brownout detector was triggered")
BOOT_RE = re.compile(r"^(ets [A-Z][a-z]{2} |rst:0x)")
BOOT_REASON_RE = re.compile(r"\[BOOT\] reset reason: (PANIC|TASK_WDT|INT_WDT|WDT|BROWNOUT|unknown)")
SHA_RE = re.compile(rb"ELF file SHA256:\s*([0-9a-fA-F]{6,64})")
ANSI_RE = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
REG_RE = re.compile(r"\b(PC|A0|EXCVADDR|EXCCAUSE)\s*:\s*0x([0-9a-fA-F]{8})\b")
CORE_DUMP_RE = re.compile(r"Core\s+(\d)\s+register dump")
WDT_CPU_HEAD_RE = re.compile(r"Print CPU (\d)")
WDT_TASK_RE = re.compile(r"task_wdt:\s+- (.+?) \(CPU ([0-9/]+)\)")
WDT_RUNNING_RE = re.compile(r"task_wdt: (CPU \d: .+)")
# Frames that belong to the panic/abort/watchdog machinery, skipped when
# naming "the" crashing function in the notification.
MACHINERY_RE = re.compile(
    r"^(panic_abort|esp_system_abort|abort|__assert_func|__assert|esp_panic_handler\w*|"
    r"panic_handler|panicHandler|xt_unhandled_exception|_xt_\w+|xt_highint\w*|"
    r"esp_backtrace_print\w*|task_wdt_isr|task_wdt_timeout_handling|esp_task_wdt_\w+|"
    r"vApplicationStackOverflowHook|__stack_chk_fail|_esp_error_check_failed\w*|"
    r"esp_int_wdt\w*|lock_acquire_generic|multi_heap_\w*assert\w*)$")


def is_code(a):
    return 0x40000000 <= a < 0x40070000 or 0x40070000 <= a < 0x400C2000 or 0x400C2000 <= a < 0x40C00000

def is_rom(a):
    return 0x40000000 <= a < 0x40070000

def short_path(p):
    for key in ("/components/", "/src/", "/include/", "/main/"):
        i = p.rfind(key)
        if i >= 0:
            return p[i + 1:]
    parts = p.split("/")
    return "/".join(parts[-2:]) if len(parts) > 1 else p


# ---------------------------------------------------------------- addr2line / nm
def tool(name):
    for cand in (os.path.join(TOOLBIN, "xtensa-esp32-elf-" + name),
                 *sorted(glob.glob(os.path.expanduser(
                     "~/.platformio/packages/toolchain-xtensa-esp32*/bin/xtensa-esp32-elf-" + name)))):
        if os.access(cand, os.X_OK):
            return cand
    return None

def rom_elf(chip_rev3):
    names = ["esp32_rev300_rom.elf", "esp32_rev0_rom.elf"] if chip_rev3 else ["esp32_rev0_rom.elf", "esp32_rev300_rom.elf"]
    for n in names:
        p = os.path.join(ROM_ELF_DIR, n)
        if os.path.exists(p):
            return p
    return None

def addr2line(elf, addrs):
    """{addr: [(func, 'file:line'), ...inlined-by...]}"""
    out = {}
    exe = tool("addr2line")
    if not exe or not elf or not os.path.exists(elf) or not addrs:
        return out
    addrs = sorted(set(addrs))
    try:
        r = subprocess.run([exe, "-pfiaC", "-e", elf] + ["0x%08x" % a for a in addrs],
                           capture_output=True, text=True, timeout=60, errors="replace")
    except Exception:
        return out
    cur = None
    for line in r.stdout.splitlines():
        m = re.match(r"^0x([0-9a-f]+): (.*)$", line)
        if m:
            cur = int(m.group(1), 16)
            out[cur] = [split_frame(m.group(2))]
        elif cur is not None and "(inlined by)" in line:
            out[cur].append(split_frame(line.split("(inlined by)", 1)[1].strip()))
    return out

def split_frame(s):
    # "func at /path/file.c:123 (discriminator 1)"  or  "?? ??:0"
    s = re.sub(r" \(discriminator \d+\)$", "", s.strip())
    if " at " in s:
        fn, loc = s.rsplit(" at ", 1)
    else:
        fn, _, loc = s.partition(" ")
    if loc in ("??:0", "??:?"):
        loc = "?"
    elif loc != "?":
        loc = short_path(loc)
    return fn.strip(), loc

_NM = {}
def nm_symbols(elf):
    if elf in _NM:
        return _NM[elf]
    syms = []
    exe = tool("nm")
    if exe and os.path.exists(elf):
        try:
            r = subprocess.run([exe, "-S", "-C", "--defined-only", elf], capture_output=True,
                               text=True, timeout=60, errors="replace")
            for line in r.stdout.splitlines():
                p = line.split(None, 3)
                if len(p) == 4:
                    try:
                        syms.append((int(p[0], 16), int(p[1], 16), p[2], p[3]))
                    except ValueError:
                        pass
        except Exception:
            pass
    syms.sort()
    _NM[elf] = syms
    return syms

def data_symbol(elf, addr):
    best = None
    for a, size, _t, name in nm_symbols(elf):
        if a <= addr < a + max(size, 1):
            best = (name, addr - a, size)
        elif a > addr:
            break
    return best


# ---------------------------------------------------------------- release choice
def sha_of(path, cache):
    try:
        st = os.stat(path)
    except OSError:
        return None
    key = "%s:%d:%d" % (path, st.st_size, int(st.st_mtime))
    if key not in cache:
        h = hashlib.sha256()
        with open(path, "rb") as f:
            for chunk in iter(lambda: f.read(1 << 20), b""):
                h.update(chunk)
        cache[key] = h.hexdigest()
    return cache[key]

def read1(path):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return ""

def match_release(prefix, rel_dir, cur, prev, cache):
    prefix = prefix.lower()
    order = [cur, prev] + sorted(os.path.basename(os.path.dirname(p))
                                for p in glob.glob(os.path.join(rel_dir, "*", "firmware.elf")))
    seen = set()
    for name in order:
        if not name or name in seen:
            continue
        seen.add(name)
        s = sha_of(os.path.join(rel_dir, name, "firmware.elf"), cache)
        if s and s.startswith(prefix):
            return name
    return None

def choose_releases(sha, rel_dir, cur, prev, flashed, started, cache):
    """[(release, label)] to decode against, most likely first."""
    def role(n):
        return " = CURRENT" if n == cur else " = PREVIOUS" if n == prev else " (neither CURRENT nor PREVIOUS)"
    note = ""
    if sha:
        name = match_release(sha, rel_dir, cur, prev, cache)
        if name:
            return [(name, "ELF SHA256 %s matches %s%s" % (sha, name, role(name)))]
        note = "ELF SHA256 %s matches no release folder (dev build?); " % sha
    else:
        note = "no ELF SHA256 in serial.log; "
    if not prev or flashed < started - CRASH_WINDOW:
        return [(cur, note + "using CURRENT (flashed %s, before this crash window)" % fmt_time(flashed))]
    return [(prev, note + "flashed %s, inside this crash window (auto-rollback swap?): "
                   "PREVIOUS %s was running before that flash" % (fmt_time(flashed), prev)),
            (cur, note + "CURRENT %s, if the crash came after the flash" % cur)]

def fmt_time(t):
    return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(t)) if t else "never"


# ---------------------------------------------------------------- parsing
def load_lines(mm, ctx_start, end):
    """Lines (text, byte offset) from ctx_start..end; binary-safe."""
    raw = mm[ctx_start:end]
    lines, off = [], ctx_start
    for chunk in raw.split(b"\n"):
        txt = chunk.decode("latin-1").replace("\x00", "").replace("\r", "")
        txt = ANSI_RE.sub("", txt)
        txt = "".join(ch if ch >= " " or ch == "\t" else "?" for ch in txt)
        lines.append((txt, off))
        off += len(chunk) + 1
    if lines and lines[-1][0] == "" and lines[-1][1] >= end:
        lines.pop()
    return lines

INTERESTING_RE = re.compile(r"Backtrace:|register dump|^\s*(PC|A\d+|SAR|EXC|LBEG|LEND|LCOUNT|PS)\s*:|"
                            r"task_wdt|ELF file SHA256|Rebooting|CORRUPTED|CONTINUES|abort\(\)|assert|"
                            r"Guru Meditation|Brownout|stack overflow|CORRUPT HEAP|Stack smashing")

def find_blocks(lines, first_idx):
    blocks, i = [], first_idx
    while i < len(lines):
        if not START_RE.search(lines[i][0]):
            i += 1
            continue
        j, rebooted = i + 1, False
        while j < len(lines) and j < i + 150:
            t = lines[j][0]
            if BOOT_RE.match(t):
                rebooted = True
                break
            if "Rebooting..." in t:
                j += 1
                rebooted = True
                break
            if START_RE.search(t) and not (
                    "abort() was called" in t and
                    any("task_wdt: Aborting" in lines[k][0] for k in range(max(i, j - 5), j))):
                break      # a separate incident starts here (a task watchdog's own abort stays)
            j += 1
        if not rebooted:   # e.g. a task watchdog warning: trim the normal log after it
            last = i
            for k in range(i, j):
                if INTERESTING_RE.search(lines[k][0]):
                    last = k
            j = min(j, last + 2)
        blocks.append((i, j))
        i = j
    return blocks

def parse_backtrace(line):
    rest = line.split("Backtrace:", 1)[1]
    frames, problems = [], []
    pos = 0
    for m in re.finditer(r"0x([0-9a-fA-F]+)(?::0x([0-9a-fA-F]*))?", rest):
        gap = rest[pos:m.start()].strip()
        if gap and not gap.startswith("|<-"):
            problems.append("garbage %r before frame %d" % (gap[:20], len(frames)))
        pos = m.end()
        pc_s, sp_s = m.group(1), m.group(2)
        after = rest[m.end():m.end() + 1]
        glued = after not in ("", " ", "\t", "|")
        f = {"pc_text": m.group(0), "pc": None, "sp": None, "note": ""}
        if len(pc_s) != 8 or (sp_s is None and after == ":"):
            f["note"] = "truncated PC, not decoded"
        elif glued and sp_s is None:
            f["note"] = "PC glued to other text, not decoded"
        else:
            f["pc"] = int(pc_s, 16)
            if sp_s is None:
                f["note"] = "no SP (truncated)"
            elif len(sp_s) != 8 or glued:
                f["note"] = "SP truncated"
            else:
                f["sp"] = int(sp_s, 16)
            if f["pc"] is not None and not is_code(f["pc"]):
                f["note"] = (f["note"] + "; " if f["note"] else "") + "not a code address"
        frames.append(f)
    tail = rest[pos:].strip()
    end = "CORRUPTED" if "CORRUPTED" in rest else "CONTINUES" if "CONTINUES" in rest else ""
    if tail and not tail.startswith("|<-"):
        problems.append("line ends with %r" % tail[:30])
    if not end and not frames:
        problems.append("no frames")
    return frames, end, problems

def analyse_block(lines, bi, bj):
    text = [lines[k][0] for k in range(bi, bj)]
    head = text[0]
    info = {"kind": "", "core": None, "regs": [], "backtraces": [], "wdt_tasks": [],
            "wdt_running": [], "abort_pc": None, "extra": [], "sha": None}
    m = re.search(r"Guru Meditation Error: Core\s+(\d) panic'ed \(([^)]*)\)", head)
    if m:
        info["core"], info["kind"] = int(m.group(1)), m.group(2)
    elif "abort() was called" in head:
        info["kind"] = "abort()"
    elif "assert failed" in head:
        info["kind"] = "assert failed"
    elif "task_wdt" in head:
        info["kind"] = "Task watchdog"
    elif "stack overflow" in head:
        info["kind"] = "Stack overflow"
    elif "Brownout" in head:
        info["kind"] = "Brownout"
    else:
        info["kind"] = head.strip()[:60]
    label, unlabeled = None, 0
    regs_core = None
    for t in text:
        m = re.search(r"abort\(\) was called at PC 0x([0-9a-fA-F]{8}) on core (\d)", t)
        if m:
            info["abort_pc"] = int(m.group(1), 16)
            if info["core"] is None:
                info["core"] = int(m.group(2))
            if info["kind"] != "abort()":
                info["extra"].append(t.strip())
        if "assert failed:" in t or "***ERROR***" in t or "Stack canary" in t or "CORRUPT HEAP" in t:
            info["extra"].append(t.strip())
        m = CORE_DUMP_RE.search(t)
        if m:
            label = "Core %s" % m.group(1)
            regs_core = int(m.group(1))
        m = WDT_CPU_HEAD_RE.search(t)
        if m:
            label = "CPU %s%s" % (m.group(1), " (current core)" if "current core" in t else "")
        for m in REG_RE.finditer(t):
            info["regs"].append((regs_core, m.group(1), int(m.group(2), 16)))
        m = WDT_TASK_RE.search(t)
        if m:
            info["wdt_tasks"].append((m.group(1), m.group(2)))
        m = WDT_RUNNING_RE.search(t)
        if m:
            info["wdt_running"].append(m.group(1).strip())
        ms = SHA_RE.search(t.encode("latin-1", "replace"))
        if ms:
            info["sha"] = ms.group(1).decode()
        if "Backtrace:" in t:
            if label is None:
                label = "panicking core" if unlabeled == 0 else "other core"
                if info["core"] is not None:
                    label += " %d" % (info["core"] if unlabeled == 0 else 1 - info["core"])
                unlabeled += 1
            frames, end, problems = parse_backtrace(t)
            info["backtraces"].append({"label": label, "frames": frames, "end": end,
                                       "problems": problems, "raw": t.strip()})
            label = None
    return info

def primary_backtrace(info):
    bts = info["backtraces"]
    if not bts:
        return None
    if info["kind"] == "Task watchdog":
        cpus = [c for _n, c in info["wdt_tasks"] if c in ("0", "1")]
        for c in cpus:
            for bt in bts:
                if bt["label"].startswith("CPU %s" % c):
                    return bt
    return bts[0]


# ---------------------------------------------------------------- report
def decode_info(info, elf, rom):
    """Collect every code address; resolve with addr2line in one batch per ELF."""
    addrs = set()
    for bt in info["backtraces"]:
        addrs.update(f["pc"] for f in bt["frames"] if f["pc"] is not None and is_code(f["pc"]))
    for _c, name, val in info["regs"]:
        if name == "PC" and is_code(val):
            addrs.add(val)
        if name == "A0":
            addrs.add((val & 0x3FFFFFFF) | 0x40000000)
        if name == "EXCVADDR" and is_code(val):
            addrs.add(val)
    if info["abort_pc"] and is_code(info["abort_pc"]):
        addrs.add(info["abort_pc"])
    app = addr2line(elf, [a for a in addrs if not is_rom(a)])
    romd = addr2line(rom, [a for a in addrs if is_rom(a)]) if rom else {}
    app.update(romd)
    return app

def fmt_loc(res, a):
    r = res.get(a)
    if not r:
        return "??", "?", []
    fn, loc = r[0]
    return fn, loc, r[1:]

def describe_data_addr(a, elf):
    if a < 0x1000:
        return "NULL pointer + 0x%x" % a
    region = ("DRAM" if 0x3FF00000 <= a < 0x40000000 else
              "flash rodata" if 0x3F400000 <= a < 0x3F800000 else
              "PSRAM range (no PSRAM on this board)" if 0x3F800000 <= a < 0x3FC00000 else
              "code" if is_code(a) else None)
    if region is None:
        return "not a valid ESP32 address (wild/garbage pointer)"
    if region in ("DRAM", "flash rodata"):
        s = data_symbol(elf, a)
        if s:
            return "%s, inside %s+0x%x (size %d)" % (region, s[0], s[1], s[2])
    return region

def render(info, rel_choices, rel_dir, rom, block_lines, before_lines, span):
    """-> (report text, summary line, short frames list, top function)"""
    out = []
    pbt = primary_backtrace(info)
    top_fn, top_loc, summary_frames = None, None, []
    first_res = None
    for n, (rel, why) in enumerate(rel_choices):
        elf = os.path.join(rel_dir, rel, "firmware.elf") if rel else ""
        res = decode_info(info, elf, rom) if os.path.exists(elf) else {}
        out.append("")
        out.append("=" * 72)
        out.append("Decoded against %s%s" % (rel or "(no release)", "" if os.path.exists(elf) else "  [firmware.elf MISSING]"))
        out.append("  why: " + why)
        out.append("=" * 72)
        regs = info["regs"]
        if regs or info["abort_pc"]:
            out.append("Registers:")
            if info["abort_pc"]:
                fn, loc, _ = fmt_loc(res, info["abort_pc"])
                out.append("  abort() called at 0x%08x  %s  %s" % (info["abort_pc"], fn, loc))
            for core, name, val in regs:
                c = "" if core is None else "core %d " % core
                if name in ("EXCVADDR", "EXCCAUSE") and core is not None and info["core"] is not None \
                        and core != info["core"]:
                    continue   # only meaningful on the core that faulted
                if name == "PC":
                    fn, loc, inl = fmt_loc(res, val) if is_code(val) else ("(not a code address)", "", [])
                    out.append("  %sPC       0x%08x  %s  %s" % (c, val, fn, loc))
                elif name == "A0":
                    a = (val & 0x3FFFFFFF) | 0x40000000
                    fn, loc, _ = fmt_loc(res, a)
                    out.append("  %sA0       0x%08x  return to %s  %s" % (c, val, fn, loc))
                elif name == "EXCVADDR":
                    out.append("  %sEXCVADDR 0x%08x  %s" % (c, val, describe_data_addr(val, elf) if elf else ""))
                elif name == "EXCCAUSE":
                    out.append("  %sEXCCAUSE 0x%08x" % (c, val))
        if info["wdt_tasks"] or info["wdt_running"]:
            out.append("Task watchdog:")
            for name, cpu in info["wdt_tasks"]:
                out.append("  did not reset the watchdog: %s (CPU %s)" % (name, cpu))
            for r in info["wdt_running"]:
                out.append("  running: %s" % r)
        for bt in info["backtraces"]:
            mark = "  <- primary" if bt is pbt else ""
            out.append("Backtrace (%s):%s" % (bt["label"], mark))
            for k, f in enumerate(bt["frames"]):
                if f["pc"] is None or not is_code(f["pc"]):
                    out.append("  #%-2d %-12s  [%s]" % (k, f["pc_text"].split(":")[0], f["note"]))
                    continue
                fn, loc, inl = fmt_loc(res, f["pc"])
                note = "  [%s]" % f["note"] if f["note"] else ""
                out.append("  #%-2d 0x%08x  %s  %s%s" % (k, f["pc"], fn, loc, note))
                for ifn, iloc in inl:
                    out.append("        (inlined by) %s  %s" % (ifn, iloc))
            if bt["end"]:
                out.append("  [backtrace ends: %s]" % bt["end"])
            for p in bt["problems"]:
                out.append("  [damaged: %s]" % p)
        if not info["backtraces"]:
            out.append("No Backtrace line in this panic block (truncated or a reset without one).")
        if n == 0:
            first_res = res
    # Top frame from the most likely release
    res = first_res or {}
    if pbt:
        frames = [f for f in pbt["frames"] if f["pc"] is not None and is_code(f["pc"])]
        resolved = [(f["pc"],) + fmt_loc(res, f["pc"])[:2] for f in frames]
        for pc, fn, loc in resolved:
            if fn != "??" and not MACHINERY_RE.match(fn):
                top_fn, top_loc = fn, loc
                break
        if top_fn is None and resolved:
            top_fn, top_loc = resolved[0][1], resolved[0][2]
        summary_frames = ["#%d 0x%08x %s %s" % (k, pc, fn, loc) for k, (pc, fn, loc) in enumerate(resolved[:8])]
    if top_fn is None:
        for core, name, val in info["regs"]:
            if name == "PC" and is_code(val):
                top_fn, top_loc = fmt_loc(res, val)[:2]
                break
    head = []
    head.append("bareiron crash, decoded %s" % time.strftime("%Y-%m-%d %H:%M:%S"))
    head.append("Kind:      %s%s" % (info["kind"], "" if info["core"] is None else " (core %d)" % info["core"]))
    for e in info["extra"]:
        head.append("Message:   %s" % e)
    head.append("Firmware:  %s" % "; ".join("%s" % r for r, _ in rel_choices))
    head.append("Top frame: %s  %s  (first frame outside the panic/abort/watchdog handlers)" % (top_fn or "?", top_loc or ""))
    if pbt:
        lit = next((f for f in pbt["frames"] if f["pc"] is not None and is_code(f["pc"])), None)
        if lit:
            fn, loc, _ = fmt_loc(res, lit["pc"])
            head.append("Frame #0:  %s  %s" % (fn, loc))
    head.append("serial.log bytes %d..%d" % span)
    body = head + out
    body += ["", "=" * 72, "Raw panic text", "=" * 72] + block_lines
    body += ["", "=" * 72, "%d serial lines before the panic" % len(before_lines), "=" * 72] + before_lines
    relname = rel_choices[0][0] if rel_choices else "?"
    where = (" (%s)" % top_loc) if top_loc and top_loc != "?" else ""
    summary = "%s in %s%s [%s%s]" % (info["kind"], top_fn or "?", where, relname,
                                      "?" if len(rel_choices) > 1 else "")
    return "\n".join(body) + "\n", summary, summary_frames, top_fn


def notify(text, title):
    try:
        subprocess.run(["/usr/bin/osascript", "-e", "on run argv",
                        "-e", "display notification (item 1 of argv) with title (item 2 of argv)",
                        "-e", "end run", text, title],
                       capture_output=True, timeout=20)
    except Exception:
        pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", default=HERE)
    ap.add_argument("--releases")
    ap.add_argument("--from", dest="start", type=int)
    ap.add_argument("--no-notify", action="store_true")
    ap.add_argument("--settle", type=float, default=3.0, help="seconds to wait for the panic dump to finish printing")
    ap.add_argument("--stdout", action="store_true", help="also print the reports")
    a = ap.parse_args()
    started = time.time()
    base = os.path.abspath(a.base)
    rel_dir = os.path.abspath(a.releases or os.path.join(base, "releases"))
    serial = os.path.join(base, "serial.log")
    alerts = os.path.join(base, "alerts.log")
    crashes = os.path.join(base, "crashes")
    state_path = os.path.join(base, ".crashdec-state")
    os.makedirs(crashes, exist_ok=True)

    lockf = open(os.path.join(crashes, ".lock"), "w")
    fcntl.flock(lockf, fcntl.LOCK_EX)
    if a.settle > 0:
        time.sleep(a.settle)

    try:
        size = os.path.getsize(serial)
    except OSError:
        return 0
    if a.start is not None:
        start = a.start
    else:
        try:
            start = int(read1(state_path) or -1)
        except ValueError:
            start = -1
        if not 0 <= start <= size:
            start = max(0, size - FIRST_RUN_LOOKBACK)
    start = max(0, min(start, size))

    cur, prev = read1(os.path.join(rel_dir, "CURRENT")), read1(os.path.join(rel_dir, "PREVIOUS"))
    try:
        flashed = int(read1(os.path.join(rel_dir, "FLASHED_AT")) or 0)
    except ValueError:
        flashed = 0
    cache_path = os.path.join(crashes, ".elf-sha-cache.json")
    try:
        with open(cache_path) as f:
            cache = json.load(f)
    except Exception:
        cache = {}

    reports = []
    with open(serial, "rb") as fh:
        mm = mmap.mmap(fh.fileno(), size, access=mmap.ACCESS_READ) if size else b""
        ctx_start = max(0, start - 64 * 1024)
        # begin context on a line boundary
        if ctx_start:
            nl = mm.find(b"\n", ctx_start, start) if start > ctx_start else -1
            ctx_start = nl + 1 if nl >= 0 else start
        lines = load_lines(mm, ctx_start, size)
        first_idx = next((k for k, (_t, off) in enumerate(lines) if off >= start), len(lines))
        blocks = find_blocks(lines, first_idx)
        chip_rev3 = mm.rfind(b"chip revision: v3") >= 0 if size else True
        rom = rom_elf(chip_rev3)
        boot_reasons = [m.group(1) for t, off in lines[first_idx:] for m in [BOOT_REASON_RE.search(t)] if m]
        for bi, bj in blocks[-5:]:
            info = analyse_block(lines, bi, bj)
            boff = lines[bi][1]
            sha = info["sha"]
            if not sha:   # boot banner of the firmware that was running
                k = mm.rfind(b"ELF file SHA256:", 0, boff)
                if k >= 0:
                    m = SHA_RE.match(bytes(mm[k:k + 100]))
                    sha = m.group(1).decode() if m else None
            choices = choose_releases(sha, rel_dir, cur, prev, flashed, started, cache)
            before = [t for t, _ in lines[max(0, bi - CONTEXT_LINES):bi]]
            raw = [t for t, _ in lines[bi:bj]]
            end_off = lines[bj][1] if bj < len(lines) else size
            reports.append(render(info, choices, rel_dir, rom, raw, before, (boff, end_off)))
        if size:
            mm.close()
    try:
        with open(cache_path, "w") as f:
            json.dump(cache, f)
    except OSError:
        pass

    stamp = time.strftime("%Y%m%d-%H%M%S")
    now_s = time.strftime("%F %T")
    with open(alerts, "a") as al:
        if not reports:
            reason = boot_reasons[-1] if boot_reasons else "none seen"
            al.write("%s crash-decode: no new panic text in serial.log since the last decode "
                     "(reset reason: %s; brownout/WDT resets often print none)\n" % (now_s, reason))
        for n, (text, summary, frames, top_fn) in enumerate(reports):
            k = n + 1
            name = stamp + ("" if k == 1 else "-%d" % k) + ".txt"
            while os.path.exists(os.path.join(crashes, name)):
                k += 1
                name = "%s-%d.txt" % (stamp, k)
            path = os.path.join(crashes, name)
            with open(path, "w") as f:
                f.write(text)
            al.write("%s crash-decode: %s -> crashes/%s\n" % (now_s, summary, name))
            for fr in frames:
                al.write("    %s\n" % fr)
            if a.stdout:
                sys.stdout.write("----- crashes/%s\n%s" % (name, text))
    if reports and not a.no_notify:
        notify(reports[-1][1] if len(reports) == 1 else "%s (+%d more)" % (reports[-1][1], len(reports) - 1),
               "bareiron: crash decoded")
    if a.start is None:
        with open(state_path, "w") as f:
            f.write("%d\n" % size)
    return 0


if __name__ == "__main__":
    sys.exit(main())
