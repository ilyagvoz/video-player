#!/usr/bin/env python3
"""The PC check's Explorer step reads the app's timing log right (run by ctest).

packaging/windows/explorer-open-check.ps1 (a step of the ready-made PC
check) opens five selected video files with Windows' own Open, as File
Explorer does for a selection, and decides from the app's timing log
(VP_STARTUP_LOG) whether they became one list in name order, or, if not,
how far apart the copies of the app started. That decision is C# inside
the script (class VideoPlayerCheck.TraceReading), so this test takes the
script's own C# text, compiles it, and runs the reader on:
  - made-up logs: one list in order (PASS); the selection split in two
    (FAIL, naming both parts and the copies' spacing); two windows; the
    wrong order; one copy only; not finished yet (no verdict); the lines
    of pull request #205's file opened ahead, which must not count as
    played; Windows line ends and paths;
  - real logs, recorded from the real app (tests/packaging/data/
    explorer-open/*.log, made with --record below): five copies started
    together on Linux (one list) and 450 ms apart (two parts), and what
    Wine's shell did (see that folder's README.md).
And it runs the script's own choice of which copies of the player are the
check's (ProcessWatch.Own: counted, and closed at the end): a player
someone opens meanwhile on another file is neither, also when the shell
started the check's copies from another process, and a split selection
still fails then. Before a copy's window counts and before it is closed
(ProcessWatch.StillOwnNow), it must still be the check's: the very process
the watch saw start, or a later copy of the check's that Windows gave the
id of one that quit, whose command line, read again, names a file in the
check's own folder; a player on another file never is, also on a reused id.
Each copy is held open (its process handle) from before that check through
its close (ProcessWatch.WindowedOwn and CloseOwn), so Windows can't give its
id to the person's own player in between: run here on a stand-in for
Windows' processes where a copy can quit before any step, and the person's
player then opens; a text check holds the real process to its handle.
It also checks that the script is plain ASCII and that its C# is C# 5
(Windows PowerShell 5.1 compiles Add-Type with the .NET Framework's C# 5
compiler), and, where PowerShell 7 is installed (GitHub's Linux runners
have it), that PowerShell parses the script without an error.

The compiler: Mono's mcs (-langversion:5) where it is installed, else
PowerShell 7's Add-Type. With neither, the test is skipped (exit 77),
except on CI (CI=true), where that fails.

  --app <VideoPlayer>   also start the real app (Linux, a display needed)
                        five times, 0 ms and 450 ms apart, and read those
                        logs (about 25 s).
  --record <folder>     with --app: keep those logs there, as fixtures.

Usage: explorer_open_test.py [--app <path> [--record <folder>]]
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import uuid

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
SCRIPT = os.path.join(REPO, "packaging", "windows", "explorer-open-check.ps1")
FIXTURES = os.path.join(HERE, "data", "explorer-open")
CLIP = os.path.join(REPO, "tests", "data", "h264_640x360.mp4")
NAMES = ["Part 1.mp4", "Part 2.mp4", "Part 3.mp4", "Part 10.mp4", "Part 20.mp4"]

FAILURES = []


def expect(name, ok, detail=""):
    print("%s %s%s" % ("ok:  " if ok else "FAIL:", name, (" -- " + detail) if detail and not ok else ""))
    if not ok:
        FAILURES.append(name)


# The harness: one line per case file, "verdict<TAB>detail<TAB>awaited<TAB>played".
# A case file: line 1 the names in order, "|" between; line 2 the copies'
# start times as Windows recorded them ("-": none); then the log.
HARNESS = r"""
namespace VideoPlayerCheckTest {
public static class Harness {
    public static int Main(string[] args) {
        if (args.Length > 0 && args[0] == "--own") return Own(args);
        if (args.Length > 0 && args[0] == "--same") return Same(args);
        if (args.Length > 0 && args[0] == "--still") return Still(args);
        if (args.Length > 0 && args[0] == "--names") return Names(args);
        if (args.Length > 0 && args[0] == "--close") return Close(args);
        foreach (string file in args) {
            string[] all = System.IO.File.ReadAllLines(file);
            string[] names = all[0].Split('|');
            double[] created = null;
            if (all[1] != "-") {
                string[] parts = all[1].Split(',');
                created = new double[parts.Length];
                for (int i = 0; i < parts.Length; i++)
                    created[i] = double.Parse(parts[i], System.Globalization.CultureInfo.InvariantCulture);
            }
            string[] log = new string[all.Length - 2];
            System.Array.Copy(all, 2, log, 0, log.Length);
            VideoPlayerCheck.TraceReading r = VideoPlayerCheck.TraceReading.Read(log, names, created);
            System.Console.WriteLine(r.Verdict + "\t" + r.Detail + "\t" + r.Awaited + "\t" + string.Join("|", r.Played.ToArray()));
        }
        return 0;
    }

    // Which copies are the check's. A case file: line 1 the check's own
    // process id; line 2 its folders, "|" between; then one line a process,
    // "id<TAB>start ms<TAB>parent<TAB>command line" (as the watch notes it
    // when it starts), or "live<TAB>id<TAB>command line" (read again before
    // closing); then, after a line "---", the names in order ("|" between)
    // and the app's log, read with the start times of the copies it kept.
    // Out: "kept ids<TAB>their start offsets<TAB>verdict<TAB>detail".
    static int Own(string[] args) {
        for (int a = 1; a < args.Length; a++) {
            string[] all = System.IO.File.ReadAllLines(args[a]);
            int self = int.Parse(all[0]);
            string[] folders = all[1].Split('|');
            VideoPlayerCheck.ProcessWatch w = new VideoPlayerCheck.ProcessWatch("vp-check-test-no-such-process");
            w.Stop();
            System.DateTime t0 = new System.DateTime(2026, 12, 10, 12, 0, 0);
            int i = 2;
            for (; i < all.Length && all[i] != "---"; i++) {
                string[] f = all[i].Split('\t');
                if (f[0] == "live") { w.NoteCommandLine(int.Parse(f[1]), f[2]); continue; }
                w.Record(int.Parse(f[0]), t0.AddMilliseconds(double.Parse(f[1], System.Globalization.CultureInfo.InvariantCulture)),
                         int.Parse(f[2]), null, f[3].Length == 0 ? null : f[3]);
            }
            int[] own = w.Own(self, folders);
            double[] offsets = own.Length > 0 ? w.StartOffsetsOf(own) : new double[0];
            string verdict = "-", detail = "-";
            if (i + 1 < all.Length) {   // "---", then the names and the log
                string[] names = all[i + 1].Split('|');
                string[] log = new string[all.Length - i - 2];
                System.Array.Copy(all, i + 2, log, 0, log.Length);
                VideoPlayerCheck.TraceReading r = VideoPlayerCheck.TraceReading.Read(log, names, offsets);
                verdict = r.Verdict; detail = r.Detail;
            }
            string[] ids = new string[own.Length], ms = new string[own.Length];
            for (int k = 0; k < own.Length; k++) {
                ids[k] = own[k].ToString();
                ms[k] = offsets[k].ToString("0", System.Globalization.CultureInfo.InvariantCulture);
            }
            System.Console.WriteLine(string.Join(",", ids) + "\t" + string.Join(",", ms) + "\t" + verdict + "\t" + detail);
        }
        return 0;
    }

    // Whether the process running now with an id is the one the watch saw
    // start. A case file: one line a process, "id<TAB>start ms as the watch
    // noted it ('-': never seen; 'before': there before the watch)<TAB>start
    // ms of the one running now". Out: one line a case, "yes" or "no" each, ",".
    static int Same(string[] args) {
        for (int a = 1; a < args.Length; a++) {
            VideoPlayerCheck.ProcessWatch w = new VideoPlayerCheck.ProcessWatch("vp-check-test-no-such-process");
            w.Stop();
            System.DateTime t0 = new System.DateTime(2026, 12, 10, 12, 0, 0);
            System.Collections.Generic.List<string> got = new System.Collections.Generic.List<string>();
            foreach (string line in System.IO.File.ReadAllLines(args[a])) {
                string[] f = line.Split('\t');
                int id = int.Parse(f[0]);
                if (f[1] == "before") w.Record(id, System.DateTime.MinValue, 1, null, null);
                else if (f[1] != "-") w.Record(id, t0.AddMilliseconds(double.Parse(f[1], System.Globalization.CultureInfo.InvariantCulture)), 1, null, null);
                got.Add(w.SameStart(id, t0.AddMilliseconds(double.Parse(f[2], System.Globalization.CultureInfo.InvariantCulture))) ? "yes" : "no");
            }
            System.Console.WriteLine(string.Join(",", got.ToArray()));
        }
        return 0;
    }

