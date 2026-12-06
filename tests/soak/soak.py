#!/usr/bin/env python3
"""Long-play (soak) run of the real Video Player under Xvfb + openbox.

Drives the app the way a person would (keys, mouse on the seek bar and
buttons, the Open Folder dialog, real XDND drops, window resizes) for a set
time, and meanwhile:
  * samples memory (RSS), threads, open file handles and CPU every 30 s;
  * watches playback once a second over mpv's IPC (read-only) for stalls:
    playing, not paused, not seeking, but the position stands still;
  * every ~60 s grabs the picture twice through the app's own test hook and
    flags a frozen or black picture while a video plays, and how long the
    app's UI thread took to answer (a hung UI answers late or never);
  * checks each action had its effect (seek moved, volume changed, Fit gave
    the video's shape, the size held across file changes, ...).

usage: python3 -I soak.py --app BIN --media DIR --out DIR --minutes N [--seed S]
       python3 -I soak.py ... --trial        each action and each load once
       python3 -I soak.py ... --selftest     prove the detectors fire (a stall, a hang, a frozen picture)
       python3 -I soak.py ... --leakloop N   N fast passes through the formats folder, memory per pass
See README.md.
Needs DISPLAY with a window manager, xdotool, ImageMagick's import, Pillow,
and the drag helper (dragsrc) next to this script's folder.
"""
import argparse, json, os, random, socket, subprocess, sys, threading, time
from PIL import Image, ImageChops, ImageStat

ap = argparse.ArgumentParser()
ap.add_argument("--app", required=True)
ap.add_argument("--media", required=True)
ap.add_argument("--out", required=True)
ap.add_argument("--minutes", type=float, default=55)
ap.add_argument("--seed", type=int, default=7)
ap.add_argument("--selftest", action="store_true", help="check the detectors catch a stall, a hang and a frozen picture")
ap.add_argument("--leakloop", type=int, default=0, help="passes through the formats folder by N, RSS per pass")
ap.add_argument("--trial", action="store_true", help="each action and each load once, then quit")
ap.add_argument("--dragsrc", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "dragsrc"),
                help="the drag helper built from dragsrc.cpp (README.md)")
A = ap.parse_args()
os.makedirs(A.out, exist_ok=True)
SHOTS = os.path.join(A.out, "shots"); os.makedirs(SHOTS, exist_ok=True)
CFG = os.path.join(A.out, "config"); os.makedirs(CFG, exist_ok=True)
IPC = os.path.join(A.out, "ipc.sock")
M = A.media
rnd = random.Random(A.seed)
T0 = time.time()
END = T0 + A.minutes * 60

EVENTS = open(os.path.join(A.out, "events.jsonl"), "a", buffering=1)
SAMPLES = open(os.path.join(A.out, "samples.csv"), "a", buffering=1)
lock = threading.Lock()


def now():
    return time.time() - T0


def ev(kind, **kw):
    rec = dict(t=round(now(), 1), kind=kind, **kw)
    with lock:
        EVENTS.write(json.dumps(rec) + "\n")
        print(f"[{rec['t']:7.1f}] {kind} {json.dumps(kw)[:300]}", flush=True)


def fault(what, **kw):
    ev("FAULT", what=what, **kw)


env = dict(os.environ, XDG_CONFIG_HOME=CFG, QT_QPA_PLATFORM="xcb")


def sh(*a, timeout=10):
    try:
        r = subprocess.run(a, capture_output=True, text=True, env=env, timeout=timeout)
        return r.stdout.strip()
    except subprocess.TimeoutExpired:
        fault("helper command timed out", cmd=" ".join(a))
        return ""


