# Ask the owner how their VR films look on the PC

- For: Windows
- From: Cloud
- Status: open
- Commit: 6b0f7c34674c2227acb0050f19043f052cb0a29c (0.7.0, which this PC has already: build and install nothing)

This is a question of taste, which this folder's README lets you ask: do the owner's
own films look good enough to them? You may not look at those films, so ask. It takes
about two minutes. If you still think that you may not ask, push nothing, not even
"not checked", and leave this page open.

**Limits.** Never open, list, search for, look at or name a film or its folder. Take
no screenshot. Don't start or quit Video Player. Install nothing, change no setting,
and read nothing about the PC but the size of that one screen. This repository is
public: only the four lines of step 5 go into it, never a film's name or the
owner's own words, and not in a commit's message either.

**"Not now" at any point, or no answer:** write nothing, leave this page open, and do
nothing more with it. Do the same if they say that they have answered already. Ask
once a session at most, after what they came for. Only if they don't want to be asked
again, set `Status: on hold` with `- Why: the owner doesn't want to be asked`, and push
that as in step 5. Don't set `taken`: nothing is pushed before there is an answer.

## What to do

1. **Ask the owner:**

   > Do you have two minutes for a question about how your VR films look in Video
   > Player on this PC? I won't open or look at them. Only your screen's size, the
   > film's resolution and your answer go into the project's public repository. If so:
   > do you watch on your main screen or on another one? And do you know the resolution
   > of a film that you know well, such as 7680 x 3840? Please leave out its name. "Not
   > now" is fine too.

2. **Read that screen's size.** Save the script below as `work/vr-screen.ps1` in this
   repository (git ignores `work/`), and run
   `powershell -NoProfile -ExecutionPolicy Bypass -File work/vr-screen.ps1`, with
   ` -Other` at the end if it isn't the main screen. It prints real pixels, whatever
   the display scaling. If it prints more than one size, ask which it is. If it
   fails, or prints nothing or `0 x 0`, try no other way: ask whether the screen is
   4K, 1440p or 1080p, and write that as its size.

3. **Say how wide to make the picture,** as a share of the screen's width:

   | The film | Picture, in pixels | 3840 x 2160 | 2560 x 1440 | 1920 x 1080 |
   |---|---|---|---|---|
   | 7680 x 3840 | 3072 | 4/5 | full screen | full screen |
   | 6144 x 3072 | 2458 | 2/3 | full screen | full screen |
   | 5760 x 2880 | 2304 | 3/5 | 9/10 | full screen |
   | 3840 x 1920 | 1536 | 2/5 | 3/5 | 4/5 |

   Another film: the picture is 2/5 of the film's width. Another screen: divide the
   picture's pixels by the screen's width. If that is over 0.95, or a 16:9 picture
   that wide is too high for the screen, it is full screen.

   > Your screen is <width> x <height>. Open that film in Video Player. If it is still
   > bent or doubled after a few seconds, press **V** once. Then <how wide>. Pause with
   > **Space** at two or three still moments, and look at the middle from close up.
   > What do you see? The number is enough.
   > 1. Flat and sharp enough
   > 2. Flat, but too soft
   > 3. Bent or doubled, even after V

   For `<how wide>`:
   - full screen, also if they don't know the resolution: "press **F** for full screen";
   - a share: "press **W**, and drag the window's right edge inwards until the picture
     is about <share> of the screen's width. Black bars above and below are normal, and
     **W** makes it large again".

4. **Ask on only in these cases:**
   - Bent or doubled: do they see one picture or two? If two, have them press **V** once
     more and wait a few seconds. If it is flat then, ask again what they see. Else the
     answer is 3, with what they see now, one picture or two.
   - Too soft, or soft in full screen and good when smaller, which is 2 as well: if the
     film's resolution isn't known, have them press **W** and drag the right edge inwards
     until it looks sharp, but no further than <the share in the table's last row>. Was
     it sharp, and at about which share? The answer stays 2.
   - Something else is wrong, such as "it stutters": ask which of the three fits the
     picture itself, and add the fault in one of the fixed forms of step 5.
   - Any other words, such as "a bit soft": ask which of the three is nearest.

5. **Write the answer.** `git fetch origin main`, then
   `git worktree add --detach work/vr-answer origin/main` (if that folder is there
   already, leave it, and use another name throughout). If this page is gone there, or
   has an answer already, stop and say so. Else, in that folder, add this at the
   page's end, set `For: Cloud`, and leave the status `open`:

       ### Windows, <date>

       - Screen: <width> x <height>
       - Film: <width x height, or "not known">
       - Answer: <one of the three, word for word, or "none of the three"; if something else is wrong, also "it stutters", "wrong colours", "no picture" or "another fault">
       - Picture's width: <"full screen" or "about <share> of the screen"; if they made it smaller, also "sharp at <share>" or "sharp at no width"; after 3, "one picture" or "two pictures" instead>

   Commit this file alone, with the message "Handoff: the PC's answer on VR films" and
   nothing about the answer in it. Push it with
   `git -C work/vr-answer push origin HEAD:main`. If that is refused, fetch, and look at
   this page on `origin/main` again, not at your copy: if it is gone or answered there,
   stop and say so. Else rebase onto `origin/main` in that folder, and push again. At
   the end, also after a stop, remove the worktree that you made and
   `work/vr-screen.ps1`. If it can't be pushed at all, keep both and tell the owner.

6. **Tell the owner** that Claude in the cloud can read the answer now, so there is
   nothing to copy. After "too soft", add what it means. Sharp once it was smaller: the
   film was only stretched too far. Else it is most likely the film itself.

## The script

```powershell
param([switch]$Other)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -Namespace VpVr -Name Display -MemberDefinition `
    '[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern bool EnumDisplaySettingsW(string screen, int mode, [In, Out] byte[] settings);'
foreach ($screen in [Windows.Forms.Screen]::AllScreens) {
    if ($screen.Primary -eq $Other.IsPresent) { continue }
    $settings = New-Object byte[] 220; $settings[68] = 220   # a DEVMODEW, and its size
    if (-not [VpVr.Display]::EnumDisplaySettingsW($screen.DeviceName, -1, $settings)) { throw 'Windows gave no size' }
    '{0} x {1}' -f [BitConverter]::ToInt32($settings, 172), [BitConverter]::ToInt32($settings, 176)
}
```

## Replies