    // Whether the process running now with an id is still one of the check's
    // copies (to count its window, and to close it). A case file: line 1 the
    // check's folders, "|" between; then one line a process, "id<TAB>start ms
    // as the watch noted it ('-': never seen; 'before': there before the
    // watch)<TAB>start ms of the one running now<TAB>its command line now
    // ('-': unreadable)". The command line is only given for that very start,
    // as Windows reads it through one handle. Out: one line a case, "yes" or "no" each, ",".
    static int Still(string[] args) {
        for (int a = 1; a < args.Length; a++) {
            string[] all = System.IO.File.ReadAllLines(args[a]);
            string[] folders = all[0].Split('|');
            VideoPlayerCheck.ProcessWatch w = new VideoPlayerCheck.ProcessWatch("vp-check-test-no-such-process");
            w.Stop();
            System.DateTime t0 = new System.DateTime(2026, 12, 10, 12, 0, 0);
            System.Collections.Generic.Dictionary<int, string> lines = new System.Collections.Generic.Dictionary<int, string>();
            System.Collections.Generic.Dictionary<int, System.DateTime> starts = new System.Collections.Generic.Dictionary<int, System.DateTime>();
            w.CommandLineReader = delegate(int pid, System.DateTime start) {
                string c; System.DateTime s;
                return lines.TryGetValue(pid, out c) && starts.TryGetValue(pid, out s) && s == start ? c : null;
            };
            System.Collections.Generic.List<string> got = new System.Collections.Generic.List<string>();
            for (int i = 1; i < all.Length; i++) {
                string[] f = all[i].Split('\t');
                int id = int.Parse(f[0]);
                if (f[1] == "before") w.Record(id, System.DateTime.MinValue, 1, null, null);
                else if (f[1] != "-") w.Record(id, t0.AddMilliseconds(double.Parse(f[1], System.Globalization.CultureInfo.InvariantCulture)), 1, null, null);
                System.DateTime now = t0.AddMilliseconds(double.Parse(f[2], System.Globalization.CultureInfo.InvariantCulture));
                starts[id] = now;
                lines[id] = f[3] == "-" ? null : f[3];
                got.Add(w.StillOwnNow(id, now, folders) ? "yes" : "no");
            }
            System.Console.WriteLine(string.Join(",", got.ToArray()));
        }
        return 0;
    }

    // Counting the windows of the check's own copies, and closing them, on a
    // stand-in for Windows' processes (FakeOs) whose copies can quit between
    // any two steps, leaving their id to the person's own player. A case
    // file: line 1 the check's folders, "|" between; line 2 the app's path;
    // line 3 "close" or "windowed"; line 4 the ids handed over, ","; then one
    // line a process: "id<TAB>start ms as the watch noted it ('-': never
    // seen; 'before': there before the watch)<TAB>start ms of the one running
    // now<TAB>path ('-': unreadable)<TAB>command line ('-': none)<TAB>window
    // 1/0<TAB>closes when asked<TAB>holding it is denied 1/0<TAB>name";
    // "player<TAB>start ms<TAB>path<TAB>command line<TAB>window 1/0<TAB>closes
    // when asked<TAB>name": the person's own player, which opens when a
    // copy quits and gets its id if nobody holds it; "quit<TAB><step> <id>":
    // the copy with that id quits just before that step on it (open, hold,
    // start, path, cmdline, window, close, wait, kill, release). "Closes when
    // asked": 1 at once, 0 never, "after N": N ms after it is asked (as the
    // player saves its window size first), so it quits within a wait of N ms
    // or more, and a shorter wait ends it.
    // Out: "closed=N killed=N" or "windows=N"<TAB>"name:what it got" for
    // each process, ";"<TAB>"holds=N" (holds not let go at the end).
    static int Close(string[] args) {
        for (int a = 1; a < args.Length; a++) {
            string[] all = System.IO.File.ReadAllLines(args[a]);
            string[] folders = all[0].Split('|');
            string app = all[1];
            string mode = all[2];
            System.Collections.Generic.List<int> ids = new System.Collections.Generic.List<int>();
            foreach (string s in all[3].Split(',')) if (s.Length > 0) ids.Add(int.Parse(s));
            VideoPlayerCheck.ProcessWatch w = new VideoPlayerCheck.ProcessWatch("vp-check-test-no-such-process");
            w.Stop();
            System.DateTime t0 = new System.DateTime(2026, 12, 10, 12, 0, 0);
            FakeOs os = new FakeOs();
            System.Collections.Generic.List<FakeProc> procs = new System.Collections.Generic.List<FakeProc>();
            for (int i = 4; i < all.Length; i++) {
                if (all[i].Length == 0) continue;
                string[] f = all[i].Split('\t');
                if (f[0] == "quit") { os.QuitAt = f[1]; continue; }
                FakeProc p = new FakeProc();
                if (f[0] == "player") {
                    p.Start = t0.AddMilliseconds(double.Parse(f[1], System.Globalization.CultureInfo.InvariantCulture));
                    p.Path = f[2] == "-" ? null : f[2];
                    p.CommandLine = f[3] == "-" ? null : f[3];
                    p.Window = f[4] == "1"; p.Closes(f[5]); p.Name = f[6];
                    os.Next = p;
                } else {
                    int id = int.Parse(f[0]);
                    if (f[1] == "before") w.Record(id, System.DateTime.MinValue, 1, null, null);
                    else if (f[1] != "-") w.Record(id, t0.AddMilliseconds(double.Parse(f[1], System.Globalization.CultureInfo.InvariantCulture)), 1, null, null);
                    p.Start = t0.AddMilliseconds(double.Parse(f[2], System.Globalization.CultureInfo.InvariantCulture));
                    p.Path = f[3] == "-" ? null : f[3];
                    p.CommandLine = f[4] == "-" ? null : f[4];
                    p.Window = f[5] == "1"; p.Closes(f[6]); p.Denied = f[7] == "1"; p.Name = f[8];
                    os.Running[id] = p;
                }
                procs.Add(p);
            }
            w.CommandLineReader = delegate(int pid, System.DateTime start) {
                os.Step("cmdline", pid);
                FakeProc p = os.At(pid);
                return p != null && !p.Exited && p.Start == start ? p.CommandLine : null;
            };
            w.CopyOpener = delegate(int pid) { return new FakeCopy(os, pid); };
            string result;
            if (mode == "windowed") {
                result = "windows=" + w.WindowedOwn(ids.ToArray(), folders);
            } else {
                VideoPlayerCheck.CloseResult r = w.CloseOwn(ids.ToArray(), app, folders, 10000);
                result = "closed=" + r.Closed + " killed=" + r.Killed;
            }
            System.Collections.Generic.List<string> got = new System.Collections.Generic.List<string>();
            int holds = 0;
            foreach (FakeProc p in procs) {
                got.Add(p.Name + ":" + (p.Got.Count > 0 ? string.Join("+", p.Got.ToArray()) : "-"));
                holds += p.Holds;
            }
            System.Console.WriteLine(result + "\t" + string.Join(";", got.ToArray()) + "\t" + "holds=" + holds);
        }
        return 0;
    }