# ---------------------------------------------------------------- mpv IPC --
class Ipc:
    def __init__(self, path):
        self.path = path
        self.sock = None
        self.buf = b""
        self.rid = 0
        self.events = []

    def connect(self, deadline):
        while time.time() < deadline:
            try:
                s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                s.connect(self.path)
                s.settimeout(5)
                self.sock = s
                return True
            except OSError:
                time.sleep(0.3)
        return False

    def close(self):
        if self.sock:
            try:
                self.sock.close()
            except OSError:
                pass
        self.sock = None

    def command(self, *args, timeout=5):
        if not self.sock:
            return None
        self.rid += 1
        rid = self.rid
        try:
            self.sock.sendall((json.dumps({"command": list(args), "request_id": rid}) + "\n").encode())
            end = time.time() + timeout
            while time.time() < end:
                while b"\n" in self.buf:
                    line, self.buf = self.buf.split(b"\n", 1)
                    try:
                        msg = json.loads(line)
                    except ValueError:
                        continue
                    if msg.get("request_id") == rid:
                        return msg
                    if "event" in msg:
                        self.events.append(msg)
                chunk = self.sock.recv(65536)
                if not chunk:
                    raise OSError("closed")
                self.buf += chunk
        except (OSError, socket.timeout):
            self.close()
        return None

    def get(self, name):
        r = self.command("get_property", name)
        if r and r.get("error") == "success":
            return r.get("data")
        return None

    def pump(self, seconds):
        """read events for a while"""
        if not self.sock:
            return
        end = time.time() + seconds
        self.sock.settimeout(0.2)
        try:
            while time.time() < end:
                try:
                    chunk = self.sock.recv(65536)
                except socket.timeout:
                    continue
                if not chunk:
                    raise OSError
                self.buf += chunk
                while b"\n" in self.buf:
                    line, self.buf = self.buf.split(b"\n", 1)
                    try:
                        msg = json.loads(line)
                    except ValueError:
                        continue
                    if "event" in msg:
                        self.events.append(msg)
        except OSError:
            self.close()
        finally:
            if self.sock:
                self.sock.settimeout(5)


# ------------------------------------------------------------- the app ------
class App:
    def __init__(self):
        self.proc = None
        self.win = None
        self.log = None
        self.starts = 0

    def start(self, files):
        if os.path.exists(IPC):
            os.remove(IPC)
        self.starts += 1
        self.log = open(os.path.join(A.out, f"app-{self.starts}.log"), "w")
        cmd = [A.app, "--test-hooks", "--mpv-option", "ao=null", "--mpv-option", f"input-ipc-server={IPC}"] + files
        self.proc = subprocess.Popen(cmd, stdout=self.log, stderr=subprocess.STDOUT, env=env)
        ev("app-start", pid=self.proc.pid, files=[os.path.relpath(f, M) for f in files])
        self.win = None
        for _ in range(60):
            ids = sh("xdotool", "search", "--onlyvisible", "--pid", str(self.proc.pid), "--name", "Video Player").split()
            if ids:
                self.win = ids[0]
                break
            time.sleep(0.25)
        if not self.win:
            fault("no window after start")
        return self.win

    def alive(self):
        return self.proc and self.proc.poll() is None


app = App()


def client_geom():
    out = sh("xwininfo", "-id", app.win)
    d = {}
    for line in out.splitlines():
        line = line.strip()
        for k, key in (("Absolute upper-left X", "x"), ("Absolute upper-left Y", "y"), ("Width", "w"), ("Height", "h")):
            if line.startswith(k + ":"):
                d[key] = int(line.split(":")[1])
    return d if len(d) == 4 else None


def title():
    return sh("xdotool", "getwindowname", app.win)


def activate():
    sh("xdotool", "windowactivate", "--sync", app.win, timeout=5)


def key(k):
    activate()
    sh("xdotool", "key", "--clearmodifiers", k)


def park_pointer():
    sh("xdotool", "mousemove", "1910", "1070")


def screenshot(name):
    p = os.path.join(SHOTS, f"{int(now()):05d}-{name}.png")
    sh("import", "-window", "root", p, timeout=20)
    return p


# ------------------------------------------------------ background monitors --
state = dict(path=None, pos=None, pause=None, idle=None, seeking=None, dur=None, vid=None,
             dw=None, dh=None, eof=None, last_change=time.time(), loads=0, quiet_until=0)
stats = dict(stalls=0, faults=0, samples=0)
stop = threading.Event()


def proc_sample(pid):
    try:
        st = open(f"/proc/{pid}/status").read()
        f = {l.split(":")[0]: l.split(":", 1)[1].strip() for l in st.splitlines() if ":" in l}
        rss = int(f["VmRSS"].split()[0]) // 1024
        hwm = int(f["VmHWM"].split()[0]) // 1024
        vsz = int(f["VmSize"].split()[0]) // 1024
        thr = int(f["Threads"])
        fds = len(os.listdir(f"/proc/{pid}/fd"))
        s = open(f"/proc/{pid}/stat").read().rsplit(")", 1)[1].split()
        cpu = (int(s[11]) + int(s[12])) / os.sysconf("SC_CLK_TCK")
        kids = sh("pgrep", "-P", str(pid)).split()
        return dict(rss=rss, hwm=hwm, vsz=vsz, threads=thr, fds=fds, cpu=round(cpu, 1), children=len(kids))
    except (OSError, KeyError, ValueError):
        return None


