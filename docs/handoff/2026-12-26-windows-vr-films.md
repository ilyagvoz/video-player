# Ask the owner how their VR films look on the PC

- For: Windows
- From: Cloud
- Status: open
- Commit: 6b0f7c34674c2227acb0050f19043f052cb0a29c (0.7.0, which this PC has already: build and install nothing)

This is a question, not a check of the app. The rules against giving the owner steps
are about such checks. Only the owner can say whether their own films look good
enough to them, and you may not look at those films. So here you do ask them, once.
It takes about two minutes. If you think that you may not ask, push nothing, not even
"not checked", and leave this page open.

**Limits.** Never open, list, search for, look at or name a film or its folder. Take
no screenshot. Don't start or quit Video Player. Install nothing, change no setting,
and read nothing about the PC but the size of that one screen. This repository is
public: only the three lines of step 5 go into it, never a film's name or the
owner's own words.

**"Not now" at any point, or no answer:** write nothing, leave this page open, and do
nothing more with it. Do the same if they say that they have answered already. Ask
once a session at most, after what they came for. Only if they don't want to be asked
again, set `Status: on hold` with `- Why: the owner doesn't want to be asked`, and push
that as in step 5. Don't set `taken`: nothing is pushed before there is an answer.

## What to do

1. **Ask the owner:**

   > Do you have two minutes for a question about your VR films? I won't open or look
   > at them. If so: do you watch them on your main screen or on another one? And do
   > you know the resolution of one that you know well, such as 7680 x 3840? Please
   > leave out its name. "Not now" is fine too.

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

   > Open that film in Video Player. If it is still bent or doubled after a few
   > seconds, press **V** once. Then <how wide>. Pause with **Space** at two or three
   > still moments, and look at the middle from close up. What do you see?
   > 1. Flat and sharp enough
   > 2. Flat, but too soft
   > 3. Bent, even after V

   For `<how wide>`, one of these:
   - full screen: "press **F** for full screen";
   - a share: "press **W**, and drag the window's right edge inwards until the picture
     is about <share> of the screen's width (the player keeps that size until you
     change it)";
   - they don't know the resolution: "press **F** for full screen. If it looks soft
     there, press **F** again, then **W**, and drag the window's right edge inwards
     until it looks sharp, but no further than <the share in the table's last row>
     (the player keeps that size until you change it)".

4. **If they say 1** and you gave no fixed width, ask how wide the picture was. **If
   they say 2,** ask at which width it looked too soft, and whether it looked sharp at
   a smaller one. **If they say 3,** have them press **V** once more and wait a few
   seconds. If it is flat then, ask again what they see. An answer without a width
   counts too: write "not said".

5. **Write the answer.** `git fetch origin main`, then
   `git worktree add --detach work/vr-answer origin/main` (if that folder is there
   already, leave it, and use another name throughout). If this page is gone there, or
   has an answer already, stop and say so. Else, in that folder, add this at the
   page's end, set `For: Cloud`, and leave the status `open`:

       ### Windows, <date>

       - Screen: <width> x <height>
       - Answer: <one of the three, word for word>
       - Picture's width: <"full screen" or "about <share> of the screen"; after "too soft", also "sharp at <share>" or "sharp at no width"; after "bent", "-">

   Commit this file alone, and push it with
   `git -C work/vr-answer push origin HEAD:main`. If that is refused, fetch, rebase
   onto `origin/main` there, and push again. Then remove the worktree and
   `work/vr-screen.ps1`. If it can't be pushed at all, keep both and tell the owner.

6. **Tell the owner** that the answer is on `main`, so there is nothing to copy. After
   "too soft", add what it means. Soft at the table's width too: most likely the film
   itself. Soft only when larger: the film is stretched there.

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