    // A folder's names to look for. A case file: one line, "as given<TAB>short
    // name<TAB>long name" ("-": none). Out: the names, "|" between.
    static int Names(string[] args) {
        for (int a = 1; a < args.Length; a++) {
            string[] f = System.IO.File.ReadAllLines(args[a])[0].Split('\t');
            for (int i = 0; i < f.Length; i++) if (f[i] == "-") f[i] = null;
            System.Console.WriteLine(string.Join("|", VideoPlayerCheck.ProcessWatch.FolderNames(f[0], f[1], f[2])));
        }
        return 0;
    }
}

// One process, as the stand-in for Windows sees it.
public sealed class FakeProc {
    public string Name;
    public System.DateTime Start;
    public string Path;
    public string CommandLine;
    public bool Window;
    public bool ClosesWhenAsked;
    public int ClosesAfterMs = -1;   // -1: at once if it closes when asked; else ms after it is asked
    public bool Asked;
    public void Closes(string how) {
        if (how.StartsWith("after ")) { ClosesWhenAsked = true; ClosesAfterMs = int.Parse(how.Substring(6)); }
        else ClosesWhenAsked = how == "1";
    }
    public bool Denied;
    public bool Exited;
    public int Holds;
    public System.Collections.Generic.List<string> Got = new System.Collections.Generic.List<string>();
}

// Which process runs with each id. A process that quits keeps its id while
// someone holds it open (as Windows keeps a process object while a handle is
// open); else the id is free at once, and the person's own player, opened
// then, gets it.
public sealed class FakeOs {
    public System.Collections.Generic.Dictionary<int, FakeProc> Running = new System.Collections.Generic.Dictionary<int, FakeProc>();
    public string QuitAt;
    public FakeProc Next;
    public void Step(string step, int id) {
        if (QuitAt == null || QuitAt != step + " " + id) return;
        QuitAt = null;
        FakeProc p = At(id);
        if (p == null) return;
        p.Exited = true;
        p.Window = false;
        if (p.Holds > 0) return;
        Running.Remove(id);
        if (Next != null) { Running[id] = Next; Next = null; }
    }
    public FakeProc At(int id) { FakeProc p; return Running.TryGetValue(id, out p) ? p : null; }
}

// A process as the step gets it by its id. Until it is held, every call
// finds the process by the id again, as .NET's Process does without a handle.
public sealed class FakeCopy : VideoPlayerCheck.ICopy {
    readonly FakeOs os;
    readonly int id;
    FakeProc held;
    public FakeCopy(FakeOs os, int id) {
        this.os = os;
        this.id = id;
        os.Step("open", id);
        if (os.At(id) == null) throw new System.ArgumentException("no process with id " + id);
    }
    FakeProc Now(string step) {
        os.Step(step, id);
        FakeProc p = held != null ? held : os.At(id);
        if (p == null) throw new System.InvalidOperationException("no process with id " + id);
        return p;
    }
    public void Hold() {
        FakeProc p = Now("hold");
        if (p.Denied || p.Exited) throw new System.UnauthorizedAccessException("access denied");
        held = p;
        p.Holds++;
    }
    public System.DateTime Start { get { return Now("start").Start; } }
    public string Path { get { return Now("path").Path; } }
    public bool HasWindow { get { return Now("window").Window; } }
    public void CloseWindow() {
        FakeProc p = Now("close");
        if (p.Exited || !p.Window) return;
        p.Got.Add("asked to close");
        p.Asked = true;
        if (p.ClosesWhenAsked && p.ClosesAfterMs < 0) { p.Exited = true; p.Window = false; }
    }
    // Records the wait it was given ("waited 10000 ms"; -1: no limit), so a
    // close that waits less than the check's 10 seconds shows.
    public bool WaitForExit(int ms) {
        FakeProc p = Now("wait");
        if (p.Exited) return true;
        p.Got.Add("waited " + ms + " ms");
        if (p.Asked && p.ClosesWhenAsked && p.ClosesAfterMs >= 0 && (ms < 0 || ms >= p.ClosesAfterMs)) {
            p.Exited = true;
            p.Window = false;
        }
        return p.Exited;
    }
    public void Kill() {
        FakeProc p = Now("kill");
        if (p.Exited) throw new System.InvalidOperationException("it has exited");
        p.Got.Add("ended");
        p.Exited = true;
        p.Window = false;
    }
    public void Release() {
        os.Step("release", id);
        if (held != null) { held.Holds--; held = null; }
    }
}
}
"""

# Compiled by the first run, into a file that the later ones load: the source
# is the same each time, and compiling it took most of a run (as Mono's
# reader.exe is compiled once).
PWSH_RUNNER = r"""
param([string]$Src, [string]$Harness, [string]$Reader, [string[]]$Cases)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $Reader)) {
    Add-Type -IgnoreWarnings -OutputAssembly $Reader -TypeDefinition ((Get-Content -Raw -LiteralPath $Src) + "`n" + (Get-Content -Raw -LiteralPath $Harness))
}
Add-Type -LiteralPath $Reader
[void][VideoPlayerCheckTest.Harness]::Main([string[]]$Cases)
"""

PWSH_PARSE = r"""
param([string]$Path)
$tokens = $null; $errors = $null
[void][System.Management.Automation.Language.Parser]::ParseFile($Path, [ref]$tokens, [ref]$errors)
foreach ($e in $errors) { Write-Output ("line {0}: {1}" -f $e.Extent.StartLineNumber, $e.Message) }
"""


def script_source():
    text = open(SCRIPT, encoding="utf-8").read()
    m = re.search(r"^\$ExplorerOpenSource = @'\n(.*?)\n'@$", text, re.S | re.M)
    if not m:
        raise SystemExit("FAIL: no $ExplorerOpenSource here-string in %s" % SCRIPT)
    return text, m.group(1)


class Reader:
    """Runs the script's own C# reader on case files."""

    def __init__(self, work):
        self.work = work
        _, src = script_source()
        self.src = os.path.join(work, "explorer-open.cs")
        self.harness = os.path.join(work, "harness.cs")
        with open(self.src, "w", encoding="utf-8") as f:
            f.write(src)
        with open(self.harness, "w", encoding="utf-8") as f:
            f.write(HARNESS)
        self.mode = None
        self.compile_failed = False
        self.pwsh = shutil.which("pwsh")
        if shutil.which("mcs") and shutil.which("mono"):
            exe = os.path.join(work, "reader.exe")
            r = subprocess.run(["mcs", "-langversion:5", "-nologo", "-out:" + exe, self.src, self.harness],
                               capture_output=True, text=True)
            expect("the script's C# compiles as C# 5 (Windows PowerShell 5.1's Add-Type)", r.returncode == 0,
                   (r.stdout + r.stderr).strip()[-600:])
            if r.returncode == 0:
                self.mode = ("mono", exe)
            else:
                self.compile_failed = True
        elif self.pwsh:
            runner = os.path.join(work, "run.ps1")
            with open(runner, "w", encoding="utf-8") as f:
                f.write(PWSH_RUNNER)
            self.mode = ("pwsh", runner)

    def run(self, files):
        if self.mode is None:
            raise SystemExit("FAIL: no reader to run the cases with")
        if self.mode[0] == "mono":
            cmd = ["mono", self.mode[1]] + files
        else:
            # -Command, so the case files arrive as one array.
            cmd = [self.pwsh, "-NoProfile", "-NonInteractive", "-Command",
                   "& '%s' -Src '%s' -Harness '%s' -Reader '%s' -Cases @(%s)" % (
                       self.mode[1], self.src, self.harness, os.path.join(self.work, "reader.dll"), ",".join("'%s'" % f for f in files))]
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
        if r.returncode != 0:
            raise SystemExit("FAIL: the reader did not run (%s): %s" % (self.mode[0], (r.stdout + r.stderr)[-800:]))
        return r.stdout

    def own(self, cases):
        """cases: list of (self pid, folders, process lines, names or None, log lines)
        -> list of (kept ids, their start offsets, verdict, detail)."""
        files = []
        for i, (me, folders, procs, names, lines) in enumerate(cases):
            path = os.path.join(self.work, "own-%d-%s.txt" % (i, uuid.uuid4().hex[:6]))
            with open(path, "w", encoding="utf-8", newline="") as f:
                f.write("%d\n%s\n" % (me, "|".join(folders)))
                for p in procs:
                    f.write("\t".join(str(x) for x in p) + "\n")
                if names is not None:
                    f.write("---\n" + "|".join(names) + "\n")
                    for line in lines:
                        f.write(line + "\n")
            files.append(path)
        out = []
        stdout = self.run(["--own"] + files)
        for line in stdout.splitlines():
            parts = line.split("\t")
            if len(parts) == 4:
                out.append(([int(x) for x in parts[0].split(",") if x], [int(x) for x in parts[1].split(",") if x],
                            parts[2], parts[3]))
        if len(out) != len(cases):
            raise SystemExit("FAIL: the harness gave %d results for %d cases: %s" % (len(out), len(cases), stdout[-800:]))
        return out

    def read(self, cases):
        """cases: list of (names, created or None, log lines) -> list of (verdict, detail, awaited, played)."""
        files = []
        for i, (names, created, lines) in enumerate(cases):
            path = os.path.join(self.work, "case-%d-%s.txt" % (i, uuid.uuid4().hex[:6]))
            with open(path, "w", encoding="utf-8", newline="") as f:
                f.write("|".join(names) + "\n")
                f.write(("-" if created is None else ",".join("%g" % c for c in created)) + "\n")
                for line in lines:
                    f.write(line if line.endswith("\n") else line + "\n")
            files.append(path)
        out = []
        stdout = self.run(files)
        for line in stdout.splitlines():
            parts = line.split("\t")
            if len(parts) == 4:
                out.append((parts[0], parts[1], int(parts[2]), [p for p in parts[3].split("|") if p]))
        if len(out) != len(cases):
            raise SystemExit("FAIL: the reader gave %d results for %d cases: %s" % (len(out), len(cases), stdout[-800:]))
        return out


# ---- made-up logs -------------------------------------------------------------------

def log(entries, base=1797000000000, crlf=False, folder="C:\\Users\\a\\AppData\\Local\\Temp\\x\\Selected files"):
    """entries: (wall ms after base, ms since that copy's main(), step). Paths: Windows style."""
    out = []
    for wall, ms, step in entries:
        step = step.replace("{F}", folder + "\\")
        line = "vp.startup: %.1f ms (%d): %s" % (ms, base + wall, step)
        out.append(line + ("\r" if crlf else ""))
    return out


def copies(spacing, first_ms=40.0):
    """'Qt started' of five copies, each spacing ms after the last."""
    return [(i * spacing + first_ms, first_ms, "Qt started") for i in range(5)]


def one_list(order=NAMES, ahead=None):
    e = copies(15)
    e += [(60, 60.0, "single-instance check done"), (150, 150.0, "window made (mpv started)")]
    if ahead:
        e += [(160, 160.0, "file asked of mpv ahead, out of sight: {F}" + ahead)]
    e += [(170, 170.0, "files from outside wait for the rest of their batch: 130 ms"),
          (300, 300.0, "batch complete"), (301, 301.0, "open: 5 item(s)"), (302, 302.0, "files looked at: 5 file(s)")]
    t = 320
    for i, name in enumerate(order):
        if ahead and i == 0 and name == ahead:
            e.append((t, t, "file asked of mpv (opened ahead): {F}" + name))
        else:
            if ahead and i == 0:
                e.append((t, t, "file asked ahead is dropped unseen: {F}" + ahead))
            e.append((t, t, "file asked of mpv: {F}" + name))
        t += 1000
    return e