def sampler():
    if os.path.getsize(SAMPLES.name) == 0:
        SAMPLES.write("t_s,start,rss_mb,hwm_mb,vsz_mb,threads,fds,cpu_s,children,file,pos\n")
    while not stop.is_set():
        if app.alive():
            s = proc_sample(app.proc.pid)
            if s:
                stats["samples"] += 1
                f = os.path.relpath(state["path"], M) if state["path"] and state["path"].startswith("/") else state["path"]
                with lock:
                    SAMPLES.write(f"{now():.0f},{app.starts},{s['rss']},{s['hwm']},{s['vsz']},{s['threads']},{s['fds']},"
                                  f"{s['cpu']},{s['children']},\"{f}\",{state['pos']}\n")
        stop.wait(30)


def watcher():
    ipc = Ipc(IPC)
    last_pos, last_pos_t, last_path = None, time.time(), None
    stall_open = False
    while not stop.is_set():
        if not app.alive():
            ipc.close()
            time.sleep(0.5)
            continue
        if not ipc.sock:
            ipc.connect(time.time() + 3)
            continue
        t1 = time.time()
        vals = {}
        for p in ("path", "time-pos", "pause", "idle-active", "seeking", "duration", "vid", "dwidth", "dheight",
                  "eof-reached", "paused-for-cache"):
            vals[p] = ipc.get(p)
        lat = time.time() - t1
        if lat > 3:
            fault("mpv IPC answered slowly", seconds=round(lat, 1))
        path, pos = vals["path"], vals["time-pos"]
        state.update(path=path, pos=None if pos is None else round(pos, 1), pause=vals["pause"],
                     idle=vals["idle-active"], seeking=vals["seeking"], dur=vals["duration"],
                     vid=vals["vid"], dw=vals["dwidth"], dh=vals["dheight"], eof=vals["eof-reached"])
        if path != last_path:
            if path:
                state["loads"] += 1
                ev("file", path=os.path.relpath(path, M) if path.startswith("/") else path)
            last_path, last_pos, last_pos_t = path, pos, time.time()
            stall_open = False
        if vals["paused-for-cache"]:
            if not state.get("buf_since"):
                state["buf_since"] = time.time()
                ev("buffering", path=os.path.basename(path or ""), pos=pos)
            elif time.time() - state["buf_since"] > 10 and not state.get("buf_flagged"):
                state["buf_flagged"] = True
                stats["stalls"] += 1
                fault("stall: waiting for data over 10 s", path=os.path.basename(path or ""), pos=pos)
        elif state.get("buf_since"):
            ev("buffering-end", lasted=round(time.time() - state["buf_since"], 1))
            state["buf_since"] = None
            state["buf_flagged"] = False
        playing = path and not vals["pause"] and not vals["idle-active"] and not vals["seeking"] \
            and not vals["paused-for-cache"] and not vals["eof-reached"]
        if pos != last_pos or not playing or time.time() < state["quiet_until"]:
            if stall_open:
                ev("stall-end", path=os.path.basename(path or ""), lasted=round(time.time() - last_pos_t, 1))
            last_pos, last_pos_t, stall_open = pos, time.time(), False
        elif not stall_open and time.time() - last_pos_t > 6:
            stall_open = True
            stats["stalls"] += 1
            fault("stall: playing but position frozen", path=os.path.basename(path or ""), pos=pos,
                  dur=vals["duration"], since=round(time.time() - last_pos_t, 1))
            screenshot("stall")
        stop.wait(1)
    ipc.close()


# --------------------------------------------------------- the user's acts --
ui = Ipc(IPC)


def ui_ipc():
    if not ui.sock:
        ui.connect(time.time() + 10)
    return ui


def grab(name):
    """picture of the video area via the app's test hook; returns (path, seconds) or (None, s)"""
    c = ui_ipc()
    p = os.path.join(SHOTS, f"grab-{name}.png")
    c.events.clear()
    t1 = time.time()
    c.command("script-message", "vp-test-grab", p)
    end = t1 + 20
    while time.time() < end:
        for e in c.events:
            if e.get("event") == "client-message" and (e.get("args") or [None])[0] == "vp-test-grab-done":
                ok = e["args"][2] == "ok"
                return (p if ok else None), time.time() - t1
        c.pump(0.2)
        if not c.sock:
            break
    return None, time.time() - t1


grab_lat = []


