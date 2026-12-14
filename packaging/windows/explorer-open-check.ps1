<#
.SYNOPSIS
  Opens five selected video files with Windows' own Open command, as File
  Explorer does when you select them and press Enter, and says whether
  Video Player made them one list in name order; if not, how far apart
  Windows started the copies of the app.

.DESCRIPTION
  Explorer starts the app once per selected file (the installer's open
  command is "VideoPlayer.exe" "%1", MultiSelectModel=Player). The first
  copy keeps its window; the others hand their file to it and quit. The
  window waits a moment for those files and then opens them all as one
  list (src/ui/ExternalOpen.h). A copy that Windows starts after that
  moment arrives late: the first file has already started alone, and the
  late ones are added after it. Only a real Windows shell shows how far
  apart it starts the copies, so this check asks the shell itself.

  How: five copies of one short silent clip, named Part 1, Part 2,
  Part 3, Part 10 and Part 20 (.mp4; name order as Explorer shows them,
  and as the player sorts them), in a folder of their own. The shell's
  own context menu for the five, as Explorer builds it for a selection
  (IShellFolder::GetUIObjectOf), runs its default command, Open, once for
  all five (IContextMenu::InvokeCommand). Windows' default app for .mp4
  decides what runs: if that isn't this Video Player, the same shell menu
  is built with Video Player's own "Open with" entry (VideoPlayer.media,
  SHCreateDefaultContextMenu), which is what Explorer runs once Video
  Player is your default app for .mp4. Your default apps are never
  changed. The five are handed over last to first by name, so the
  player must put them in order itself.

  The app's own timing log (VP_STARTUP_LOG) says, for every copy, when it
  started, and, for the window, when it opened which files: one batch of
  five, played in name order, passes. The copies get this run's own
  settings folder (VP_SETTINGS_DIR) and their own single-instance key
  (VP_INSTANCE_KEY), so your player's settings and an open player are
  never touched, and they leave Windows' media keys and media pop-up to
  the app you listen with (VP_NO_SYSTEM_MEDIA_KEYS); a first probe (a small .cmd file opened the same way)
  shows that the shell passes them on. If it doesn't, nothing is opened,
  and the result is NOT TESTED. Only the check's own copies are counted
  and closed at the end (asked first, then ended after 10 s): those the
  shell started from this check's own process, and those whose command
  line names a file in this run's own Selected files folder (by its
  short or long name). A player you open meanwhile, on any other file, is
  neither counted nor closed, also if Windows gives it the id of a copy
  that has quit: before closing, a copy's start time must still match, or,
  for a later copy of the check's that got such an id, its command line,
  read again, must name a file in that Selected files folder. Each copy is
  held open (by its process handle) from before that check until it is
  closed, so its id can't pass to another player in between.

  Never hangs: the shell call has 20 s, the files 45 s, the close 10 s.
  Plain ASCII, for Windows PowerShell 5.1 (the C# part is C# 5).

.PARAMETER AppExe
  The installed VideoPlayer.exe.

.PARAMETER Clip
  A short video without sound (the kit's window-test\data\h264_640x360.mp4:
  1 s, 640x360, H.264).

.PARAMETER WorkDir
  A folder for the copies and logs (made if missing; emptied first).
  Default: a new folder in the temp folder, removed at the end.

.PARAMETER ResultFile
  Where to write the result: first line PASS, FAIL or NOT TESTED, a tab,
  and one line saying why; then any "note: " lines.

.OUTPUTS
  Exit code 0 PASS, 1 FAIL, 2 NOT TESTED, 3 the check itself failed.
#>
param(
    [string]$AppExe = '',
    [string]$Clip = '',
    [string]$WorkDir = '',
    [string]$ResultFile = '',
    [int]$ShellSeconds = 20,
    [int]$FilesSeconds = 45
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

# The names, in the order Explorer shows them and the player must play them.
$NameOrder = @('Part 1.mp4', 'Part 2.mp4', 'Part 3.mp4', 'Part 10.mp4', 'Part 20.mp4')
$ProgId = 'VideoPlayer.media'

# ---- the C# part: the shell call, a watch on the app's processes, and the
# reading of the app's timing log. tests/packaging/explorer_open_test.py
# compiles this same text (as C# 5) and runs its log reader on real logs.
$ExplorerOpenSource = @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;

namespace VideoPlayerCheck {

[ComImport, Guid("000214E6-0000-0000-C000-000000000046"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IShellFolder {
    [PreserveSig] int ParseDisplayName(IntPtr hwnd, IntPtr pbc, [MarshalAs(UnmanagedType.LPWStr)] string name, IntPtr pchEaten, out IntPtr ppidl, IntPtr pdwAttributes);
    [PreserveSig] int EnumObjects(IntPtr hwnd, int grfFlags, out IntPtr ppenumIDList);
    [PreserveSig] int BindToObject(IntPtr pidl, IntPtr pbc, ref Guid riid, out IntPtr ppv);
    [PreserveSig] int BindToStorage(IntPtr pidl, IntPtr pbc, ref Guid riid, out IntPtr ppv);
    [PreserveSig] int CompareIDs(IntPtr lParam, IntPtr pidl1, IntPtr pidl2);
    [PreserveSig] int CreateViewObject(IntPtr hwndOwner, ref Guid riid, out IntPtr ppv);
    [PreserveSig] int GetAttributesOf(uint cidl, IntPtr apidl, ref uint rgfInOut);
    [PreserveSig] int GetUIObjectOf(IntPtr hwndOwner, uint cidl, IntPtr apidl, ref Guid riid, IntPtr rgfReserved, out IntPtr ppv);
    [PreserveSig] int GetDisplayNameOf(IntPtr pidl, uint uFlags, IntPtr pName);
    [PreserveSig] int SetNameOf(IntPtr hwnd, IntPtr pidl, [MarshalAs(UnmanagedType.LPWStr)] string pszName, uint uFlags, out IntPtr ppidlOut);
}

[ComImport, Guid("000214E4-0000-0000-C000-000000000046"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IContextMenu {
    [PreserveSig] int QueryContextMenu(IntPtr hmenu, uint indexMenu, uint idCmdFirst, uint idCmdLast, uint uFlags);
    [PreserveSig] int InvokeCommand(ref CMINVOKECOMMANDINFOEX pici);
    [PreserveSig] int GetCommandString(UIntPtr idCmd, uint uType, IntPtr pReserved, IntPtr pszName, uint cchMax);
}

[StructLayout(LayoutKind.Sequential)]
struct POINT { public int x; public int y; }

[StructLayout(LayoutKind.Sequential)]
struct CMINVOKECOMMANDINFOEX {
    public int cbSize;
    public uint fMask;
    public IntPtr hwnd;
    [MarshalAs(UnmanagedType.LPStr)] public string lpVerb;
    [MarshalAs(UnmanagedType.LPStr)] public string lpParameters;
    [MarshalAs(UnmanagedType.LPStr)] public string lpDirectory;
    public int nShow;
    public uint dwHotKey;
    public IntPtr hIcon;
    [MarshalAs(UnmanagedType.LPStr)] public string lpTitle;
    [MarshalAs(UnmanagedType.LPWStr)] public string lpVerbW;
    [MarshalAs(UnmanagedType.LPWStr)] public string lpParametersW;
    [MarshalAs(UnmanagedType.LPWStr)] public string lpDirectoryW;
    [MarshalAs(UnmanagedType.LPWStr)] public string lpTitleW;
    public POINT ptInvoke;
}

[StructLayout(LayoutKind.Sequential)]
struct DEFCONTEXTMENU {
    public IntPtr hwnd;
    public IntPtr pcmcb;
    public IntPtr pidlFolder;
    public IntPtr psf;
    public uint cidl;
    public IntPtr apidl;
    public IntPtr punkAssociationInfo;
    public uint cKeys;
    public IntPtr aKeys;
}

public static class ExplorerOpen {
    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    static extern int SHParseDisplayName(string pszName, IntPtr pbc, out IntPtr ppidl, uint sfgaoIn, out uint psfgaoOut);
    [DllImport("shell32.dll")]
    static extern int SHBindToParent(IntPtr pidl, ref Guid riid, out IntPtr ppv, out IntPtr ppidlLast);
    [DllImport("shell32.dll")]
    static extern int SHCreateDefaultContextMenu(ref DEFCONTEXTMENU pdcm, ref Guid riid, out IntPtr ppv);
    [DllImport("shell32.dll")]
    static extern void ILFree(IntPtr pidl);
    [DllImport("user32.dll")]
    static extern IntPtr CreatePopupMenu();
    [DllImport("user32.dll")]
    static extern bool DestroyMenu(IntPtr hMenu);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode)]
    static extern int RegOpenKeyExW(IntPtr hKey, string lpSubKey, uint ulOptions, int samDesired, out IntPtr phkResult);
    [DllImport("advapi32.dll")]
    static extern int RegCloseKey(IntPtr hKey);
    [DllImport("shlwapi.dll", CharSet = CharSet.Unicode)]
    static extern int AssocQueryStringW(uint flags, int str, string pszAssoc, string pszExtra, StringBuilder pszOut, ref uint pcchOut);

    static readonly IntPtr HKEY_CLASSES_ROOT = new IntPtr(unchecked((int)0x80000000));
    const int KEY_READ = 0x20019;
    const uint CMF_DEFAULTONLY = 0x1;
    const uint CMIC_MASK_NOASYNC = 0x100;
    const uint CMIC_MASK_FLAG_NO_UI = 0x400;
    const uint CMIC_MASK_UNICODE = 0x4000;
    const int SW_SHOWNORMAL = 1;
    static Guid IID_IShellFolder = new Guid("000214E6-0000-0000-C000-000000000046");
    static Guid IID_IContextMenu = new Guid("000214E4-0000-0000-C000-000000000046");

    // What Windows runs for "open" on a file type (the person's default app
    // counts), as AssocQueryString finds it: ASSOCSTR_EXECUTABLE (2) or
    // ASSOCSTR_FRIENDLYAPPNAME (4). Empty if it finds none.
    public static string Association(string extension, int what) {
        uint size = 1024;
        StringBuilder sb = new StringBuilder((int)size);
        // ASSOCF_NOTRUNCATE (0x20) | ASSOCF_INIT_IGNOREUNKNOWN (0x400)
        int hr = AssocQueryStringW(0x20 | 0x400, what, extension, "open", sb, ref size);
        if (hr != 0 && size > 1024 && size < 70000) {
            // Too long for the first buffer (E_POINTER): size now says how long.
            sb = new StringBuilder((int)size);
            hr = AssocQueryStringW(0x20 | 0x400, what, extension, "open", sb, ref size);
        }
        return hr == 0 ? sb.ToString() : "";
    }

    // Runs the shell's Open on the files, all at once, as Explorer does for
    // a selection: the shell folder's own context menu for them (the
    // person's default app decides), or, with a ProgID, the shell's default
    // context menu built on that ProgID's registry key. On a thread of its
    // own (STA, as the shell wants), at most timeoutMs: returns "" when
    // the shell's call returned success, else why not.
    public static string Open(string[] paths, string progId, int timeoutMs) {
        string result = "the shell call did not return within " + (timeoutMs / 1000) + " s";
        string[] box = new string[] { null };
        Thread t = new Thread(delegate() {
            try { box[0] = OpenOnThisThread(paths, progId); }
            catch (Exception e) { box[0] = e.GetType().Name + ": " + e.Message; }
        });
        t.IsBackground = true;
        t.SetApartmentState(ApartmentState.STA);
        t.Start();
        if (t.Join(timeoutMs)) result = box[0];
        return result;
    }

    static string Hr(int hr) { return "0x" + hr.ToString("X8"); }

    static string OpenOnThisThread(string[] paths, string progId) {
        int n = paths.Length;
        IntPtr[] full = new IntPtr[n];
        IntPtr[] child = new IntPtr[n];
        IntPtr psfPtr = IntPtr.Zero;
        IntPtr apidl = IntPtr.Zero;
        IntPtr cmPtr = IntPtr.Zero;
        IntPtr hkey = IntPtr.Zero;
        IntPtr aKeys = IntPtr.Zero;
        IntPtr menu = IntPtr.Zero;
        try {
            for (int i = 0; i < n; i++) {
                uint attrs;
                int hr = SHParseDisplayName(paths[i], IntPtr.Zero, out full[i], 0, out attrs);
                if (hr != 0) return "the shell could not find " + paths[i] + " (" + Hr(hr) + ")";
                IntPtr ppv, last;
                hr = SHBindToParent(full[i], ref IID_IShellFolder, out ppv, out last);
                if (hr != 0) return "the shell could not open the folder of " + paths[i] + " (" + Hr(hr) + ")";
                child[i] = last;
                if (i == 0) psfPtr = ppv; else Marshal.Release(ppv);
            }
            apidl = Marshal.AllocHGlobal(IntPtr.Size * n);
            for (int i = 0; i < n; i++) Marshal.WriteIntPtr(apidl, i * IntPtr.Size, child[i]);
            if (progId == null || progId.Length == 0) {
                IShellFolder psf = (IShellFolder)Marshal.GetTypedObjectForIUnknown(psfPtr, typeof(IShellFolder));
                int hr = psf.GetUIObjectOf(IntPtr.Zero, (uint)n, apidl, ref IID_IContextMenu, IntPtr.Zero, out cmPtr);
                if (hr != 0) return "the shell gave no menu for the " + n + " files (GetUIObjectOf, " + Hr(hr) + ")";
            } else {
                int rc = RegOpenKeyExW(HKEY_CLASSES_ROOT, progId, 0, KEY_READ, out hkey);
                if (rc != 0) return "no " + progId + " in the registry (error " + rc + ")";
                aKeys = Marshal.AllocHGlobal(IntPtr.Size);
                Marshal.WriteIntPtr(aKeys, hkey);
                DEFCONTEXTMENU dcm = new DEFCONTEXTMENU();
                dcm.psf = psfPtr;
                dcm.cidl = (uint)n;
                dcm.apidl = apidl;
                dcm.cKeys = 1;
                dcm.aKeys = aKeys;
                int hr = SHCreateDefaultContextMenu(ref dcm, ref IID_IContextMenu, out cmPtr);
                if (hr != 0) return "the shell made no menu with " + progId + " (SHCreateDefaultContextMenu, " + Hr(hr) + ")";
            }
            IContextMenu cm = (IContextMenu)Marshal.GetTypedObjectForIUnknown(cmPtr, typeof(IContextMenu));
            menu = CreatePopupMenu();
            int qr = cm.QueryContextMenu(menu, 0, 1, 0x7FFF, CMF_DEFAULTONLY);
            if (qr < 0) return "the shell's menu for the files failed to load (QueryContextMenu, " + Hr(qr) + ")";
            CMINVOKECOMMANDINFOEX ici = new CMINVOKECOMMANDINFOEX();
            ici.cbSize = Marshal.SizeOf(typeof(CMINVOKECOMMANDINFOEX));
            // Wait until every file is handed on; no message boxes.
            ici.fMask = CMIC_MASK_UNICODE | CMIC_MASK_NOASYNC | CMIC_MASK_FLAG_NO_UI;
            ici.lpVerb = "open";
            ici.lpVerbW = "open";
            ici.nShow = SW_SHOWNORMAL;
            int ir = cm.InvokeCommand(ref ici);
            if (ir != 0) return "the shell's Open for the files failed (InvokeCommand, " + Hr(ir) + ")";
            return "";
        } finally {
            if (menu != IntPtr.Zero) DestroyMenu(menu);
            if (cmPtr != IntPtr.Zero) Marshal.Release(cmPtr);
            if (psfPtr != IntPtr.Zero) Marshal.Release(psfPtr);
            if (apidl != IntPtr.Zero) Marshal.FreeHGlobal(apidl);
            if (aKeys != IntPtr.Zero) Marshal.FreeHGlobal(aKeys);
            if (hkey != IntPtr.Zero) RegCloseKey(hkey);
            for (int i = 0; i < n; i++) if (full[i] != IntPtr.Zero) ILFree(full[i]);
        }
    }
}

// Notes each process of a name that starts while it watches, with the
// time Windows created it, the process that started it and its command
// line: the copies that hand their file over live only a moment, so it
// looks every 5 ms.
public sealed class ProcessWatch {
    readonly string name;
    readonly Dictionary<int, DateTime> seen = new Dictionary<int, DateTime>();
    readonly Dictionary<int, string> paths = new Dictionary<int, string>();
    readonly Dictionary<int, int> parents = new Dictionary<int, int>();
    readonly Dictionary<int, string> commandLines = new Dictionary<int, string>();
    readonly DateTime from;
    volatile bool stop;
    Thread thread;

    public ProcessWatch(string processName) {
        name = processName;
        from = DateTime.Now.AddSeconds(-1);
        foreach (Process p in Process.GetProcessesByName(name)) {
            try { seen[p.Id] = DateTime.MinValue; } catch { }   // there before: never counted
        }
        thread = new Thread(Run);
        thread.IsBackground = true;
        thread.Start();
    }

    void Run() {
        while (!stop) {
            foreach (Process p in Process.GetProcessesByName(name)) {
                try {
                    lock (seen) {
                        if (seen.ContainsKey(p.Id)) continue;
                        DateTime start = p.StartTime;
                        seen[p.Id] = start >= from ? start : DateTime.MinValue;
                    }
                    string path = null;
                    try { path = p.MainModule.FileName; } catch { }
                    int parent = ParentPid(p.Id);
                    string commandLine = CommandLineNow(p.Id);
                    lock (seen) { paths[p.Id] = path; parents[p.Id] = parent; commandLines[p.Id] = commandLine; }
                } catch { }
            }
            Thread.Sleep(5);
        }
    }

    public void Stop() { stop = true; thread.Join(2000); }

    // The processes that started while it watched, oldest first.
    public int[] Ids() {
        List<KeyValuePair<int, DateTime>> list = new List<KeyValuePair<int, DateTime>>();
        lock (seen) {
            foreach (KeyValuePair<int, DateTime> kv in seen) if (kv.Value != DateTime.MinValue) list.Add(kv);
        }
        list.Sort(delegate(KeyValuePair<int, DateTime> a, KeyValuePair<int, DateTime> b) { return a.Value.CompareTo(b.Value); });
        int[] ids = new int[list.Count];
        for (int i = 0; i < ids.Length; i++) ids[i] = list[i].Key;
        return ids;
    }

    // Their start times, in ms after the first, oldest first.
    public double[] StartOffsets() {
        int[] ids = Ids();
        double[] ms = new double[ids.Length];
        lock (seen) {
            for (int i = 0; i < ids.Length; i++) ms[i] = (seen[ids[i]] - seen[ids[0]]).TotalMilliseconds;
        }
        return ms;
    }

    // The process that started it (-1: unknown). The shell's Open, called
    // from this script, starts the copies from this script's own process;
    // a player the person opens meanwhile comes from Explorer instead.
    public int ParentOf(int id) {
        lock (seen) { int p; return parents.TryGetValue(id, out p) ? p : -1; }
    }

    // The start times of these, in ms after the first of them.
    public double[] StartOffsetsOf(int[] ids) {
        double[] ms = new double[ids.Length];
        lock (seen) {
            for (int i = 0; i < ids.Length; i++) ms[i] = (seen[ids[i]] - seen[ids[0]]).TotalMilliseconds;
        }
        return ms;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct PROCESSENTRY32W {
        public uint dwSize; public uint cntUsage; public uint th32ProcessID; public IntPtr th32DefaultHeapID;
        public uint th32ModuleID; public uint cntThreads; public uint th32ParentProcessID; public int pcPriClassBase;
        public uint dwFlags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] public string szExeFile;
    }
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern IntPtr CreateToolhelp32Snapshot(uint flags, uint pid);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    static extern bool Process32FirstW(IntPtr snapshot, ref PROCESSENTRY32W entry);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    static extern bool Process32NextW(IntPtr snapshot, ref PROCESSENTRY32W entry);
    [DllImport("kernel32.dll")]
    static extern bool CloseHandle(IntPtr handle);

    static int ParentPid(int pid) {
        IntPtr snap = CreateToolhelp32Snapshot(2, 0);   // TH32CS_SNAPPROCESS
        if (snap == IntPtr.Zero || snap == new IntPtr(-1)) return -1;
        try {
            PROCESSENTRY32W e = new PROCESSENTRY32W();
            e.dwSize = (uint)Marshal.SizeOf(typeof(PROCESSENTRY32W));
            for (bool ok = Process32FirstW(snap, ref e); ok; ok = Process32NextW(snap, ref e)) {
                if (e.th32ProcessID == (uint)pid) return (int)e.th32ParentProcessID;
            }
            return -1;
        } finally { CloseHandle(snap); }
    }

    public string PathOf(int id) {
        lock (seen) { string p; return paths.TryGetValue(id, out p) ? p : null; }
    }

    // Its command line as noted when it started (null: unknown).
    public string CommandLineOf(int id) {
        lock (seen) { string c; return commandLines.TryGetValue(id, out c) ? c : null; }
    }

    // A command line read later, from Windows' own process list
    // (Win32_Process), for a copy that still runs: it wins over the one
    // noted at the start, which a copy that quits at once may not have.
    public void NoteCommandLine(int id, string commandLine) {
        if (string.IsNullOrEmpty(commandLine)) return;
        lock (seen) { if (seen.ContainsKey(id)) commandLines[id] = commandLine; }
    }

    // Notes a process as if the watch had seen it start (start: when
    // Windows created it). For the step's tests, which have no Windows.
    public void Record(int id, DateTime start, int parent, string path, string commandLine) {
        lock (seen) { seen[id] = start; paths[id] = path; parents[id] = parent; commandLines[id] = commandLine; }
    }

    // The check's own copies, oldest first: those that the process self
    // (this check) started, and those whose command line names a file in
    // one of folders (this run's own "Selected files" folder, by its long
    // and short name), in case the shell handed the Open to another
    // process. A player that someone opens meanwhile has neither: it is
    // never counted, and never closed.
    public int[] Own(int self, string[] folders) {
        int[] ids = Ids();
        List<int> own = new List<int>();
        foreach (int id in ids) {
            if (ParentOf(id) == self || NamesFileIn(CommandLineOf(id), folders)) own.Add(id);
        }
        return own.ToArray();
    }

    // Whether a command line names a file inside one of these folders.
    public static bool NamesFileIn(string commandLine, string[] folders) {
        if (string.IsNullOrEmpty(commandLine) || folders == null) return false;
        string line = commandLine.Replace('/', '\\');
        foreach (string f in folders) {
            if (string.IsNullOrEmpty(f)) continue;
            string dir = f.Replace('/', '\\').TrimEnd('\\') + "\\";
            if (dir.Length < 4) continue;   // never a whole drive
            int at = 0;
            while ((at = line.IndexOf(dir, at, StringComparison.OrdinalIgnoreCase)) >= 0) {
                int after = at + dir.Length;   // a file's name must follow, not only the folder
                if (after < line.Length && line[after] != '"' && line[after] != ' ') return true;
                at = after;
            }
        }
        return false;
    }

    // Whether the process now running with this id is the one the watch saw
    // start (start: when Windows created the one running now). Windows hands
    // a freed id to a new process, so a copy that quit may have left its id
    // to a player someone opened later: that one is never the check's.
    public bool SameStart(int id, DateTime start) {
        lock (seen) {
            DateTime s;
            if (!seen.TryGetValue(id, out s)) return false;   // never seen: not the check's
            return Math.Abs((start - s).TotalMilliseconds) < 1.0;
        }
    }

    // Whether the process now running with this id (start: when Windows
    // created it) is still one of the check's own copies, to count its
    // window and to close it: the very one the watch saw start, or a later
    // copy that Windows gave the id of an earlier one of the check's copies
    // that had quit (one that handed its file over): the watch never saw
    // that one start, so its command line, read again now from that very
    // process, must name a file in one of folders (this run's own
    // "Selected files" folder). Any other process on a reused id, like a
    // player someone opens meanwhile on another file, is never the check's.
    public bool StillOwnNow(int id, DateTime start, string[] folders) {
        if (SameStart(id, start)) return true;
        lock (seen) {
            DateTime s;
            if (!seen.TryGetValue(id, out s) || s == DateTime.MinValue) return false;   // never one that started while it watched
            if ((start - s).TotalMilliseconds < 1.0) return false;                          // not a later process
        }
        string commandLine = null;
        try { commandLine = CommandLineReader(id, start); } catch { }
        return NamesFileIn(commandLine, folders);
    }

    // Reads the command line of the process running with an id, if Windows
    // created it at that start (else null). The step's tests, which have no
    // Windows, put a stand-in here.
    public Func<int, DateTime, string> CommandLineReader = CommandLineIfStartedAt;

    // Gets the process now running with an id, not yet held (Get-Process
    // -Id: Windows may still give the id to another process). The step's
    // tests, which have no Windows, put a stand-in here.
    public Func<int, ICopy> CopyOpener = ProcessCopy.Open;

    // The process running with this id now, held open before anything about
    // it is read: from then on Windows can't give the id to another process,
    // so the start time read next, the check that it is still the check's
    // own, and the close all act on that one process. Null if it can't be
    // held (gone, or access denied, like a player run as administrator):
    // then it is left alone.
    ICopy Hold(int id) {
        ICopy c = null;
        try {
            c = CopyOpener(id);
            if (c == null) return null;
            c.Hold();
            return c;
        } catch {
            if (c != null) { try { c.Release(); } catch { } }
            return null;
        }
    }

    // How many of these copies have a window of their own now, counting
    // only those still the check's own (StillOwnNow), each held open from
    // the check through the look at its window.
    public int WindowedOwn(int[] ids, string[] folders) {
        int n = 0;
        foreach (int id in ids) {
            ICopy c = Hold(id);
            if (c == null) continue;
            try {
                if (StillOwnNow(id, c.Start, folders) && c.HasWindow) n++;
            } catch {
            } finally {
                try { c.Release(); } catch { }
            }
        }
        return n;
    }

    // Closes the check's own copies among these ids: each is held open
    // first, then must be the app (if its path can be read) and still the
    // check's own (StillOwnNow), and is then asked to close, and ended
    // after waitMs, through that same held process. A copy that quits after
    // the check leaves its id held, so a player opened meanwhile can't get
    // it and is never asked to close or ended. Every hold is let go at the end.
    public CloseResult CloseOwn(int[] ids, string appExe, string[] folders, int waitMs) {
        List<ICopy> held = new List<ICopy>();
        CloseResult r = new CloseResult();
        try {
            foreach (int id in ids) {
                ICopy c = Hold(id);
                if (c == null) continue;
                bool keep = false;
                try {
                    string path = c.Path;
                    keep = (path == null || SamePath(path, appExe)) && StillOwnNow(id, c.Start, folders);
                } catch { }
                if (keep) held.Add(c); else { try { c.Release(); } catch { } }
            }
            r.Closed = held.Count;
            foreach (ICopy c in held) { try { c.CloseWindow(); } catch { } }
            foreach (ICopy c in held) {
                try { if (!c.WaitForExit(waitMs)) { c.Kill(); r.Killed++; } } catch { }
            }
        } finally {
            foreach (ICopy c in held) { try { c.Release(); } catch { } }
        }
        return r;
    }

    // As the script's Same-Path: full paths, case ignored, no trailing "\".
    public static bool SamePath(string a, string b) {
        if (string.IsNullOrEmpty(a) || string.IsNullOrEmpty(b)) return false;
        try { a = System.IO.Path.GetFullPath(a); b = System.IO.Path.GetFullPath(b); } catch { }
        return string.Equals(a.TrimEnd('\\'), b.TrimEnd('\\'), StringComparison.OrdinalIgnoreCase);
    }

    // The command line of the process now running with this id, if it is the
    // one Windows created at start: both are read through one handle, which
    // keeps the id from passing on meanwhile, so the line is never another
    // process's. Else null. (Process.StartTime is this creation time too.)
    public static string CommandLineIfStartedAt(int pid, DateTime start) {
        IntPtr h = IntPtr.Zero;
        try {
            h = OpenProcess(0x1000, false, pid);   // PROCESS_QUERY_LIMITED_INFORMATION
            if (h == IntPtr.Zero) return null;
            long created, exited, kernel, user;
            if (!GetProcessTimes(h, out created, out exited, out kernel, out user)) return null;
            if (Math.Abs((DateTime.FromFileTime(created) - start).TotalMilliseconds) >= 1.0) return null;
            return CommandLineOfHandle(h);
        } catch {
            return null;
        } finally {
            if (h != IntPtr.Zero) CloseHandle(h);
        }
    }
    [DllImport("kernel32.dll")]
    static extern bool GetProcessTimes(IntPtr process, out long creation, out long exit, out long kernel, out long user);

    // A folder's names to look for in a command line: as given, its short
    // (8.3) and its long name, each once. The temp folder can be given by
    // its short name (C:\Users\FIRSTN~1\...), and the shell hands a file
    // over by its long name.
    public static string[] FolderNames(string path, string shortName, string longName) {
        List<string> names = new List<string>();
        foreach (string n in new string[] { path, shortName, longName }) {
            if (string.IsNullOrEmpty(n)) continue;
            bool known = false;
            foreach (string k in names) if (string.Equals(k.TrimEnd('\\'), n.TrimEnd('\\'), StringComparison.OrdinalIgnoreCase)) known = true;
            if (!known) names.Add(n);
        }
        return names.ToArray();
    }

    // Windows' long name of a path, or null.
    public static string LongPath(string path) {
        try {
            StringBuilder sb = new StringBuilder(1024);
            int n = GetLongPathNameW(path, sb, sb.Capacity);
            return n > 0 && n < sb.Capacity ? sb.ToString() : null;
        } catch { return null; }
    }
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    static extern int GetLongPathNameW(string shortPath, StringBuilder longPath, int size);

    // Windows' short (8.3) name of a path, or null.
    public static string ShortPath(string path) {
        try {
            StringBuilder sb = new StringBuilder(1024);
            int n = GetShortPathNameW(path, sb, sb.Capacity);
            return n > 0 && n < sb.Capacity ? sb.ToString() : null;
        } catch { return null; }
    }
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    static extern int GetShortPathNameW(string longPath, StringBuilder shortPath, int size);

    // A process's command line (Windows 8.1 and later), or null.
    [DllImport("kernel32.dll")]
    static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
    [DllImport("ntdll.dll")]
    static extern int NtQueryInformationProcess(IntPtr process, int infoClass, IntPtr info, int length, out int returned);

    static string CommandLineNow(int pid) {
        IntPtr h = IntPtr.Zero;
        try {
            h = OpenProcess(0x1000, false, pid);   // PROCESS_QUERY_LIMITED_INFORMATION
            if (h == IntPtr.Zero) return null;
            return CommandLineOfHandle(h);
        } catch {
            return null;
        } finally {
            if (h != IntPtr.Zero) CloseHandle(h);
        }
    }

    static string CommandLineOfHandle(IntPtr h) {
        IntPtr buf = IntPtr.Zero;
        try {
            int size = 0;
            NtQueryInformationProcess(h, 60, IntPtr.Zero, 0, out size);   // ProcessCommandLineInformation
            if (size <= 0 || size > 1 << 20) return null;
            buf = Marshal.AllocHGlobal(size);
            if (NtQueryInformationProcess(h, 60, buf, size, out size) != 0) return null;
            int bytes = Marshal.ReadInt16(buf) & 0xFFFF;              // UNICODE_STRING.Length
            IntPtr text = Marshal.ReadIntPtr(buf, IntPtr.Size);       // .Buffer, after Length, MaximumLength and padding
            if (text == IntPtr.Zero || bytes == 0) return null;
            return Marshal.PtrToStringUni(text, bytes / 2);
        } catch {
            return null;
        } finally {
            if (buf != IntPtr.Zero) Marshal.FreeHGlobal(buf);
        }
    }
}

// One process of the player, as the step closes it: held open from the
// moment it is got, so that every later call acts on that same process.
public interface ICopy {
    void Hold();              // keeps the process open: its id can't pass on until Release
    DateTime Start { get; }   // when Windows created it
    string Path { get; }      // its program file (null: unknown)
    bool HasWindow { get; }
    void CloseWindow();
    bool WaitForExit(int ms);
    void Kill();
    void Release();
}

// What CloseOwn did: copies asked to close, and how many of those were ended.
public sealed class CloseResult {
    public int Closed;
    public int Killed;
}

// A real process. Process.GetProcessById keeps no handle: each call on it
// would open the process again by its id, which Windows may have given to
// another process by then. Reading Handle opens it once and keeps it, and
// StartTime, WaitForExit and Kill then go through that handle; MainModule
// and the main window are found by the id, which the held handle keeps.
public sealed class ProcessCopy : ICopy {
    readonly Process p;
    ProcessCopy(Process process) { p = process; }
    public static ICopy Open(int id) { return new ProcessCopy(Process.GetProcessById(id)); }
    public void Hold() {
        IntPtr held = p.Handle;   // throws if gone, or if access is denied: then left alone
        if (held == IntPtr.Zero) throw new InvalidOperationException("no handle");
    }
    public DateTime Start { get { return p.StartTime; } }
    public string Path { get { try { return p.MainModule.FileName; } catch { return null; } } }   // as PowerShell's Path: null if unreadable
    public bool HasWindow { get { return p.MainWindowHandle != IntPtr.Zero; } }
    public void CloseWindow() { p.CloseMainWindow(); }
    public bool WaitForExit(int ms) { return p.WaitForExit(ms); }
    public void Kill() { p.Kill(); }
    public void Release() { p.Dispose(); }
}

// What the app's timing log (VP_STARTUP_LOG) says about one open of
// several files. Each line: "vp.startup: <ms since main()> ms (<ms since
// 1970>): <step>[: <detail>]"; every copy of the app writes to the file.
public sealed class TraceReading {
    public int Starts;            // copies that started ("Qt started")
    public double[] StartMs;      // when each began its main(), ms after the first, in order
    public int Windows;           // copies that kept a window ("single-instance check done")
    public int Batches;           // "batch complete" lines
    public List<int> BatchSizes = new List<int>();     // the "open: N item(s)" after each (-1: none)
    public List<int> BatchParts = new List<int>();     // the copies' messages in each (one file each from Explorer)
    public List<double> BatchAtMs = new List<double>(); // when, ms after the first start
    public List<string> Played = new List<string>();   // file names asked of mpv after the first batch, in order
    public int Awaited = 0;       // files to see played before the reading is final (0: not known yet)
    public string Verdict = "";   // PASS, FAIL or "" (not enough yet)
    public string Detail = "";

    static readonly Regex Line = new Regex(@"^vp\.startup: (-?[0-9]+(?:\.[0-9]+)?) ms \(([0-9]+)\): (.*)$");
    static readonly Regex OpenLine = new Regex(@"^open: ([0-9]+) item\(s\)$");
    static readonly Regex AskedLine = new Regex(@"^file asked of mpv(?: \(opened ahead\))?: (.+)$");

    static string Leaf(string path) {
        int i = Math.Max(path.LastIndexOf('/'), path.LastIndexOf('\\'));
        return i >= 0 ? path.Substring(i + 1) : path;
    }

    static string Ms(double ms) { return ((int)Math.Round(ms)).ToString(CultureInfo.InvariantCulture); }
    static string Secs(double ms) { return (ms / 1000.0).ToString("0.00", CultureInfo.InvariantCulture); }

    // How far apart the copies started: "within 63 ms (14, 16, 17, 16 ms apart)".
    public static string Spread(double[] ms) {
        if (ms == null || ms.Length == 0) return "no copy started";
        if (ms.Length == 1) return "one copy only";
        List<string> gaps = new List<string>();
        for (int i = 1; i < ms.Length; i++) gaps.Add(Ms(ms[i] - ms[i - 1]));
        return "within " + Ms(ms[ms.Length - 1] - ms[0]) + " ms (" + string.Join(", ", gaps.ToArray()) + " ms apart)";
    }

    // lines: the log; expected: the file names in name order; created: the
    // copies' start times as Windows recorded them (ms after the first), or
    // null: then the times the copies' own code began are used.
    public static TraceReading Read(string[] lines, string[] expected, double[] created) {
        TraceReading r = new TraceReading();
        List<double> mains = new List<double>();
        double firstWall = -1;
        bool afterBatch = false;
        bool wantOpen = false;
        double anyStart = -1;   // earliest copy start any line implies
        int waits = 0;
        foreach (string raw in lines) {
            Match m = Line.Match((raw ?? "").TrimEnd('\r', '\n'));
            if (!m.Success) continue;
            double ms = double.Parse(m.Groups[1].Value, CultureInfo.InvariantCulture);
            double wall = double.Parse(m.Groups[2].Value, CultureInfo.InvariantCulture);
            string step = m.Groups[3].Value;
            if (ms >= 0 && (anyStart < 0 || wall - ms < anyStart)) anyStart = wall - ms;
            if (step == "Qt started") {
                r.Starts++;
                mains.Add(wall - ms);
            } else if (step == "single-instance check done") {
                r.Windows++;
            } else if (step.StartsWith("files from outside wait for the rest of their batch")) {
                waits++;
            } else if (step == "batch complete") {
                r.Batches++;
                r.BatchSizes.Add(-1);
                r.BatchParts.Add(waits);
                waits = 0;
                r.BatchAtMs.Add(wall);
                afterBatch = true;
                wantOpen = true;
            } else if (wantOpen && OpenLine.IsMatch(step)) {
                r.BatchSizes[r.BatchSizes.Count - 1] = int.Parse(OpenLine.Match(step).Groups[1].Value, CultureInfo.InvariantCulture);
                wantOpen = false;
            } else if (afterBatch && AskedLine.IsMatch(step)) {
                r.Played.Add(Leaf(AskedLine.Match(step).Groups[1].Value));
            }
        }
        mains.Sort();
        // If the "Qt started" lines were lost, any line's own clock still says when its copy began.
        firstWall = mains.Count > 0 ? Math.Min(mains[0], anyStart) : anyStart;
        r.StartMs = new double[mains.Count];
        for (int i = 0; i < mains.Count; i++) r.StartMs[i] = mains[i] - firstWall;
        for (int i = 0; i < r.BatchAtMs.Count; i++) r.BatchAtMs[i] = r.BatchAtMs[i] - firstWall;

        // Several copies appending to one log at once can overwrite each
        // other's lines on Windows (seen under Wine: 5 copies, 1 "Qt started"
        // left), so the copies Windows itself saw start count first.
        int copies = Math.Max(r.Starts, created != null ? created.Length : 0);
        bool byWindows = created != null && created.Length > 1;
        string spread = byWindows
            ? "Windows started the " + created.Length + " copies " + Spread(created)
            : (r.Starts > 1 ? "the " + r.Starts + " copies began " + Spread(r.StartMs)
                            : (copies == 1 ? "one copy started" : ""));
        string tail = spread.Length > 0 ? "; " + spread : "";
        int n = expected.Length;
        List<string> firstPlayed = new List<string>();
        foreach (string p in r.Played) { if (firstPlayed.Count < n) firstPlayed.Add(p); }
        string playedText = string.Join(", ", firstPlayed.ToArray());

        bool traced = r.Starts > 0 || r.Windows > 0 || r.Batches > 0;
        if (!traced) {
            r.Detail = copies == 0 ? "no copy of the player started (nothing in its timing log)"
                                   : "the player wrote nothing to its timing log" + tail;
            return r;
        }
        if (r.Windows > 1) {
            r.Verdict = "FAIL";
            r.Detail = r.Windows + " copies opened a window each, instead of handing their files to one" + tail;
            return r;
        }
        if (r.Batches > 1) {
            List<string> parts = new List<string>();
            for (int i = 0; i < r.Batches; i++) {
                int files = r.BatchSizes[i] >= 0 ? r.BatchSizes[i] : r.BatchParts[i];
                parts.Add(files + " at " + Secs(r.BatchAtMs[i]) + " s");
            }
            r.Verdict = "FAIL";
            r.Detail = "not one list: the player opened the files in " + r.Batches + " parts (" + string.Join(", then ", parts.ToArray()) +
                       " after the first start), so the first played alone for a moment" + tail;
            return r;
        }
        int listed = r.Batches == 1 ? r.BatchSizes[0] : -1;
        if (listed < 0) { r.Detail = "the player has not opened the files yet" + tail; return r; }
        // Wanted: this many played before the reading is final.
        r.Awaited = Math.Max(1, Math.Min(listed, n));
        if (listed != n) {
            r.Verdict = "FAIL";
            r.Detail = (copies < n ? "only " + copies + " of " + n + " copies started, and the player listed " : "one list, but of ") +
                       listed + " file(s), not " + n + (playedText.Length > 0 ? " (played: " + playedText + ")" : "") +
                       tail;
            return r;
        }
        for (int i = 0; i < firstPlayed.Count; i++) {
            if (!string.Equals(firstPlayed[i], expected[i], StringComparison.OrdinalIgnoreCase)) {
                r.Verdict = "FAIL";
                r.Detail = "one list, but not in name order: it played " + playedText + tail;
                return r;
            }
        }
        if (firstPlayed.Count < n) { r.Detail = "one list; played so far: " + (playedText.Length > 0 ? playedText : "none") + tail; return r; }
        r.Verdict = "PASS";
        r.Detail = "one list of " + n + " in name order (" + playedText + "), each played in turn" + tail;
        return r;
    }
}
}
'@

$Result = $null
$Notes = New-Object System.Collections.ArrayList
function Done($verdict, $why) {
    $script:Result = @($verdict, $why)
    throw 'VP_EXPLORER_DONE'
}

# The copies this check started: those the shell started from this
# script's own process, and those whose command line names a file in this
# run's own "Selected files" folder (if the shell handed the Open to another
# process). Any other copy of the player that starts meanwhile, like one you
# open yourself, is neither counted nor closed. The watch notes each copy's
# parent, start time and command line the moment it starts: the copies that
# hand their file over live only a moment.
$OwnFolders = @()
function Own-Ids($watch) {
    return @($watch.Own($PID, [string[]]$script:OwnFolders))
}

# The same, for closing: the command lines of the copies still running, read
# again from Windows' own process list, win over those noted at the start.
function Own-Now($watch) {
    try {
        foreach ($p in @(Get-CimInstance Win32_Process -Filter "Name='VideoPlayer.exe'" -ErrorAction Stop)) {
            $watch.NoteCommandLine([int]$p.ProcessId, [string]$p.CommandLine)
        }
    } catch { }
    return @(Own-Ids $watch)
}

# Counting their windows, and closing them: each copy is held open (its
# process handle) before anything about it is read, and it counts or is
# closed only if it is still one of the check's own (ProcessWatch.StillOwnNow:
# the very process the watch saw start, or a later copy of the check's that
# Windows gave the id of one that had quit, whose command line, read again
# from that process, names a file in this run's own Selected files folder).
# The close goes through that same held process: a copy that quits after the
# check keeps its id held, so a player you open meanwhile can't get it.
function Windowed-Own($watch, $ids) {
    return $watch.WindowedOwn([int[]]@($ids), [string[]]$script:OwnFolders)
}
function Close-Own($watch, $ids, $appExe, $waitMs) {
    return $watch.CloseOwn([int[]]@($ids), [string]$appExe, [string[]]$script:OwnFolders, [int]$waitMs)
}

function Read-Shared($path) {
    try {
        $fs = New-Object System.IO.FileStream($path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read,
            ([System.IO.FileShare]::ReadWrite -bor [System.IO.FileShare]::Delete))
        try { return (New-Object System.IO.StreamReader($fs, [System.Text.Encoding]::UTF8)).ReadToEnd() } finally { $fs.Dispose() }
    } catch { return '' }
}

function Same-Path($a, $b) {
    if (-not $a -or -not $b) { return $false }
    try { $a = [System.IO.Path]::GetFullPath($a); $b = [System.IO.Path]::GetFullPath($b) } catch { }
    return [string]::Equals($a.TrimEnd('\'), $b.TrimEnd('\'), [System.StringComparison]::OrdinalIgnoreCase)
}

$ownWork = $false
$watch = $null
$started = @()
$envNames = 'VP_STARTUP_LOG', 'VP_INSTANCE_KEY', 'VP_SETTINGS_DIR', 'VP_PLAIN_OPEN', 'VP_EXPLORER_PROBE', 'VP_NO_SYSTEM_MEDIA_KEYS'
$envBefore = @{}
foreach ($e in $envNames) { $envBefore[$e] = [Environment]::GetEnvironmentVariable($e) }
$exitCode = 3

try {
    if ($env:OS -ne 'Windows_NT') { Done 'NOT TESTED' 'this is not Windows' }
    if (-not $AppExe -or -not (Test-Path -LiteralPath $AppExe)) { Done 'FAIL' "no app at $AppExe" }
    if (-not $Clip -or -not (Test-Path -LiteralPath $Clip)) { Done 'FAIL' "no sample clip at $Clip" }
    $AppExe = (Resolve-Path -LiteralPath $AppExe).ProviderPath
    if (-not $WorkDir) {
        $WorkDir = Join-Path ([System.IO.Path]::GetTempPath()) ('vp-explorer-' + [guid]::NewGuid())
        $ownWork = $true
    }
    if (Test-Path -LiteralPath $WorkDir) { Remove-Item -Recurse -Force -LiteralPath $WorkDir }
    New-Item -ItemType Directory -Force $WorkDir | Out-Null
    $WorkDir = (Resolve-Path -LiteralPath $WorkDir).ProviderPath

    try {
        if (-not ('VideoPlayerCheck.ExplorerOpen' -as [type])) { Add-Type -TypeDefinition $ExplorerOpenSource -IgnoreWarnings }
    } catch { Done 'NOT TESTED' "could not compile its shell call on this PC ($($_.Exception.Message))" }

    # The files: five copies of one clip (same size, so the player's
    # biggest-first order leaves name order), made out of name order.
    $sel = Join-Path $WorkDir 'Selected files'
    [void][System.IO.Directory]::CreateDirectory($sel)
    # A copy is the check's if it names a file in here (by any of its names:
    # as given, short or long; the temp folder may be given by its short name).
    $OwnFolders = @([VideoPlayerCheck.ProcessWatch]::FolderNames($sel,
        [VideoPlayerCheck.ProcessWatch]::ShortPath($sel), [VideoPlayerCheck.ProcessWatch]::LongPath($sel)))
    foreach ($name in 'Part 3.mp4', 'Part 10.mp4', 'Part 1.mp4', 'Part 20.mp4', 'Part 2.mp4') {
        [System.IO.File]::Copy($Clip, (Join-Path $sel $name), $true)
    }
    # Handed to the shell last to first by name.
    $paths = @($NameOrder | ForEach-Object { Join-Path $sel $_ })
    [array]::Reverse($paths)

    # What Explorer's Open runs for .mp4 on this PC.
    $defaultExe = [VideoPlayerCheck.ExplorerOpen]::Association('.mp4', 2)
    $defaultApp = [VideoPlayerCheck.ExplorerOpen]::Association('.mp4', 4)
    Write-Host "Explorer opens .mp4 with: $(if ($defaultExe) { "$defaultApp ($defaultExe)" } else { '(none found)' })"
    if (Same-Path $defaultExe $AppExe) {
        $route = ''
        $how = 'Explorer''s Open (Video Player is this PC''s default app for .mp4)'
    } else {
        $cmd = ''
        try { $cmd = (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\$ProgId\shell\open\command" -ErrorAction Stop).'(default)' } catch { }
        if (-not $cmd -or "$cmd".IndexOf($AppExe, [System.StringComparison]::OrdinalIgnoreCase) -lt 0) {
            Done 'NOT TESTED' ("Explorer opens .mp4 files with $(if ($defaultApp) { $defaultApp } else { 'another app' }) on this PC, " +
                'and this Video Player has no "Open with" entry, so Explorer''s Open never reaches it')
        }
        $route = $ProgId
        $who = if ($defaultApp) { $defaultApp } else { 'another app' }
        $how = "the shell's Open with Video Player's own entry, as Explorer runs it once Video Player is the default app for .mp4 (here .mp4 opens with $who)"
    }
    Write-Host "Opening the 5 files through $how"

    # This run's own settings, timing log and single-instance key, for the
    # copies the shell starts (they inherit this process's environment).
    $trace = Join-Path $WorkDir 'timing.log'
    $settings = Join-Path $WorkDir 'settings'
    [void][System.IO.Directory]::CreateDirectory($settings)
    $env:VP_STARTUP_LOG = $trace
    $env:VP_INSTANCE_KEY = 'vp-explorer-check-' + [guid]::NewGuid()
    $env:VP_SETTINGS_DIR = $settings
    # Windows' media keys and media pop-up stay with the app you listen with.
    $env:VP_NO_SYSTEM_MEDIA_KEYS = '1'
    Remove-Item env:VP_PLAIN_OPEN -ErrorAction SilentlyContinue

    # The probe: a .cmd file opened the same way writes what it was given.
    $probeDir = Join-Path $WorkDir 'probe'
    [void][System.IO.Directory]::CreateDirectory($probeDir)
    $token = [guid]::NewGuid().ToString()
    $env:VP_EXPLORER_PROBE = $token
    $probeOut = Join-Path $probeDir 'probe-said.txt'
    Set-Content -LiteralPath (Join-Path $probeDir 'probe.cmd') -Encoding ASCII -Value @(
        '@echo off', '>"%~dp0probe-said.txt" echo %VP_EXPLORER_PROBE% %VP_INSTANCE_KEY%')
    $why = [VideoPlayerCheck.ExplorerOpen]::Open(@((Join-Path $probeDir 'probe.cmd')), '', $ShellSeconds * 1000)
    if ($why) { Done 'NOT TESTED' "the shell's Open did not run a probe file ($why), so the videos were not opened" }
    $said = ''
    $t0 = Get-Date
    while (((Get-Date) - $t0).TotalSeconds -lt 15) {
        $said = (Read-Shared $probeOut).Trim()
        if ($said) { break }
        Start-Sleep -Milliseconds 100
    }
    if (-not $said) { Done 'NOT TESTED' 'a probe file opened by the shell wrote nothing within 15 s (is cmd.exe blocked here?), so the videos were not opened' }
    if ($said -ne "$token $($env:VP_INSTANCE_KEY)") {
        Done 'NOT TESTED' 'the shell''s Open does not pass this check''s settings folder on to what it starts, so the videos were not opened (your player''s settings stay untouched)'
    }
    Remove-Item env:VP_EXPLORER_PROBE -ErrorAction SilentlyContinue
    Write-Host 'The shell passes this run''s own settings folder on.'

    # The open.
    $watch = New-Object VideoPlayerCheck.ProcessWatch 'VideoPlayer'
    $tOpen = Get-Date
    $why = [VideoPlayerCheck.ExplorerOpen]::Open([string[]]$paths, $route, $ShellSeconds * 1000)
    if ($why) {
        Start-Sleep -Seconds 2   # anything it started yet is closed below
        Done 'NOT TESTED' "the shell's Open for the 5 files did not run ($why)"
    }
    $tShellDone = ((Get-Date) - $tOpen).TotalMilliseconds
    Write-Host ('The shell handed the files on in {0:N0} ms.' -f $tShellDone)

    # Until the files of the list have played (1 s each), or 45 s; 1.5 s
    # more for any part of the selection that comes late.
    $reading = $null
    $settled = $null
    while (((Get-Date) - $tOpen).TotalSeconds -lt $FilesSeconds) {
        $lines = (Read-Shared $trace) -split "`n"
        $reading = [VideoPlayerCheck.TraceReading]::Read([string[]]$lines, [string[]]$NameOrder, $null)
        $enough = (($reading.Batches -gt 1) -or ($reading.Windows -gt 1) -or
                   ($reading.Awaited -gt 0 -and $reading.Played.Count -ge $reading.Awaited))
        if ($enough) {
            if (-not $settled) { $settled = Get-Date }
            elseif (((Get-Date) - $settled).TotalSeconds -ge 1.5) { break }
        }
        Start-Sleep -Milliseconds 200
    }
    $watch.Stop()
    $ids = @(Own-Ids $watch)
    $started = $ids
    $byFile = @($ids | Where-Object { $watch.ParentOf($_) -ne $PID })
    if ($byFile.Count) {
        [void]$Notes.Add("note: Explorer open: the shell started $($byFile.Count) of the copies from another process than this check's; they counted as the check's because their command line names a file of its own Selected files folder")
    }
    $notOurs = @($watch.Ids() | Where-Object { $ids -notcontains $_ })
    $unknown = @($notOurs | Where-Object { -not $watch.CommandLineOf($_) }).Count
    $others = $notOurs.Count - $unknown
    if ($others -gt 0) {
        [void]$Notes.Add("note: Explorer open: $others other Video Player process(es) started meanwhile, not on this check's files; they were neither counted nor closed")
    }
    if ($unknown -gt 0) {
        [void]$Notes.Add("note: Explorer open: $unknown Video Player process(es) quit before their command line could be read; they were not counted")
    }
    $ours = @($ids | Where-Object { $p = $watch.PathOf($_); -not $p -or (Same-Path $p $AppExe) })
    $created = $null
    $offsets = @()
    if ($ids.Count) { $offsets = @($watch.StartOffsetsOf([int[]]$ids)) }
    if ($ours.Count -eq $ids.Count) { $created = [double[]]$offsets }
    $lines = (Read-Shared $trace) -split "`n"
    $reading = [VideoPlayerCheck.TraceReading]::Read([string[]]$lines, [string[]]$NameOrder, $created)
    Write-Host '  The app''s timing log:'
    $lines | Where-Object { $_ -match 'Qt started|single-instance|batch complete|open: |file asked|wait for the rest' } | ForEach-Object { Write-Host "    $($_.Trim())" }
    Write-Host "  Copies Windows started: $($ids.Count) (ms after the first: $((@($offsets) | ForEach-Object { [int]$_ }) -join ', '))"
    [void]$Notes.Add("note: Explorer open: through $how")
    # The log can lose a copy's lines (copies writing at once overwrite each
    # other's on Windows), so the windows on screen are counted too.
    $windowed = [int](Windowed-Own $watch $ours)
    Write-Host "  Copies with a window of their own now: $windowed"
    if ($windowed -gt 1 -and $reading.Verdict -ne 'FAIL') {
        Done 'FAIL' "$windowed copies of the player have a window each, instead of handing their files to one"
    }
    if ($reading.Verdict -eq 'PASS') { Done 'PASS' $reading.Detail }
    if ($reading.Verdict -eq 'FAIL') { Done 'FAIL' $reading.Detail }
    Done 'FAIL' "within $FilesSeconds s: $($reading.Detail)"
} catch {
    if ("$_" -ne 'VP_EXPLORER_DONE') {
        $Result = @('ERROR', "stopped by an error at line $($_.InvocationInfo.ScriptLineNumber): $_")
    }
} finally {
    if ($watch) { try { $watch.Stop() } catch { } ; $started = @(Own-Now $watch) }
    # The copies this check started: asked to close (the window saves its
    # size to this run's own settings), then ended after 10 s. Each is held
    # open from the check that it is the check's own through its close, so
    # the close never reaches another process that Windows gave the same id
    # (like a player you opened since).
    $closed = 0
    $killed = 0
    if ($watch -and $started.Count) {
        try {
            $r = Close-Own $watch $started $AppExe 10000
            $closed = $r.Closed
            $killed = $r.Killed
        } catch { }
    }
    if ($closed -and $Result -and $Result[0] -eq 'PASS') {
        # Closed by its window, the app saved its size: in this run's own
        # settings, never yours.
        $saved = @(Get-ChildItem -LiteralPath (Join-Path $WorkDir 'settings') -Recurse -File -ErrorAction SilentlyContinue |
                   Where-Object { (Get-Content -LiteralPath $_.FullName -Raw -ErrorAction SilentlyContinue) -match '\[window\]' })
        if ($killed) {
            [void]$Notes.Add("note: Explorer open: the player's window did not close when asked, so it was ended after 10 s")
        } elseif (-not $saved.Count) {
            $Result = @('FAIL', "$($Result[1]); but the player saved its window size outside this run's own settings folder")
        }
    }
    foreach ($e in $envNames) { [Environment]::SetEnvironmentVariable($e, $envBefore[$e]) }
    if ($ownWork -and $WorkDir) { Remove-Item -Recurse -Force -LiteralPath $WorkDir -ErrorAction SilentlyContinue }
}

if (-not $Result) { $Result = @('ERROR', 'ended without a result') }
$verdict = $Result[0]
$line = "$verdict`t$($Result[1])"
Write-Host "$verdict -- $($Result[1])"
if ($ResultFile) {
    $out = @($line) + @($Notes)
    [System.IO.File]::WriteAllLines($ResultFile, [string[]]$out, (New-Object System.Text.UTF8Encoding($false)))
}
switch ($verdict) { 'PASS' { exit 0 } 'FAIL' { exit 1 } 'NOT TESTED' { exit 2 } default { exit 3 } }