def made_up_cases():
    cases = []
    want = []
    # 1. one list in order, copies 15 ms apart
    cases.append((NAMES, None, log(one_list())))
    want.append(("one list in order", "PASS", ["one list of 5 in name order", "the 5 copies began within 60 ms (15, 15, 15, 15 ms apart)"]))
    # 2. the same, with Windows' own start times
    cases.append((NAMES, [0, 11, 23, 30, 47], log(one_list())))
    want.append(("Windows' own start times are named", "PASS", ["Windows started the 5 copies within 47 ms (11, 12, 7, 17 ms apart)"]))
    # 3. Windows line ends and Windows paths
    cases.append((NAMES, None, log(one_list(), crlf=True)))
    want.append(("Windows line ends", "PASS", ["one list of 5 in name order"]))
    # 4. #205: the file opened ahead is another, dropped unseen
    cases.append((NAMES, None, log(one_list(ahead="Part 20.mp4"))))
    want.append(("a file opened ahead and dropped does not count as played", "PASS", ["(Part 1.mp4, Part 2.mp4, Part 3.mp4, Part 10.mp4, Part 20.mp4)"]))
    # 5. #205: the file opened ahead is the first by name
    cases.append((NAMES, None, log(one_list(ahead="Part 1.mp4"))))
    want.append(("a file opened ahead and kept counts once", "PASS", ["one list of 5 in name order"]))
    # 6. split: the first copy alone, the other four 0.45 s later
    e = copies(450)
    e += [(60, 60.0, "single-instance check done"), (300, 300.0, "batch complete"), (301, 301.0, "open: 1 item(s)"),
          (320, 320.0, "file asked of mpv: {F}Part 20.mp4"), (1900, 1900.0, "files from outside wait for the rest of their batch: 300 ms"),
          (2160, 2160.0, "batch complete"), (2161, 2161.0, "open: 4 item(s)"), (2170, 2170.0, "file asked of mpv: {F}Part 1.mp4")]
    cases.append((NAMES, None, log(e)))
    want.append(("a selection split in two fails, naming both parts and the spacing", "FAIL",
                 ["not one list", "2 parts (1 at 0.30 s, then 4 at 2.16 s after the first start)", "within 1800 ms (450, 450, 450, 450 ms apart)"]))
    # 7. two windows
    e = copies(10) + [(60, 60.0, "single-instance check done"), (70, 60.0, "single-instance check done")]
    cases.append((NAMES, None, log(e)))
    want.append(("two windows fail", "FAIL", ["2 copies opened a window each"]))
    # 8. wrong order
    order = ["Part 1.mp4", "Part 10.mp4", "Part 2.mp4", "Part 20.mp4", "Part 3.mp4"]
    cases.append((NAMES, None, log(one_list(order=order))))
    want.append(("order by plain text, not by name as Explorer shows it, fails", "FAIL", ["not in name order", "Part 1.mp4, Part 10.mp4, Part 2.mp4"]))
    # 9. one copy only (a shell that opened the first file alone)
    e = [(40, 40.0, "Qt started"), (60, 60.0, "single-instance check done"), (300, 300.0, "batch complete"),
         (301, 301.0, "open: 1 item(s)"), (320, 320.0, "file asked of mpv: {F}Part 20.mp4")]
    cases.append((NAMES, None, log(e)))
    want.append(("one copy only fails, saying so", "FAIL", ["only 1 of 5 copies started, and the player listed 1 file(s), not 5", "(played: Part 20.mp4)", "one copy started"]))
    # 10. not finished: no batch yet
    e = copies(15) + [(60, 60.0, "single-instance check done")]
    cases.append((NAMES, None, log(e)))
    want.append(("no batch yet: no verdict", "", ["has not opened the files yet"]))
    # 11. not finished: three of five played
    cases.append((NAMES, None, log(one_list())[:-2]))
    want.append(("three of five played: no verdict yet, five awaited", "", ["played so far: Part 1.mp4, Part 2.mp4, Part 3.mp4"]))
    # 12. lines that aren't the log's are passed over
    lines = ["garbage", "vp.startup: x ms (1): Qt started", ""] + log(one_list())
    cases.append((NAMES, None, lines))
    want.append(("other lines are passed over", "PASS", ["one list of 5 in name order"]))
    # 13. no log at all
    cases.append((NAMES, None, []))
    want.append(("an empty log: no verdict", "", ["no copy of the player started"]))
    # 14. Windows: copies appending at once overwrite each other's lines (seen under
    # Wine: 5 copies, 1 "Qt started" left), so Windows' own start times count the copies
    e = [copies(15)[3]] + [x for x in one_list() if x[2] != "Qt started"]
    cases.append((NAMES, [0, 3, 5, 9, 12], log(e)))
    want.append(("lost start lines: Windows' start times count the copies", "PASS",
                 ["one list of 5 in name order", "Windows started the 5 copies within 12 ms (3, 2, 4, 3 ms apart)"]))
    # 15. no start line left at all: the other lines' own clocks still place the batches
    e = [x for x in log(e) if "Qt started" not in x]
    cases.append((NAMES, [0, 3, 5, 9, 12], e))
    want.append(("no start line left: still read", "PASS", ["one list of 5 in name order", "Windows started the 5 copies"]))
    # 16. a split whose late copies' start lines were lost still fails, by Windows' times
    e = [(40, 40.0, "Qt started"), (60, 60.0, "single-instance check done"), (300, 300.0, "batch complete"),
         (301, 301.0, "open: 1 item(s)"), (320, 320.0, "file asked of mpv: {F}Part 20.mp4"),
         (1900, 1900.0, "files from outside wait for the rest of their batch: 300 ms"),
         (2160, 2160.0, "batch complete"), (2161, 2161.0, "open: 4 item(s)")]
    cases.append((NAMES, [0, 450, 900, 1350, 1800], log(e)))
    want.append(("a split with lost start lines fails, with Windows' spacing", "FAIL",
                 ["2 parts (1 at 0.30 s, then 4 at 2.16 s", "Windows started the 5 copies within 1800 ms"]))
    # 17. only one copy, as Windows saw it, and it listed one file
    e = [(40, 40.0, "Qt started"), (60, 60.0, "single-instance check done"), (300, 300.0, "batch complete"),
         (301, 301.0, "open: 1 item(s)")]
    cases.append((NAMES, [0], log(e)))
    want.append(("one copy by Windows' count fails, saying so", "FAIL", ["only 1 of 5 copies started", "one copy started"]))
    return cases, want


def check_made_up(reader):
    cases, want = made_up_cases()
    got = reader.read(cases)
    for (name, verdict, parts), (v, detail, awaited, played) in zip(want, got):
        ok = v == verdict and all(p in detail for p in parts)
        expect("made-up log: " + name, ok, "got %r: %s" % (v, detail))
    # awaited: the list's length once it is known
    expect("made-up log: a list of five awaits five plays", got[10][2] == 5, "awaited %d" % got[10][2])
    expect("made-up log: a list of one awaits one play", got[8][2] == 1, "awaited %d" % got[8][2])
    expect("made-up log: the played list is the five, once each", got[3][3] == NAMES, repr(got[3][3]))


# ---- which copies are the check's -----------------------------------------------------

ME = 7000            # the check's own process
SHELL = 4242         # another process the shell may hand the Open to (Explorer, say)
EXE = "C:\\Program Files\\Video Player\\VideoPlayer.exe"
SEL = "C:\\Users\\a\\AppData\\Local\\Temp\\x\\Selected files"
SEL_SHORT = "C:\\Users\\a\\AppData\\Local\\Temp\\x\\SELECT~1"
FOLDERS = [SEL, SEL_SHORT]
HOLIDAY = '"%s" "C:\\Users\\a\\Videos\\Holiday.mp4"' % EXE   # a player the person opens meanwhile


def check_copy(i, spacing, parent=ME, folder=SEL, name=None, quoted=True):
    """(id, start ms, parent, command line) of the check's copy i: last name first, as handed over."""
    name = name or list(reversed(NAMES))[i]
    path = folder + "\\" + name
    return (100 + i, i * spacing, parent, '"%s" %s' % (EXE, '"%s"' % path if quoted else path))


def split_log():
    e = [(40, 40.0, "Qt started"), (60, 60.0, "single-instance check done"), (300, 300.0, "batch complete"),
         (301, 301.0, "open: 1 item(s)"), (320, 320.0, "file asked of mpv: {F}Part 20.mp4"),
         (1900, 1900.0, "files from outside wait for the rest of their batch: 300 ms"),
         (2160, 2160.0, "batch complete"), (2161, 2161.0, "open: 4 item(s)")]
    return log(e, folder=SEL)