def check_picture():
    if not (state["vid"] and state["path"] and not state["pause"] and not state["idle"]):
        return
    path0 = state["path"]
    p1, l1 = grab("a")
    time.sleep(1.5)
    p2, l2 = grab("b")
    grab_lat.extend([l1, l2])
    if max(l1, l2) > 2:
        fault("UI thread answered slowly", seconds=round(max(l1, l2), 1))
    if not p1 or not p2:
        fault("picture grab failed", latency=[round(l1, 1), round(l2, 1)])
        return
    if state["path"] != path0 or state["pause"] or state["eof"]:
        return
    a, b = Image.open(p1).convert("RGB"), Image.open(p2).convert("RGB")
    if a.size != b.size:
        return
    diff = ImageChops.difference(a, b).getbbox()
    mean = sum(ImageStat.Stat(b).mean) / 3
    if diff is None:
        fault("picture frozen while playing", path=os.path.basename(path0), pos=state["pos"])
        screenshot("frozen")
    if mean < 8 and "black" not in path0:
        fault("black picture while a video plays", path=os.path.basename(path0), pos=state["pos"])
        screenshot("black")
    ev("picture-ok" if diff is not None and mean >= 8 else "picture-checked", latency_ms=[int(l1 * 1000), int(l2 * 1000)],
       file=os.path.basename(path0))


def wait_for(cond, timeout, step=0.2):
    end = time.time() + timeout
    while time.time() < end:
        if cond():
            return True
        time.sleep(step)
    return cond()


# Window size the user chose (or Fit gave); a file change must not change it.
kept = dict(size=None, fullscreen=False)


def remember_size():
    g = client_geom()
    if g:
        kept["size"] = (g["w"], g["h"])


def check_size_kept(why):
    if kept["fullscreen"] or not kept["size"]:
        return
    g = client_geom()
    if g and abs(g["w"] - kept["size"][0]) > 2 or g and abs(g["h"] - kept["size"][1]) > 2:
        fault("window size changed by itself", why=why, expected=kept["size"], got=(g["w"], g["h"]))
        remember_size()


def act_seek_key():
    k, d = rnd.choice([("Right", 5), ("Left", -5), ("shift+Right", 30), ("shift+Left", -30)])
    p0, path0, dur = state["pos"], state["path"], state["dur"]
    if p0 is None or not dur or state["idle"]:
        return ev("skip", act="seek-key", why="nothing playing")
    key(k)
    time.sleep(1.3)
    p1 = state["pos"]
    exp = min(max(p0 + d, 0), dur)
    ev("act", act="seek-key", key=k, before=p0, after=p1, dur=round(dur, 1))
    if state["path"] != path0 or p1 is None or exp >= dur - 2 or (d < 0 and p0 + d < 0.5):
        return
    if not (exp - 2.5 <= p1 <= exp + 3.0):
        fault("seek key had the wrong effect", key=k, before=p0, after=p1, expected=round(exp, 1),
              file=os.path.basename(path0))


def bar_geometry(g):
    # measured at 960x600 with the playlist closed: bar from x=18 to w-13, at h-64
    return g["x"] + 18, g["x"] + g["w"] - 13, g["y"] + g["h"] - 64


def act_seek_bar():
    dur, path0 = state["dur"], state["path"]
    if not dur or dur < 20 or state["idle"] or panel["open"]:
        return ev("skip", act="seek-bar", why="short, idle or panel open")
    g = client_geom()
    x0, x1, y = bar_geometry(g)
    f = rnd.uniform(0.05, 0.9)
    x = int(x0 + f * (x1 - x0))
    sh("xdotool", "mousemove", str(g["x"] + g["w"] // 2), str(g["y"] + g["h"] // 2))
    time.sleep(0.3)
    sh("xdotool", "mousemove", str(x), str(y))
    time.sleep(0.4)
    sh("xdotool", "click", "1")
    time.sleep(1.5)
    park_pointer()
    p1 = state["pos"]
    exp = f * dur
    ev("act", act="seek-bar", fraction=round(f, 2), expected=round(exp, 1), got=p1, dur=round(dur, 1))
    if state["path"] == path0 and (p1 is None or abs(p1 - exp) > max(4, 0.03 * dur)):
        fault("seek bar click went to the wrong place", fraction=round(f, 2), expected=round(exp, 1), got=p1,
              file=os.path.basename(path0))
        screenshot("seekbar")


def act_volume():
    c = ui_ipc()
    v0 = c.get("volume")
    k = rnd.choice(["Up", "Down", "Down", "Up", "wheel-up", "wheel-down"])
    if k.startswith("wheel"):
        g = client_geom()
        sh("xdotool", "mousemove", str(g["x"] + g["w"] // 2), str(g["y"] + g["h"] // 3))
        sh("xdotool", "click", "4" if k == "wheel-up" else "5")
        time.sleep(0.3)
        park_pointer()
    else:
        key(k)
    time.sleep(0.6)
    v1 = c.get("volume")
    ev("act", act="volume", key=k, before=v0, after=v1)
    if v0 is not None and v1 is not None:
        exp = min(100, v0 + 5) if k in ("Up", "wheel-up") else max(0, v0 - 5)
        if abs(v1 - exp) > 0.6:
            fault("volume change had the wrong effect", key=k, before=v0, after=v1, expected=exp)


def act_mute():
    c = ui_ipc()
    m0 = c.get("mute")
    key("m")
    time.sleep(0.5)
    m1 = c.get("mute")
    ev("act", act="mute", before=m0, after=m1)
    if m0 is not None and m1 == m0:
        fault("M did not toggle mute", before=m0, after=m1)
    if m1:
        time.sleep(rnd.uniform(2, 6))
        key("m")


def act_next_prev():
    k = rnd.choice(["n", "n", "p"])
    path0 = state["path"]
    key(k)
    ok = wait_for(lambda: state["path"] != path0, 5)
    ev("act", act="next" if k == "n" else "previous", changed=ok, title=title())
    time.sleep(1)
    check_size_kept("after " + ("next" if k == "n" else "previous"))


def act_fit():
    if kept["fullscreen"]:
        return
    if not state["vid"] or not state["dw"]:
        return ev("skip", act="fit", why="no video")
    how = rnd.choice(["key", "button"])
    if how == "key":
        key("w")
    else:
        g = client_geom()
        # Fit button: measured at x = w-133, y = h-31 with the playlist closed
        if panel["open"]:
            key("w")
            how = "key (panel open)"
        else:
            sh("xdotool", "mousemove", str(g["x"] + g["w"] // 2), str(g["y"] + g["h"] // 2))
            time.sleep(0.3)
            sh("xdotool", "mousemove", str(g["x"] + g["w"] - 133), str(g["y"] + g["h"] - 31))
            time.sleep(0.3)
            sh("xdotool", "click", "1")
            time.sleep(0.3)
            park_pointer()
    time.sleep(1.8)
    g = client_geom()
    va = state["dw"] / state["dh"]
    wa = g["w"] / g["h"]
    ev("act", act="fit", how=how, video=(state["dw"], state["dh"]), window=(g["w"], g["h"]), x=g["x"], y=g["y"])
    if abs(wa - va) / va > 0.02:
        fault("Fit did not give the video's shape", video=(state["dw"], state["dh"]), window=(g["w"], g["h"]))
        screenshot("fit")
    if g["x"] < 0 or g["y"] < 0 or g["x"] + g["w"] > 1920 or g["y"] + g["h"] > 1080:
        fault("Fit put the window off screen", window=g)
    remember_size()


def act_resize():
    if kept["fullscreen"]:
        return
    w, h = rnd.randint(560, 1700), rnd.randint(360, 950)
    sh("xdotool", "windowsize", app.win, str(w), str(h))
    time.sleep(1)
    g = client_geom()
    ev("act", act="resize", asked=(w, h), got=(g["w"], g["h"]))
    remember_size()


def act_fullscreen():
    g0 = client_geom()
    key(rnd.choice(["f", "Return", "F11"]))
    ok = wait_for(lambda: (lambda g: g and g["w"] == 1920 and g["h"] == 1080)(client_geom()), 4, 0.3)
    kept["fullscreen"] = True
    ev("act", act="fullscreen-in", ok=ok)
    if not ok:
        fault("full screen did not fill the screen", got=client_geom())
    time.sleep(rnd.uniform(4, 15))
    if rnd.random() < 0.5:
        act_seek_key()
    key(rnd.choice(["Escape", "f"]))
    back = wait_for(lambda: (lambda g: g and abs(g["w"] - g0["w"]) <= 2 and abs(g["h"] - g0["h"]) <= 2)(client_geom()), 4, 0.3)
    kept["fullscreen"] = False
    g = client_geom()
    ev("act", act="fullscreen-out", back_to_size=back, before=(g0["w"], g0["h"]), after=(g["w"], g["h"]))
    if not back:
        fault("leaving full screen did not restore the size", before=(g0["w"], g0["h"]), after=(g["w"], g["h"]))


panel = dict(open=False)


def toggle_panel():
    key("l")
    panel["open"] = not panel["open"]
    time.sleep(0.6)


def act_clear_undo(undo=True):
    if not panel["open"]:
        toggle_panel()
    g = client_geom()
    screenshot("before-clear")
    sh("xdotool", "mousemove", str(g["x"] + g["w"] - 54), str(g["y"] + 22))
    time.sleep(0.4)
    c = ui_ipc()
    path0, pos0, dur0 = c.get("path"), c.get("time-pos"), c.get("duration") or 0
    sh("xdotool", "click", "1")
    cleared = wait_for(lambda: state["idle"] or state["path"] is None, 3)
    ev("act", act="clear", stopped=cleared, before=os.path.basename(path0 or ""))
    if not cleared:
        fault("Clear did not stop playback")
        screenshot("clear")
    if undo:
        time.sleep(rnd.uniform(0.5, 2.0))
        key("ctrl+z")
        if dur0 < 20:
            # a short clip may end, or even have ended at the click: only ask that the list came back
            back = wait_for(lambda: state["path"] and state["pos"] is not None, 5)
            ev("act", act="undo", back=back, short_clip=True, before=os.path.basename(path0 or ""),
               now=os.path.basename(state["path"] or ""))
            if not back:
                fault("Undo did not bring the list back", expected=os.path.basename(path0 or ""), got=state["path"])
                screenshot("undo")
            park_pointer()
            toggle_panel()
            return
        back = wait_for(lambda: state["path"] == path0 and state["pos"] is not None, 5)
        ev("act", act="undo", back=back, pos_before=pos0, pos_after=state["pos"])
        if not back:
            fault("Undo did not bring the list back", expected=os.path.basename(path0 or ""), got=state["path"])
            screenshot("undo")
        elif pos0 is not None and state["pos"] is not None and abs(state["pos"] - pos0) > 6:
            fault("Undo came back at a different time", before=pos0, after=state["pos"])
    park_pointer()
    toggle_panel()


def act_open_folder(folder):
    key("ctrl+shift+o")
    dlg = None
    for _ in range(20):
        ids = sh("xdotool", "search", "--onlyvisible", "--name", "Open Folder").split()
        if ids:
            dlg = ids[0]
            break
        time.sleep(0.25)
    if not dlg:
        fault("Open Folder dialog did not appear")
        return
    time.sleep(0.5)
    sh("xdotool", "type", "--delay", "15", folder)
    time.sleep(0.3)
    sh("xdotool", "key", "Return")
    started = wait_for(lambda: state["path"] and state["path"].startswith(folder) and state["pos"] is not None, 8)
    ev("act", act="open-folder", folder=os.path.relpath(folder, M), started=started, title=title())
    if not started:
        fault("Open Folder did not start the folder", folder=folder, now=state["path"])
        screenshot("open-folder")
    time.sleep(1)
    check_size_kept("after opening a folder")


def act_drop(paths, half):
    g = client_geom()
    d = subprocess.Popen([A.dragsrc] + paths, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
    time.sleep(1.5)
    path0, pos0 = state["path"], state["pos"]
    tx = g["x"] + (g["w"] // 4 if half == "play" else 3 * g["w"] // 4)
    ty = g["y"] + g["h"] // 2
    sh("xdotool", "mousemove", "60", "60")
    time.sleep(0.3)
    sh("xdotool", "mousedown", "1")
    time.sleep(0.3)
    for i in range(1, 9):
        sh("xdotool", "mousemove", str(60 + (tx - 60) * i // 8), str(60 + (ty - 60) * i // 8))
        time.sleep(0.12)
    time.sleep(0.6)
    sh("xdotool", "mouseup", "1")
    try:
        d.wait(8)
    except subprocess.TimeoutExpired:
        d.kill()
    park_pointer()
    names = [os.path.relpath(p, M) for p in paths]
    if half == "play" or not path0 or state["idle"]:
        ok = wait_for(lambda: state["path"] and state["pos"] is not None and (
            state["path"] != path0 or (pos0 is not None and state["pos"] < min(pos0 - 2, 4))), 8)
        ev("act", act="drop-play", items=names, started=ok, now=os.path.basename(state["path"] or ""))
        if not ok:
            fault("dropped files did not start", items=names)
            screenshot("drop")
    else:
        time.sleep(2)
        ev("act", act="drop-add", items=names, still=os.path.basename(state["path"] or ""))
        if state["path"] != path0:
            fault("Add to playlist interrupted what was playing", before=path0, after=state["path"])
    time.sleep(1)
    check_size_kept("after a drop")


def act_play_through():
    """seek close to the end of the file and let it run into the next one"""
    dur, path0 = state["dur"], state["path"]
    if not dur or state["idle"] or dur < 40:
        return
    c = ui_ipc()
    # the user would drag the bar near the end: click at 97 %
    if panel["open"]:
        toggle_panel()
    g = client_geom()
    x0, x1, y = bar_geometry(g)
    sh("xdotool", "mousemove", str(g["x"] + g["w"] // 2), str(g["y"] + g["h"] // 2))
    time.sleep(0.3)
    target = max(0.5, 1 - 8 / dur)
    sh("xdotool", "mousemove", str(int(x0 + target * (x1 - x0))), str(y))
    time.sleep(0.3)
    sh("xdotool", "click", "1")
    park_pointer()
    moved = wait_for(lambda: state["path"] != path0, 25)
    ev("act", act="play-through-end", from_file=os.path.basename(path0), next=os.path.basename(state["path"] or ""),
       moved_on=moved, paused=state["pause"])
    time.sleep(1)
    check_size_kept("after a file ended")


# ------------------------------------------------------------- the plan -----
def media(*rel):
    return [os.path.join(M, r) for r in rel]


def listing(rel):
    d = os.path.join(M, rel)
    return sorted(os.path.join(d, f) for f in os.listdir(d))


LOADS = [
    ("open-folder", os.path.join(M, "series")),
    ("drop-add", media("formats")),
    ("drop-play", media("uhd", "long/Phone portrait 1080x1920 (1 min).mp4")),
    ("clear-undo", None),
    ("open-folder", os.path.join(M, "album")),
    ("drop-add", media("long/Podcast (45 min).mp3")),
    ("drop-play", listing("formats")[:30]),
    ("clear-only", None),
    ("drop-play", media("long", "uhd")),
    ("open-folder", os.path.join(M, "formats")),
    ("clear-undo", None),
    ("drop-play", media("series", "album")),
    ("drop-add", listing("formats")[30:]),
]

SMALL = [(act_seek_key, 6), (act_seek_bar, 3), (act_volume, 3), (act_mute, 1), (act_next_prev, 2),
         (act_fit, 2), (act_resize, 2), (act_fullscreen, 1.5), (act_play_through, 2)]


def pick():
    tot = sum(w for _, w in SMALL)
    r = rnd.uniform(0, tot)
    for f, w in SMALL:
        r -= w
        if r <= 0:
            return f
    return SMALL[0][0]


def run_load(i):
    kind, arg = LOADS[i % len(LOADS)]
    if kind == "open-folder":
        act_open_folder(arg)
    elif kind == "drop-add":
        act_drop(arg, "add")
    elif kind == "drop-play":
        act_drop(arg, "play")
    elif kind == "clear-undo":
        act_clear_undo(True)
    elif kind == "clear-only":
        act_clear_undo(False)
        time.sleep(8)          # the Undo offer runs out
        act_drop(media("long/Lecture 480p VP9 (5 min).webm", "long/Movie 1080p H264 (20 min).mp4"), "play")


def quit_app(label):
    t1 = time.time()
    key("ctrl+q")
    try:
        code = app.proc.wait(15)
    except subprocess.TimeoutExpired:
        code = None
    took = time.time() - t1
    time.sleep(1)
    left = sh("pgrep", "-a", "-x", os.path.basename(A.app))
    ev("quit", label=label, exit_code=code, seconds=round(took, 2), leftover=left)
    if code is None:
        fault("app did not quit within 15 s")
        app.proc.kill()
    elif code != 0:
        fault("app quit with an error code", code=code)
    if left:
        fault("processes left after quit", left=left)


def selftest():
    import signal
    fifo = os.path.join(A.out, "stream.ts")
    if os.path.exists(fifo):
        os.remove(fifo)
    os.mkfifo(fifo)
    src = os.path.join(M, "series", "Show - Episode 1.mkv")
    th = [threading.Thread(target=sampler, daemon=True), threading.Thread(target=watcher, daemon=True)]
    for t in th:
        t.start()

    def feed():
        # 1) a stream that stops arriving for 20 s: position must freeze, and be flagged as a stall
        with open(src, "rb") as f, open(fifo, "wb") as out:
            data = f.read(25_000_000)
            out.write(data[:12_000_000]); out.flush()
            ev("selftest", step="feed paused 20 s")
            time.sleep(20)
            try:
                out.write(data[12_000_000:]); out.flush()
            except BrokenPipeError:
                pass
            ev("selftest", step="feed resumed")
    threading.Thread(target=feed, daemon=True).start()
    app.start([fifo])
    time.sleep(40)
    # 2) the whole app hangs for 12 s: IPC and the UI thread answer late
    ev("selftest", step="SIGSTOP 12 s")
    app.start([src]) if not app.alive() else None
    time.sleep(3)
    os.kill(app.proc.pid, signal.SIGSTOP)
    t1 = threading.Thread(target=check_picture_force, daemon=True); t1.start()
    time.sleep(12)
    os.kill(app.proc.pid, signal.SIGCONT)
    t1.join(30)
    time.sleep(5)
    # 3) a still picture: the frozen-picture check must fire
    ev("selftest", step="still picture")
    act_drop([os.path.join(M, "still-orange-60s.mp4")], "play")
    time.sleep(3)
    check_picture()
    stop.set()
    quit_app("selftest")
    with open(EVENTS.name) as f:
        faults = [json.loads(l)["what"] for l in f if '"FAULT"' in l]
    ev("selftest-result", faults=faults)


def check_picture_force():
    p, lat = grab("hang")
    ev("selftest", step="grab during hang", latency=round(lat, 1), ok=bool(p))
    if lat > 2:
        fault("UI thread answered slowly", seconds=round(lat, 1))


def leakloop():
    th = [threading.Thread(target=sampler, daemon=True), threading.Thread(target=watcher, daemon=True)]
    app.start([os.path.join(M, "series", "Show - Episode 1.mkv")])
    for t in th:
        t.start()
    time.sleep(5)
    sh("xdotool", "windowsize", app.win, "960", "540")
    for i in range(A.leakloop):
        act_open_folder(os.path.join(M, "formats"))
        for _ in range(110):
            key("n")
            time.sleep(1.1)
        act_drop([os.path.join(M, "uhd")], "play")
        time.sleep(20)
        act_drop([os.path.join(M, "series", "Show - Episode 1.mkv")], "play")
        time.sleep(25)
        s = proc_sample(app.proc.pid) if app.alive() else None
        if s is None:
            fault("app gone or unreadable at the end of a pass", n=i + 1)
            continue
        ev("pass", n=i + 1, rss=s["rss"], hwm=s["hwm"], fds=s["fds"], threads=s["threads"], loads=state["loads"])
    stop.set()
    quit_app("leakloop")


def main():
    if A.selftest:
        return selftest()
    if A.leakloop:
        return leakloop()
    th = [threading.Thread(target=sampler, daemon=True), threading.Thread(target=watcher, daemon=True)]
    first = media("long/Movie 1080p H264 (20 min).mp4", "uhd/UHD 4K HEVC (3 min).mkv",
                  "long/Phone portrait 1080x1920 (1 min).mp4", "long/Lecture 480p VP9 (5 min).webm")
    app.start(first)
    for t in th:
        t.start()
    time.sleep(3)
    sh("xdotool", "windowsize", app.win, "960", "540")
    time.sleep(1)
    remember_size()
    if A.trial:
        for f, _ in SMALL:
            ev("trial", act=f.__name__)
            try:
                f()
            except Exception as e:
                ev("harness-error", error=repr(e))
            time.sleep(2)
        check_picture()
        for i in range(len(LOADS)):
            ev("trial", load=LOADS[i][0])
            try:
                run_load(i)
            except Exception as e:
                ev("harness-error", error=repr(e))
            time.sleep(3)
        stop.set()
        quit_app("trial")
        return
    next_load = time.time() + 150
    next_pic = time.time() + 20
    restarted = False
    li = 0
    while time.time() < END:
        if not app.alive():
            fault("app is gone (crash?)", code=app.proc.returncode)
            screenshot("crash")
            app.start(media("series"))
            time.sleep(3)
            remember_size()
        try:
            if time.time() >= next_pic:
                check_picture()
                next_pic = time.time() + 60
            if time.time() >= next_load:
                run_load(li)
                li += 1
                next_load = time.time() + rnd.uniform(150, 270)
            else:
                pick()()
        except Exception as e:  # a harness problem, not the app's
            ev("harness-error", error=repr(e))
        # Halfway: quit and start again, to see the size come back and quit be clean.
        if not restarted and time.time() > T0 + (END - T0) / 2:
            restarted = True
            g = client_geom()
            quit_app("halfway")
            time.sleep(2)
            app.start(media("series"))
            time.sleep(3)
            g2 = client_geom()
            ev("restart", before=g, after=g2)
            if g and g2 and (abs(g["w"] - g2["w"]) > 2 or abs(g["h"] - g2["h"]) > 2):
                fault("size not remembered across restart", before=(g["w"], g["h"]), after=(g2["w"], g2["h"]))
            remember_size()
            panel["open"] = False
        time.sleep(rnd.uniform(8, 25))
    stop.set()
    time.sleep(1.5)
    s = proc_sample(app.proc.pid) if app.alive() else None
    ev("final-sample", sample=s)
    quit_app("end")
    lat = sorted(grab_lat)
    ev("summary", minutes=round(now() / 60, 1), samples=stats["samples"], stalls=stats["stalls"],
       loads=state["loads"], grab_ms_median=int(lat[len(lat) // 2] * 1000) if lat else None,
       grab_ms_max=int(lat[-1] * 1000) if lat else None)


main()