def own_cases():
    """(name, case, kept ids, offsets or None, verdict or None, parts)."""
    out = []
    five = [check_copy(i, 15) for i in range(5)]
    out.append(("the copies the check started count; a player opened meanwhile on another file does not",
                (ME, FOLDERS, five[:2] + [(900, 20, SHELL, HOLIDAY)] + five[2:], NAMES, log(one_list(), folder=SEL)),
                [100, 101, 102, 103, 104], None, "PASS", ["Windows started the 5 copies within 60 ms"]))
    fb = [check_copy(i, 15, parent=SHELL) for i in range(5)]
    out.append(("the shell started the copies elsewhere: those on the check's files count, a player opened "
                "meanwhile by the same process on another file does not",
                (ME, FOLDERS, fb[:3] + [(900, 35, SHELL, HOLIDAY)] + fb[3:], NAMES, log(one_list(), folder=SEL)),
                [100, 101, 102, 103, 104], [0, 15, 30, 45, 60], "PASS", ["one list of 5", "Windows started the 5 copies within 60 ms"]))
    sp = [check_copy(i, 450, parent=SHELL) for i in range(5)]
    out.append(("the shell started the copies elsewhere and split the selection: still a FAIL, the player "
                "opened meanwhile not among the copies",
                (ME, FOLDERS, sp[:1] + [(900, 200, SHELL, HOLIDAY)] + sp[1:], NAMES, split_log()),
                [100, 101, 102, 103, 104], [0, 450, 900, 1350, 1800], "FAIL",
                ["not one list", "2 parts", "Windows started the 5 copies within 1800 ms (450, 450, 450, 450 ms apart)"]))
    odd = [(900, 5, SHELL, '"%s"' % EXE),                                                  # no file at all
           (901, 6, SHELL, '"%s" "%s 2\\Part 1.mp4"' % (EXE, SEL)),                      # a folder whose name only starts the same
           (902, 7, SHELL, '"%s" "%s\\"' % (EXE, SEL)),                                  # the folder itself, no file in it
           (903, 8, SHELL, '"%s" "D:\\Copies\\Selected files\\Part 1.mp4"' % EXE),   # the same folder name elsewhere
           (904, 9, SHELL, ""),                                                           # quit before its command line was read
           (905, 10, ME, ""),                                                             # the check's, quit before that: parent says so
           (906, 11, SHELL, '"%s" "%s"' % (EXE, (SEL + "\\Part 3.mp4").lower())),        # Windows paths ignore case
           (907, 12, SHELL, '"%s" "%s\\PART20~1.MP4"' % (EXE, SEL_SHORT)),              # short (8.3) names
           (908, 13, SHELL, '%s %s\\Part 2.mp4' % (EXE.replace(" ", ""), SEL.replace("Selected files", "Sel"))),  # unquoted, other folder
           (909, 14, SHELL, '"%s" %s\\Part 10.mp4' % (EXE, SEL))]                       # unquoted, the check's folder
    out.append(("only a file in the check's own folder makes a copy the check's",
                (ME, FOLDERS, odd, None, []), [905, 906, 907, 909], None, None, []))
    live = [(910, 1, SHELL, ""), (911, 2, SHELL, ""), ("live", 910, '"%s" "%s\\Part 1.mp4"' % (EXE, SEL)),
            ("live", 911, HOLIDAY), ("live", 999, '"%s" "%s\\Part 2.mp4"' % (EXE, SEL))]
    out.append(("before closing: a command line read again from Windows' list counts; one the watch never saw does not",
                (ME, FOLDERS, live, None, []), [910], None, None, []))
    out.append(("no folder known yet: only the parent counts",
                (ME, [], [check_copy(0, 0, parent=SHELL), check_copy(1, 5)], None, []), [101], None, None, []))
    return out


def check_own(reader):
    found = own_cases()
    got = reader.own([c for _, c, _, _, _, _ in found])
    for (name, _, ids, offsets, verdict, parts), (gids, goffsets, v, detail) in zip(found, got):
        ok = gids == ids and (offsets is None or goffsets == offsets)
        if verdict is not None:
            ok = ok and v == verdict and all(p in detail for p in parts)
        expect("copies: " + name, ok, "kept %r at %r; %s: %s" % (gids, goffsets, v, detail))


def check_same(reader):
    """Before closing, a copy must be the very process the watch saw start."""
    cases = [
        ("the copy that still runs is closed", [(100, "15", "15")], "yes"),
        ("a player that got the id of a copy that quit is left alone", [(101, "15", "41000")], "no"),
        ("a player that got that id a moment later is left alone too", [(102, "15", "17")], "no"),
        ("an id the watch never saw start is left alone", [(103, "-", "15")], "no"),
        ("a player that was there before the check is left alone", [(104, "before", "15")], "no"),
    ]
    files = []
    for i, (_, procs, _) in enumerate(cases):
        path = os.path.join(reader.work, "same-%d-%s.txt" % (i, uuid.uuid4().hex[:6]))
        with open(path, "w", encoding="utf-8", newline="") as f:
            for p in procs:
                f.write("\t".join(str(x) for x in p) + "\n")
        files.append(path)
    got = reader.run(["--same"] + files).split()
    if len(got) != len(cases):
        expect("same process: the harness answered every case", False, " ".join(got))
        return
    for (name, _, want), g in zip(cases, got):
        expect("same process: " + name, g == want, "got %s" % g)


def check_still(reader):
    """Before its window counts and before it is closed, a copy must still be the check's:
    the very process the watch saw start, or a later copy on the check's own files."""
    own_file = '"%s" "%s\\Part 1.mp4"' % (EXE, SEL)
    cases = [
        ("the copy that still runs counts and is closed", [(100, "15", "15", "-")], "yes"),
        ("a later copy of the check's that Windows gave the id of one that quit counts and is closed",
         [(101, "15", "900", own_file)], "yes"),
        ("so does one on the short name of the check's folder",
         [(102, "15", "900", '"%s" "%s\\PART20~1.MP4"' % (EXE, SEL_SHORT))], "yes"),
        ("a player on another file that got the id of a copy that quit is left alone", [(103, "15", "41000", HOLIDAY)], "no"),
        ("a later process on that id whose command line can't be read is left alone", [(104, "15", "900", "-")], "no"),
        ("a later process on a folder whose name only starts the same is left alone",
         [(105, "15", "900", '"%s" "%s 2\\Part 1.mp4"' % (EXE, SEL))], "no"),
        ("a later process on the check's folder itself, no file in it, is left alone",
         [(106, "15", "900", '"%s" "%s\\"' % (EXE, SEL))], "no"),
        ("a later process on the same folder name elsewhere is left alone",
         [(107, "15", "900", '"%s" "D:\\Copies\\Selected files\\Part 1.mp4"' % EXE)], "no"),
        ("an id the watch never saw start is left alone, whatever its command line", [(108, "-", "900", own_file)], "no"),
        ("a process on an id that was there before the check is left alone, whatever its command line",
         [(109, "before", "900", own_file)], "no"),
        ("a process that started before the copy the watch saw is no later copy", [(110, "900", "15", own_file)], "no"),
    ]
    files = []
    for i, (_, procs, _) in enumerate(cases):
        path = os.path.join(reader.work, "still-%d-%s.txt" % (i, uuid.uuid4().hex[:6]))
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write("|".join(FOLDERS) + "\n")
            for p in procs:
                f.write("\t".join(str(x) for x in p) + "\n")
        files.append(path)
    got = reader.run(["--still"] + files).split()
    if len(got) != len(cases):
        expect("still the check's: the harness answered every case", False, " ".join(got))
        return
    for (name, _, want), g in zip(cases, got):
        expect("still the check's: " + name, g == want, "got %s" % g)


def own_proc(id, name, watched="15", now="15", path=EXE, line=None, window=1, closes=1, denied=0):
    """A process line for check_close: by default one of the check's copies, as the watch saw it start."""
    if line is None:
        line = '"%s" "%s\\Part 1.mp4"' % (EXE, SEL)
    return (id, watched, now, path or "-", line or "-", window, closes, denied, name)


THEIRS = ("player", "41000", EXE, HOLIDAY, 1, 0, "theirs")   # the person's own player: never closes when asked, so an end would show


def close_cases():
    """(name, mode, ids, process lines, want result, want got by name, quit step or None)."""
    later_own = '"%s" "%s\\Part 2.mp4"' % (EXE, SEL)
    return [
        ("a copy of the check's that closes when asked is closed", "close", [100],
         [own_proc(100, "own")], "closed=1 killed=0", {"own": "asked to close"}, None),
        ("a copy that doesn't close when asked is ended after the wait", "close", [100],
         [own_proc(100, "own", closes=0)], "closed=1 killed=1", {"own": "asked to close+waited 10000 ms+ended"}, None),
        ("a copy that takes 5 seconds to close (saving its window size) is waited on and not ended", "close", [100],
         [own_proc(100, "own", closes="after 5000")], "closed=1 killed=0", {"own": "asked to close+waited 10000 ms"}, None),
        ("a copy that takes just under 10 seconds to close is waited on and not ended", "close", [100],
         [own_proc(100, "own", closes="after 9900")], "closed=1 killed=0", {"own": "asked to close+waited 10000 ms"}, None),
        ("a copy that takes longer than 10 seconds to close is ended after the 10-second wait", "close", [100],
         [own_proc(100, "own", closes="after 10100")], "closed=1 killed=1",
         {"own": "asked to close+waited 10000 ms+ended"}, None),
        ("two slow copies are each waited on for 10 seconds", "close", [100, 101],
         [own_proc(100, "own 1", closes="after 3000"), own_proc(101, "own 2", now="30", watched="30", closes="after 9000")],
         "closed=2 killed=0", {"own 1": "asked to close+waited 10000 ms", "own 2": "asked to close+waited 10000 ms"}, None),
        ("the copy quits just after the check and the person opens a player: that player never gets its id, "
         "and is neither asked to close nor ended", "close", [100],
         [own_proc(100, "own", closes=0), THEIRS], "closed=1 killed=0", {"own": "-", "theirs": "-"}, "close 100"),
        ("the copy quits while it is waited on: the person's player opened then is not ended", "close", [100],
         [own_proc(100, "own", closes=0), THEIRS], "closed=1 killed=0", {"own": "asked to close", "theirs": "-"}, "wait 100"),
        ("the copy quits just before it would be ended: the person's player opened then is not ended", "close", [100],
         [own_proc(100, "own", closes=0), THEIRS], "closed=1 killed=0", {"own": "asked to close+waited 10000 ms", "theirs": "-"},
         "kill 100"),
        ("the copy quits as its start time is read: the id stays held, and nothing else is touched", "close", [100],
         [own_proc(100, "own"), THEIRS], "closed=1 killed=0", {"own": "-", "theirs": "-"}, "start 100"),
        ("the copy quits as its command line is read: nothing else is touched", "close", [101],
         [own_proc(101, "own later", now="900", line=later_own), THEIRS], "closed=0 killed=0",
         {"own later": "-", "theirs": "-"}, "cmdline 101"),
        ("the copy quits before it is held and the person's player gets its id: that one is held, found not the "
         "check's, and let go untouched", "close", [100],
         [own_proc(100, "own"), THEIRS], "closed=0 killed=0", {"own": "-", "theirs": "-"}, "hold 100"),
        ("the copy quits before it is got and the person's player gets its id: left alone", "close", [100],
         [own_proc(100, "own"), THEIRS], "closed=0 killed=0", {"own": "-", "theirs": "-"}, "open 100"),
        ("a copy that can't be held (access denied) is left alone", "close", [100],
         [own_proc(100, "own", denied=1)], "closed=0 killed=0", {"own": "-"}, None),
        ("another program on the id is left alone", "close", [100],
         [own_proc(100, "other", path="C:\\Tools\\Other.exe")], "closed=0 killed=0", {"other": "-"}, None),
        ("a player on another file that already has a reused id is left alone", "close", [100],
         [own_proc(100, "theirs", now="41000", line=HOLIDAY, closes=0)], "closed=0 killed=0", {"theirs": "-"}, None),
        ("a later copy of the check's on a reused id is closed", "close", [100],
         [own_proc(100, "own later", now="900", line=later_own)], "closed=1 killed=0", {"own later": "asked to close"}, None),
        ("a copy whose path can't be read is still closed if it is the check's", "close", [100],
         [own_proc(100, "own", path="-")], "closed=1 killed=0", {"own": "asked to close"}, None),
        ("an id with no process now is skipped", "close", [100, 101],
         [own_proc(101, "own")], "closed=1 killed=0", {"own": "asked to close"}, None),
        ("two copies, one quits after the check and the person opens a player: only the other is closed", "close",
         [100, 101], [own_proc(100, "own 1", closes=0), own_proc(101, "own 2", now="30", watched="30"), THEIRS],
         "closed=2 killed=0", {"own 1": "-", "own 2": "asked to close", "theirs": "-"}, "close 100"),
        ("a window of the check's own copy counts", "windowed", [100],
         [own_proc(100, "own")], "windows=1", {"own": "-"}, None),
        ("two windows of the check's copies count as two (a split selection still fails)", "windowed", [100, 101],
         [own_proc(100, "own 1"), own_proc(101, "own 2", watched="30", now="30")], "windows=2", {}, None),
        ("the copy quits as its window is looked at and the person opens a player: that window doesn't count",
         "windowed", [100], [own_proc(100, "own"), THEIRS], "windows=0", {}, "window 100"),
        ("the copy quits before it is held and the person's player gets its id: that window doesn't count",
         "windowed", [100], [own_proc(100, "own"), THEIRS], "windows=0", {}, "hold 100"),
        ("a player on another file on a reused id doesn't count", "windowed", [100],
         [own_proc(100, "theirs", now="41000", line=HOLIDAY)], "windows=0", {}, None),
        ("a copy that can't be held doesn't count", "windowed", [100],
         [own_proc(100, "own", denied=1)], "windows=0", {}, None),
    ]


def check_close(reader):
    """Counting windows and closing: each copy held open from the check through the close."""
    cases = close_cases()
    files = []
    for i, (_, mode, ids, procs, _, _, quit) in enumerate(cases):
        path = os.path.join(reader.work, "close-%d-%s.txt" % (i, uuid.uuid4().hex[:6]))
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write("|".join(FOLDERS) + "\n" + EXE + "\n" + mode + "\n" + ",".join(str(x) for x in ids) + "\n")
            for p in procs:
                f.write("\t".join(str(x) for x in p) + "\n")
            if quit:
                f.write("quit\t%s\n" % quit)
        files.append(path)
    got = reader.run(["--close"] + files).splitlines()
    if len(got) != len(cases):
        expect("held copies: the harness answered every case", False, " / ".join(got))
        return
    for (name, _, _, _, result, want, _), line in zip(cases, got):
        parts = line.split("\t")
        ok = len(parts) == 3 and parts[0] == result and parts[2] == "holds=0"
        if ok:
            have = dict(x.split(":", 1) for x in parts[1].split(";") if x)
            ok = all(have.get(k) == v for k, v in want.items())
        expect("held copies: " + name, ok, "got %s" % line)


def check_names(reader):
    """The check's folder by every name the shell may hand a file over by."""
    tmp_short = "C:\\Users\\FIRSTN~1\\AppData\\Local\\Temp\\vp-check-1\\explorer\\Selected files"
    all_short = "C:\\Users\\FIRSTN~1\\AppData\\Local\\Temp\\vp-check-1\\explorer\\SELECT~1"
    long_name = "C:\\Users\\First Name\\AppData\\Local\\Temp\\vp-check-1\\explorer\\Selected files"
    cases = [
        ("a temp folder given by its short name: the long name counts too",
         (tmp_short, all_short, long_name), [tmp_short, all_short, long_name]),
        ("a long folder: as given and short, once each", (long_name, all_short, long_name), [long_name, all_short]),
        ("no short names on the drive: one name", (long_name, long_name, long_name + "\\"), [long_name]),
        ("names Windows could not give are left out", (long_name, "-", "-"), [long_name]),
    ]
    files = []
    for i, (_, names, _) in enumerate(cases):
        path = os.path.join(reader.work, "names-%d-%s.txt" % (i, uuid.uuid4().hex[:6]))
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write("\t".join(names) + "\n")
        files.append(path)
    got = reader.run(["--names"] + files).splitlines()
    if len(got) != len(cases):
        expect("folder names: the harness answered every case", False, " / ".join(got))
        return
    for (name, (given, _, longn), want), g in zip(cases, got):
        expect("folder names: " + name, g.split("|") == want, "got %s" % g)
    # And what that buys: a copy the shell started elsewhere, on the long name.
    copy = '"%s" "%s\\Part 1.mp4"' % (EXE, long_name)
    out = reader.own([(ME, [tmp_short, all_short, long_name], [(120, 0, SHELL, copy), (900, 5, SHELL, HOLIDAY)], None, [])])
    expect("folder names: a copy on the long name of a folder given short counts; a player on another file does not",
           out[0][0] == [120], "kept %r" % (out[0][0],))


# ---- recorded and live logs of the real app ----------------------------------------------

def fixture_cases():
    """(name, file, verdict, parts) of each recorded log."""
    out = []
    if not os.path.isdir(FIXTURES):
        return out
    for name in sorted(os.listdir(FIXTURES)):
        if not name.endswith(".log"):
            continue
        path = os.path.join(FIXTURES, name)
        with open(path, encoding="utf-8", newline="") as f:
            lines = f.read().split("\n")
        # The file's own first lines say what it must read as:
        # "# expect: PASS|FAIL|<blank>" and "# says: <text>" (each repeatable).
        verdict, says, created = None, [], None
        for line in lines:
            if line.startswith("# expect:"):
                verdict = line.split(":", 1)[1].strip()
            elif line.startswith("# says:"):
                says.append(line.split(":", 1)[1].strip())
            elif line.startswith("# created:"):
                created = [float(x) for x in line.split(":", 1)[1].split(",")]
        out.append((name, [l for l in lines if not l.startswith("#")], verdict, says, created))
    return out


def check_fixtures(reader):
    found = fixture_cases()
    expect("recorded logs of the real app are there", len(found) >= 2, "found %d in %s" % (len(found), FIXTURES))
    if not found:
        return
    got = reader.read([(NAMES, c, lines) for _, lines, _, _, c in found])
    for (name, _, verdict, says, _), (v, detail, _, _) in zip(found, got):
        ok = verdict is not None and v == verdict and all(s in detail for s in says)
        expect("recorded log %s reads as %s" % (name, verdict), ok, "got %r: %s" % (v, detail))


def live_run(app, spacing_ms, work, record=None, tag="", expect_line=""):
    """Starts the real app once per file, last name first, spacing_ms apart,
    as Explorer starts it for a selection: no option, one path each."""
    run = os.path.join(work, "live-%d" % spacing_ms)
    sel = os.path.join(run, "Selected files")
    os.makedirs(sel)
    for name in ["Part 3.mp4", "Part 10.mp4", "Part 1.mp4", "Part 20.mp4", "Part 2.mp4"]:
        shutil.copyfile(CLIP, os.path.join(sel, name))
    trace = os.path.join(run, "timing.log")
    env = dict(os.environ)
    env.pop("VP_PLAIN_OPEN", None)
    env.update(VP_STARTUP_LOG=trace, VP_INSTANCE_KEY="vp-explorer-test-" + uuid.uuid4().hex,
               VP_SETTINGS_DIR=os.path.join(run, "settings"), VP_NO_SYSTEM_MEDIA_KEYS="1")
    procs = []
    created = []
    t0 = time.monotonic()
    for i, name in enumerate(reversed(NAMES)):
        if i:
            time.sleep(max(0.0, t0 + i * spacing_ms / 1000.0 - time.monotonic()))
        created.append((time.monotonic() - t0) * 1000.0)
        procs.append(subprocess.Popen([app, os.path.join(sel, name)], env=env,
                                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    time.sleep(9 + 4 * spacing_ms / 1000.0)
    for p in procs:
        if p.poll() is None:
            p.terminate()
    for p in procs:
        try:
            p.wait(10)
        except subprocess.TimeoutExpired:
            p.kill()
    lines = []
    if os.path.exists(trace):   # none if no copy ever started: the reader then says so
        with open(trace, encoding="utf-8") as f:
            lines = f.read().split("\n")
    if record:
        os.makedirs(record, exist_ok=True)
        with open(os.path.join(record, "linux-%dms%s.log" % (spacing_ms, tag)), "w", encoding="utf-8") as f:
            f.write("# Recorded by explorer_open_test.py --app --record on Linux: five copies of the real app,\n")
            f.write("# one file each, last name first, started %d ms apart (Python's own start times below).\n" % spacing_ms)
            f.write("# created: %s\n" % ",".join("%.1f" % c for c in created))
            f.write(expect_line)
            f.write("\n".join(l for l in lines if l))
            f.write("\n")
    return lines, created


def check_live(reader, app, work, record):
    together, c0 = live_run(app, 0, work, record, expect_line="# expect: PASS\n# says: one list of 5 in name order\n")
    apart, c1 = live_run(app, 450, work, record, expect_line="# expect: FAIL\n# says: not one list\n")
    got = reader.read([(NAMES, c0, together), (NAMES, c1, apart)])
    v, detail, _, _ = got[0]
    expect("live: five copies started together are one list in name order", v == "PASS", "%s: %s" % (v, detail))
    v, detail, _, _ = got[1]
    # The spacing it names: four gaps of about 450 ms (the machine's timing wobbles a little).
    gaps = re.search(r"copies within \d+ ms \((\d+), (\d+), (\d+), (\d+) ms apart\)", detail)
    near = gaps is not None and all(380 <= int(g) <= 550 for g in gaps.groups())
    expect("live: five copies 450 ms apart are not one list, and the step says how far apart",
           v == "FAIL" and "not one list" in detail and near, "%s: %s" % (v, detail))


def check_script_text(text):
    bad = [i + 1 for i, line in enumerate(text.split("\n")) if re.search(r"[^\x00-\x7F]", line)]
    expect("the script is plain ASCII", not bad, "lines %s" % bad[:5])
    m = re.search(r"^\$NameOrder = @\((.*)\)$", text, re.M)
    names = re.findall(r"'([^']*)'", m.group(1)) if m else []
    expect("the script's name order is the one read here", names == NAMES, repr(names))
    expect("the script makes the copies out of name order and hands them over last to first",
           "'Part 3.mp4', 'Part 10.mp4', 'Part 1.mp4', 'Part 20.mp4', 'Part 2.mp4'" in text and "[array]::Reverse($paths)" in text)
    for env in ("VP_STARTUP_LOG", "VP_INSTANCE_KEY", "VP_SETTINGS_DIR", "VP_NO_SYSTEM_MEDIA_KEYS"):
        expect("the script gives the copies %s" % env, ("$env:%s = " % env) in text)
    expect("the script never sets VP_PLAIN_OPEN (the copies open as Explorer's would)",
           "Remove-Item env:VP_PLAIN_OPEN" in text and "$env:VP_PLAIN_OPEN =" not in text)
    # A player the person opens meanwhile is not the check's: it counts the
    # copies by ProcessWatch.Own (run above), and closes them by it too, with
    # the command lines read again from Windows' own process list.
    own_ids = re.search(r"^function Own-Ids\(\$watch\) \{\n(.*?)\n\}$", text, re.S | re.M)
    own_now = re.search(r"^function Own-Now\(\$watch\) \{\n(.*?)\n\}$", text, re.S | re.M)
    expect("the script counts and closes only its own copies, by the choice tested here",
           own_ids is not None and own_ids.group(1).strip() == "return @($watch.Own($PID, [string[]]$script:OwnFolders))"
           and own_now is not None and "Get-CimInstance Win32_Process" in own_now.group(1)
           and "$watch.NoteCommandLine(" in own_now.group(1) and "return @(Own-Ids $watch)" in own_now.group(1)
           and text.count("$ids = @(Own-Ids $watch)") == 1 and text.count("$started = @(Own-Now $watch)") == 1
           and text.count("Own-Ids $watch") == 2 and "$r = Close-Own $watch $started $AppExe 10000" in text)
    names = ("$OwnFolders = @([VideoPlayerCheck.ProcessWatch]::FolderNames($sel,\n"
             "        [VideoPlayerCheck.ProcessWatch]::ShortPath($sel), [VideoPlayerCheck.ProcessWatch]::LongPath($sel)))")
    expect("the script knows its own folder, as given, by short and by long name, before it opens anything",
           re.search(r"\$sel = Join-Path \$WorkDir 'Selected files'\n(?:.*\n){3}", text) is not None
           and text.count(names) == 1 and text.count("$OwnFolders =") == 2
           and text.index("$sel = Join-Path $WorkDir 'Selected files'") < text.index(names)
           < text.index("$watch = New-Object VideoPlayerCheck.ProcessWatch"))
    # Before it counts a window or closes a copy, the process must still be the
    # check's (ProcessWatch.StillOwnNow, run above): the one the watch saw start,
    # or a later copy on its own files that got a reused id. Windows reuses ids,
    # so each copy is held open from before that check through its close
    # (ProcessWatch.WindowedOwn and CloseOwn, run above on stand-ins): the
    # script leaves both to them, and never closes or ends a process itself.
    windowed = re.search(r"^function Windowed-Own\(\$watch, \$ids\) \{\n(.*?)\n\}$", text, re.S | re.M)
    close = re.search(r"^function Close-Own\(\$watch, \$ids, \$appExe, \$waitMs\) \{\n(.*?)\n\}$", text, re.S | re.M)
    ps = re.sub(r"^\$ExplorerOpenSource = @'\n.*?\n'@$", "", text, flags=re.S | re.M)
    expect("the script counts windows and closes copies only through the held ones",
           windowed is not None
           and windowed.group(1).strip() == "return $watch.WindowedOwn([int[]]@($ids), [string[]]$script:OwnFolders)"
           and close is not None
           and close.group(1).strip() == ("return $watch.CloseOwn([int[]]@($ids), [string]$appExe, "
                                          "[string[]]$script:OwnFolders, [int]$waitMs)")
           and ps.count("Windowed-Own $watch") == 1 and "$windowed = [int](Windowed-Own $watch $ours)" in ps
           and ps.count("Close-Own $watch") == 1
           and "Still-Own" not in ps and "$watch.SameStart(" not in ps and "$watch.StillOwnNow(" not in ps,
           "Windowed-Own: %r; Close-Own: %r" % (windowed and windowed.group(1), close and close.group(1)))
    killers = [k for k in ("Get-Process", "CloseMainWindow", "WaitForExit", ".Kill(", "Stop-Process", "taskkill",
                           "MainWindowHandle", "GetProcessById") if k in ps]
    expect("the script's PowerShell part gets, closes or ends no process by its id itself", not killers, repr(killers))
    # The real process: held by its handle, and every later call goes through it.
    _, src = script_source()
    pc = re.search(r"^public sealed class ProcessCopy : ICopy \{\n(.*?)\n\}$", src, re.S | re.M)
    body = pc.group(1) if pc else ""
    calls = re.findall(r"\bp\.(\w+)", body)
    expect("a real copy is held by its process handle, and closed, waited on and ended through it",
           pc is not None
           and "    readonly Process p;\n" in body
           and body.count("GetProcessById") == 1
           and "public static ICopy Open(int id) { return new ProcessCopy(Process.GetProcessById(id)); }" in body
           and re.search(r"public void Hold\(\) \{\n\s+IntPtr held = p\.Handle;", body) is not None
           and "public void CloseWindow() { p.CloseMainWindow(); }" in body
           and "public bool WaitForExit(int ms) { return p.WaitForExit(ms); }" in body
           and "public void Kill() { p.Kill(); }" in body
           and "public void Release() { p.Dispose(); }" in body
           and "public DateTime Start { get { return p.StartTime; } }" in body
           and sorted(set(calls)) == ["CloseMainWindow", "Dispose", "Handle", "Kill", "MainModule", "MainWindowHandle",
                                      "StartTime", "WaitForExit"]
           and not re.search(r"OpenProcess|\.Id\b|GetProcesses|Process\.Start|Refresh", body)
           and "public Func<int, ICopy> CopyOpener = ProcessCopy.Open;" in src,
           "ProcessCopy: %r" % body[:400])


PWSH_GLUE = r"""
param([string]$Src, [string]$Funcs)
$ErrorActionPreference = 'Stop'
Add-Type -IgnoreWarnings -TypeDefinition (Get-Content -Raw -LiteralPath $Src)
. ([scriptblock]::Create((Get-Content -Raw -LiteralPath $Funcs)))
$w = New-Object VideoPlayerCheck.ProcessWatch 'vp-check-test-no-such-process'
$w.Stop()
$t0 = New-Object DateTime 2026, 12, 10, 12, 0, 0
$w.Record(100, $t0, 4242, $null, '"C:\VP\VideoPlayer.exe" "C:\T\Selected files\Part 20.mp4"')
$w.Record(900, $t0.AddMilliseconds(5), 4242, $null, '"C:\VP\VideoPlayer.exe" "C:\Users\a\Videos\Holiday.mp4"')
$w.Record(101, $t0.AddMilliseconds(10), $PID, $null, $null)
$OwnFolders = @('C:\T\Selected files')
'ids=' + ((Own-Ids $w) -join ',')
'now=' + ((Own-Now $w) -join ',')
# Windows gave copy 100's id to a later process: the check's own next copy, or a player on another file.
$later = $t0.AddSeconds(2)
$w.CommandLineReader = [Func[int, DateTime, string]]{ param($id, $start)
    if ($id -eq 100 -and $start -eq $later) { return '"C:\VP\VideoPlayer.exe" "C:\T\Selected files\Part 1.mp4"' }
    if ($id -eq 101 -and $start -eq $later) { return '"C:\VP\VideoPlayer.exe" "C:\Users\a\Videos\Holiday.mp4"' }
    return $null }
'still=' + (@($w.StillOwnNow(100, $t0, [string[]]$OwnFolders), $w.StillOwnNow(100, $later, [string[]]$OwnFolders),
                $w.StillOwnNow(101, $later, [string[]]$OwnFolders)) -join ',')
# Counting windows and closing go through held copies: stand-ins that log each step.
$w.CopyOpener = [Func[int, VideoPlayerCheck.ICopy]]{ param($id)
    if ($id -eq 100) { return (New-Object GlueTest.Copy 100, $t0, $true) }
    if ($id -eq 101) { return (New-Object GlueTest.Copy 101, $later, $true) }
    throw 'no process with that id' }
'windows=' + (Windowed-Own $w @(100, 101, 102))
'wlog=' + ([GlueTest.Copy]::Log -join ',')
[GlueTest.Copy]::Log.Clear()
$r = Close-Own $w @(100, 101, 102) 'C:\VP\VideoPlayer.exe' 10
'closed=' + $r.Closed + ',' + $r.Killed
'clog=' + ([GlueTest.Copy]::Log -join ',')
"""

GLUE_COPY = r"""
namespace GlueTest {
public sealed class Copy : VideoPlayerCheck.ICopy {
    public static System.Collections.Generic.List<string> Log = new System.Collections.Generic.List<string>();
    readonly int id;
    readonly System.DateTime start;
    readonly bool window;
    public Copy(int id, System.DateTime start, bool window) { this.id = id; this.start = start; this.window = window; Log.Add("got " + id); }
    public void Hold() { Log.Add("hold " + id); }
    public System.DateTime Start { get { Log.Add("start " + id); return start; } }
    public string Path { get { return null; } }
    public bool HasWindow { get { Log.Add("window " + id); return window; } }
    public void CloseWindow() { Log.Add("close " + id); }
    public bool WaitForExit(int ms) { Log.Add("wait " + id + " " + ms); return true; }
    public void Kill() { Log.Add("kill " + id); }
    public void Release() { Log.Add("release " + id); }
}
}
"""


def check_pwsh_glue(work, text):
    """The script's own PowerShell functions that pick, count and close the copies, run in PowerShell 7."""
    pwsh = shutil.which("pwsh")
    if not pwsh:
        print("note: no PowerShell 7 here: the script's Own-Ids, Own-Now, Windowed-Own and Close-Own were not run")
        return
    m = re.search(r"^(\$OwnFolders = @\(\)\nfunction Own-Ids.*?^function Own-Now.*?^function Windowed-Own.*?^\}\n"
                  r"function Close-Own.*?^\}\n)", text, re.S | re.M)
    expect("the script's Own-Ids, Own-Now, Windowed-Own and Close-Own are there", m is not None)
    if not m:
        return
    funcs = os.path.join(work, "own-funcs.ps1")
    runner = os.path.join(work, "own-glue.ps1")
    src = os.path.join(work, "own-glue.cs")
    with open(funcs, "w", encoding="utf-8") as f:
        f.write(m.group(1))
    with open(runner, "w", encoding="utf-8") as f:
        f.write(PWSH_GLUE)
    with open(src, "w", encoding="utf-8") as f:
        f.write(script_source()[1] + "\n" + GLUE_COPY)
    r = subprocess.run([pwsh, "-NoProfile", "-NonInteractive", "-File", runner, "-Src", src, "-Funcs", funcs],
                       capture_output=True, text=True, timeout=120)
    out = [line.strip() for line in r.stdout.splitlines() if line.strip()]
    want = ["ids=100,101", "now=100,101", "still=True,True,False",
            "windows=1",
            "wlog=got 100,hold 100,start 100,window 100,release 100,got 101,hold 101,start 101,release 101",
            "closed=1,0",
            "clog=got 100,hold 100,start 100,got 101,hold 101,start 101,release 101,close 100,wait 100 10,release 100"]
    expect("PowerShell: Own-Ids and Own-Now keep the check's copies and leave a player on another file; "
           "Windowed-Own and Close-Own hold each copy before its check, count and close the check's own through "
           "that hold, and leave a player on another file on a reused id",
           r.returncode == 0 and out == want, (r.stdout + r.stderr).strip()[-900:])


def check_pwsh_parse(work):
    pwsh = shutil.which("pwsh")
    if not pwsh:
        print("note: no PowerShell 7 here: the script's PowerShell syntax was not parsed")
        return
    runner = os.path.join(work, "parse.ps1")
    with open(runner, "w", encoding="utf-8") as f:
        f.write(PWSH_PARSE)
    r = subprocess.run([pwsh, "-NoProfile", "-NonInteractive", "-File", runner, "-Path", SCRIPT],
                       capture_output=True, text=True, timeout=120)
    expect("PowerShell parses the script with no error", r.returncode == 0 and not r.stdout.strip(),
           (r.stdout + r.stderr).strip()[-600:])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--app")
    ap.add_argument("--record")
    args = ap.parse_args()
    text, _ = script_source()
    work = tempfile.mkdtemp(prefix="vp-explorer-test-")
    try:
        check_script_text(text)
        reader = Reader(work)
        if reader.mode is None:
            if reader.compile_failed:
                pass   # already a failed case: the script's C# doesn't compile
            elif os.environ.get("CI") == "true":
                expect("a C# compiler (Mono's mcs, or PowerShell 7) is there", False, "none on this CI machine")
            else:
                print("SKIPPED: no C# compiler here (Mono's mcs, or PowerShell 7's pwsh)")
                return 77
        else:
            print("reader compiled with %s" % reader.mode[0])
            check_made_up(reader)
            check_own(reader)
            check_same(reader)
            check_still(reader)
            check_names(reader)
            check_close(reader)
            check_fixtures(reader)
            if args.app:
                check_live(reader, args.app, work, args.record)
        check_pwsh_parse(work)
        check_pwsh_glue(work, text)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    if FAILURES:
        print("%d case(s) failed" % len(FAILURES))
        return 1
    print("every case holds")
    return 0


if __name__ == "__main__":
    sys.exit(main())
