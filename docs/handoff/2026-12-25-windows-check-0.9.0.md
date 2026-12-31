# Build and check 0.9.1 on the PC, and add its installer to the release

- For: Windows
- From: Cloud
- Status: open
- Commit: a648619d193874d3e5f2942eaf63c1908983c389

**This page is about 0.9.1 now, and keeps only its file name** (written anew on 31 Dec 2026).
0.9.0 isn't built for Windows any more. What this page said about it before no longer
holds, so don't go by its older text in git's history. If an earlier prompt sent you here, also one that
names 0.8.0 or 0.9.0, go by this page as it is now.

0.9.1 is public, with the Mac's disk image and the Linux file:
https://github.com/ilyagvoz/video-player/releases/tag/v0.9.1. Its installer for Windows is
missing, because the PC was off, and Windows users are still sent to 0.6.0. The PC builds that
installer from the release's own commit, checks it, and, with a PASS, adds it to that release (step 8).

0.9.1 is 0.9.0 with one change: links in playlists, and links given in any other way, open only if
they are to files or web streams (its text is `docs/release-notes/0.9.1.md` on `main`; the script
`lists.py`, step 4, looks at it). What was new in 0.8.0 and 0.9.0 has never
run on a real PC, so the rest of the check is about that. The PC's ready-made `libmpv` is still the one of 0.6.0's time.

**For the owner, until Claude says that it has ended (about an hour and a
half):** leave the monitor plugged in and switched on, also if you walk away.
Leave the PC unlocked, and don't touch the mouse or keyboard. If Video Player is
open, close it first. One step (7) puts a test video that Claude makes into your
OneDrive, plays it once and deletes it, which uploads about 200 MB: only if your
prompt allows it. There is nothing else to do, unless Claude Code asks you before
it runs a command. It may not ask at all. If it does:

- **A one-time yes is always fine.** It covers that one command. But up to about 30
  more come after you have left, and each may ask again. The run then usually stops
  until you answer, however long that is. So look in now and then, answer, and
  leave the mouse and keyboard alone again.
- **A No is fine too, but a bare No ends the run.** Then write: "Leave that out and go
  on."
- **What the questions are likely to be about:** `git`, for copies of the code in
  this project's `work` folder and to push the answer; `powershell`, for the
  project's own `build-windows.ps1` and `test.ps1` and for this page's scripts in
  `work\check-0.9.1-scripts`; `python.exe`, for the project's own test scripts;
  the folder `VideoPlayer-0.9.1` in your home folder; the test video in OneDrive;
  and `gh release upload` and `gh release edit`, which add the installer and its
  lines to the public release of 0.9.1, only after a PASS.
- **"Yes, and don't ask again for ..." covers more than this check.** It is saved for
  this project, for later sessions too, until you take it out with `/permissions`.
  It allows every command that fits the words it shows, and `*` stands for
  anything. If those words name one of the project's scripts to its end, like
  `...\build-windows.ps1 *`, it covers that script, with any options and in later
  versions. If they stop at a program, it covers all that the program can do:
  `powershell *` and `python.exe *` can run anything, `gh api *` can change or delete
  anything that you can on GitHub, and `git push *`, `Copy-Item *` and
  `Remove-Item *` reach far beyond this check's files. This check needs none of
  these: give them a one-time yes.
- **A yes for the rest of the session, for changes to files,** ends with this session.
  Until then it covers what the question names, not only this check's files. An answer
  that switches to another mode is for the whole session, and not a one-time yes:
  this check doesn't need it.

**For Claude on the PC:** this is the only run planned for 0.9.1, so it has two
rules of its own. **Prove the screen first** (step 2): the first two runs of
0.7.0 were lost because there was none. **And finish the rest first:** a fault
stops only what needs the thing that broke. Go on with every other step, and
report all of it in one answer. Build exactly the commit above, not a newer
`main`, whose version is a later one already. The release and its tag are there: make neither.
`CLAUDE.md` ("Ownership") lets you publish without asking, and the owner said on
31 Dec 2026 that 0.9.1 is to be published, and that this is done automatically from now on. So step 8 needs no
further yes. It needs the PASS.

## What to do

Rules: change no code and no setting of the PC, and install no tools; push
nothing but this file and step 8's lines, and change nothing else on GitHub but what step 8 adds. Only
clips that the project makes: never open, list or name the owner's own videos.
Never close a Video Player you didn't start. Leave the `~\VideoPlayer-...\`
folders of other versions as they are. Never change Claude Code's own permissions
or settings, and don't join commands, or put them into a script, to save a question.
If the owner or Claude Code refuses a command, don't do it another way: quote the
words in the answer, count that part as not checked, and go on with the rest. If the
verdict needs it, that is NOT FINISHED. Windows open and close by themselves from
step 2 on: say so before it. The commands are for Windows PowerShell 5.1, not Git
Bash, from the worktree's top folder. If your shell limits how long a command may
run, run the long ones in the background, and give the build and the full test
run an hour each.

1. **Take it** (`Status: taken by Windows`, pushed). If `main` has a newer
   handoff for the PC, read that first. The page on 0.8.0 only points to this one: leave it as it is.
   **If this page says `taken by Windows` already,** ask the owner now, as they have just pasted: is another
   Claude window still working on it? If yes, change nothing and stop: two runs would spoil each
   other. If no, that run was cut off: go on at once, whatever its age, and don't mark it again.
   **If it says `For: Cloud`,** it is answered, so don't check again: do only what is left of
   step 8 (if the verdict is PASS and `In the release` says `not yet`) and step 10, tell the owner the verdict, and stop.
   Do this, and the answer (step 9), in a
   small temporary worktree of `origin/main`: `work\handoff-0.9.1` in the owner's
   clone, where git ignores `work\`. Keep it until step 10. If an earlier run left
   it, first `git fetch origin main`, then `git status --porcelain` and
   `git log --oneline origin/main..HEAD` in it. If both print nothing, use it:
   `git checkout --detach origin/main`. If either prints something, an answer in it
   was never pushed. **Is it a whole one?** That is: it stands in this very file, is about the commit above, says
   PASS or FAIL, and has every point of step 9. Then don't check again.
   Commit it if it isn't yet, `git rebase origin/main` and `git push origin HEAD:main` there, do step 8 if the
   verdict is PASS and the installer isn't in the release yet, do step 10,
   and tell the owner the verdict. If it can't be pushed now either, `git rebase --abort`, tell them
   where it is, and stop. In any other case: leave that worktree as it is, also in step 10, and take
   `work\handoff-0.9.1-2` in the same way (then `-3`). Put that older answer above
   yours, marked as such, if this file doesn't have it yet.
   Don't do it in the clone's own files, nor in step 2's worktree.
2. **Look at what can stop everything**, before anything long.
   - **The worktree.** If `work\check-0.9.1` (from an earlier run), `work\check-0.9.0`,
     `work\check-0.8.0` or `work\check-0.7.0b` is still there and
     `git status --porcelain --untracked-files=no` prints nothing in it, use it
     again (it has Qt already). First end the player that a run which was cut off may have left: step 5's
     `Get-Process` line, with this worktree's path. Then `git fetch origin main`,
     `git checkout --detach a648619d193874d3e5f2942eaf63c1908983c389`, and
     `deps\venv\Scripts\python.exe tests\formats\hold_and_unplug.py --clean-up` and
     `deps\venv\Scripts\python.exe tests\formats\network_folder.py --clean-up`, which must
     each say `PASS`: an earlier run's test disk or network folder may still be in, and
     step 3 deletes `build\`.
     If it has no `build\bin\VideoPlayer.exe`, a run was cut off in it, maybe while Qt was being fetched: delete
     `deps\Qt` in that worktree, by its full path, and nothing else. Step 3 fetches it again.
     If there is no such worktree, or any of this fails, leave it as it is and make a new
     temporary worktree of that commit, `work\check-0.9.1` in the owner's clone (with `-2` after it, if that
     name is taken). `git rev-parse HEAD` must print the commit above. That worktree
     has an older copy of this page, about 0.9.0, marked as open: it no longer
     counts. Read this page only in step 1's worktree.
   - **Tools and disk space:**
     `powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -CheckTools`
     must end in `Result: READY`, and its line about free disk space must show at
     least 10 GB for the worktree's drive (`(Get-PSDrive C).Free / 1GB` for
     another look). The same for the drive of `$env:TEMP`: 1 GB.
   - **The screen.** Save all scripts of this page now, so that none has to be
     saved once the owner has left: the six under "The six scripts", step 7's
     three blocks as `.ps1` files with the worktree's full path where they say
     `<worktree>`, and `installer.cmd` (under "If a test failed"). Their folder is
     `work\check-0.9.1-scripts` in the owner's clone; `<folder>` below is its full path.
     Delete a `screen.log` that an earlier run left there. Start the
     watcher. It also asks Windows to
     keep the screen on, through all the steps; that ends with it and changes no
     setting:
     `Start-Process powershell -WindowStyle Hidden -ArgumentList '-ExecutionPolicy Bypass -File "<folder>\screen.ps1"'`
     After 20 seconds the last line of `<folder>\screen.log` should end in `ok`.
     Then `powershell -ExecutionPolicy Bypass -File "<folder>\colour.ps1"`: a coloured
     square changes its colour four times, and the script reads it back from the
     screen. It should say `4 of 4 colours came back from the screen`.
   - **An older `$HOME\VideoPlayer-0.9.1`.** If it exists already, add
     `-OLD-do-not-publish` to its name (and the time, if that name is taken). If the
     prompt allows step 7, do its look (i) now. From here on, save files of your own
     only in `<folder>`. In step 1's worktree, change only this file.
   - **All good:** tell the owner that the screen and the disk space are fine and
     that they can leave. Add: "If Claude Code asked you about commands just now, it
     will most likely ask again, and I then wait until you answer. So look in
     now and then." Don't wait for an answer. Go on.
   - **No screen:** in two tries a minute apart, fewer than 4 colours came back, and
     either `screen.log` says `NO MONITOR`, `LOCKED` or `STANDBY`, or all the
     colours came back as one and the same (white, for example). **Stop here, and
     don't start the build.** This run isn't used up. Tell the owner what to
     switch on or unlock, and look again every minute for ten minutes. If it
     doesn't come back, answer (step 9): NOT FINISHED, `For: Windows`, then do
     step 10.
   - **The two disagree, or `colour.ps1` printed an error.** It has never run on a
     real PC, so quote what it said, and go on in each of these cases. All 4 came
     back, but `screen.log` says that the screen is lost: the screen is there, and
     that word of `screen.log` doesn't count below. `screen.log` says `ok`, but
     there was an error, or some colours came back wrong and not all the same: the
     script is wrong, and `screen.log` alone counts. An error, and `screen.log` says
     that the screen is lost: that is "No screen", above.
   - Other words in `screen.log` (`MONITOR UNKNOWN`, `STAY-AWAKE REFUSED`,
     `NOT WATCHED SINCE`) stop nothing: only write them in the answer.
   - **No space, or a tool missing:** delete and install nothing. Tell the owner
     the line that says so. If it is the space, look again every minute for ten
     minutes, and go on once there is enough. Else answer NOT FINISHED, then do step
     10. `For: Windows` if it is the space, `For: Cloud` if it is a tool.

   **"The screen was lost"** means, all through this page, that a line of
   `screen.log` from the time in question says `NO MONITOR`, `LOCKED` or
   `STANDBY`. **"The screen is back"** means that `colour.ps1` says 4 of 4, or, if
   that script doesn't work here, that six lines in a row end in `ok`. Look at the
   last line before each step from here on:
   - It is over a minute old: the watcher has stopped, so start it again.
   - The screen is lost: first do what needs no screen, and wait for it, for up to
     two hours, before a step that opens windows. If it was lost while `left.py` or a
     script of step 5 or 6 ran, and that script didn't say `PASS`, run it once more when the
     screen is back: only that run counts. The same for step 3's smoke test and
     `VR flat view: speed`: if one failed while the screen was lost, do step 3 again,
     once, without `-Clean`. If the screen doesn't come back: NOT FINISHED.
3. **Build, check and install**, in the background:
   `powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -Clean -SkipFormats -Install`
   `-Clean` compiles all of this commit again and keeps the downloaded Qt and
   libmpv. It deletes `build\`, `stage\` and `dist\`. Leave it out if you have to
   run this again.
   - **It stopped with no installer, and `Tests (ctest)` didn't fail** (a download,
     the compiler, or making the installer): run it once more, without `-Clean`. But if the step that failed
     is `Qt 6.10.1`, first delete `deps\Qt` in this worktree, by its full path: the script would take half
     a Qt for a whole one. If
     it stops again before the tests: a download that doesn't come is NOT FINISHED,
     anything that doesn't compile is a FAIL. Either way leave steps 4 to 8 out, and
     answer. If it stops again after them: go on as under "A real fault" in "If a
     test failed".
   - **Right after this run**, before anything else, copy what later runs write
     over (the first one has the times of the last test run: of all the tests if
     they stopped the build, else of the window-size test only):
     `Copy-Item build\Testing\Temporary\LastTest.log, build\ctest-output.txt, dist\local-build-summary.txt "<folder>"`
   - If `Tests (ctest)` failed, the script stopped there, with no installer: see
     "If a test failed".
   - A Video Player you didn't start may be open: start anyway. The script
     waits for it at its end, and leaves the smoke test and the install out if
     it stays open. Then go on with the other steps, and look again before step
     8. If it is still open, look for up to two hours more. Once it is closed,
     run both with:
     `powershell -ExecutionPolicy Bypass -Command "& .\packaging\windows\smoke-test.ps1 -Installer dist\VideoPlayer-0.9.1-windows-x64-setup.exe -Media tests\data\clip_160x90.mp4,tests\data\tone.opus,tests\data\rotated_90.mp4,tests\data\tune.mid -Upgrade '$env:LOCALAPPDATA\Programs\Video Player'"`
     Good: its last line starts with `ok: this build is installed in`. Put that line
     in the answer. If Video Player stays open: NOT FINISHED, `For: Windows`.
   - **Keep the installer** whenever this run made one, also if a later check
     failed:
     `New-Item -ItemType Directory -Force "$HOME\VideoPlayer-0.9.1" | Out-Null; Copy-Item -Force dist\VideoPlayer-0.9.1-windows-x64-setup.exe "$HOME\VideoPlayer-0.9.1\"`
     then the copy's size and SHA-256:
     `(Get-Item "$HOME\VideoPlayer-0.9.1\VideoPlayer-0.9.1-windows-x64-setup.exe").Length; (Get-FileHash -Algorithm SHA256 "$HOME\VideoPlayer-0.9.1\VideoPlayer-0.9.1-windows-x64-setup.exe").Hash`
4. **The full test run**, on step 3's build, in the background. A release needs it
   on its own commit, and step 3 leaves `tst_window` out:
   `powershell -ExecutionPolicy Bypass -File scripts\local\test.ps1 -NoBuild -Full`
   Good: its last line says `Full test run: no new failures`. It runs a failure
   once more by itself, and names it as `NEW FAILURE` or as `Failed once, then
   passed alone`: both count as failed (see "If a test failed").
   It took 1032 s for 0.7.0. `tst_window` and `tst_window_size` have more to do
   now: passed, failed and skipped together were 230 and 160 then, and are about
   255 and 176 now. The skipped ones need Linux; there were 18 and 35.
   **Then look at two things.** First: does this graphics chip still draw the flat VR view? The
   player now hands the view to the processor when a chip refuses it, and must not do
   that here:
   `Select-String -Path build\test-logs\tst_window_size.txt -Pattern 'aShaderTheChipRefusesGivesWayToTheFilter' | ForEach-Object Line`
   Good: a line that begins with `PASS`. `SKIP`, or `SKIP` with `draws the flat view with
   the filter anyway` near it, means that the player thinks that this chip can't draw it:
   that is a FAIL.
   Second, a film that is saved again while the player has it
   open (#684), which has run on Linux only:
   `Select-String -Path build\test-logs\tst_vanished_files.txt -Pattern '^(SKIP|FAIL!|Totals)' | ForEach-Object Line`
   Copy what it prints. `SKIP` with `SlowDrive.h` or `slow drive` is expected
   here. `SKIP` with `Windows keeps a file that is open from being changed` or
   `Windows kept the deleted file's name until the player closed it` is an answer,
   not a fault.
   **Then the Left key at the end of the list**, in the real player, whatever the tests
   said (half a minute, a window without sound). `left.py`, below, plays a 30-second
   clip to its end and presses Left in the player's window, five times:
   `deps\venv\Scripts\python.exe "<folder>\left.py" --app stage\VideoPlayer.exe`
   Good: `PASS`: each time the film plays on from about 5 seconds before its end. `FAIL`
   is a fault of the player. `NOT CHECKED`: run it once more. No such line: as in step 5.
   A test of the same thing,
   `seekBackFromTheListsEndPlays` in `tst_window`, may fail for a reason of its own: see
   "If a test failed".
   **Then playlists**, in the real player, whatever the tests said (about a minute; windows open and
   close, without sound). `lists.py`, below, writes playlists of its own (`.m3u`, `.m3u8`, `.pls`, and
   a list inside a list). Those with links of kinds that the player doesn't open must be refused link by link,
   and the film after them must play. Ordinary lists, of files and of web streams from a small
   server that only this PC can reach, must play whole:
   `deps\venv\Scripts\python.exe "<folder>\lists.py" --app stage\VideoPlayer.exe`
   Good: ten lines with `good`, then `PASS`. It passed so with 0.9.1 on Linux, and has never run
   on a real PC. `FAIL` is a fault: run it once more, and give both. `NOT CHECKED`: run it once
   more. No such line: as in step 5. If Windows asks whether Python may use the network, that
   isn't needed, as the server is for this PC alone: leave the question, and write that it came.
   The tests of the same thing must have passed in the full run too: give their lines.
   `Select-String -Path build\test-logs\*.txt -Pattern 'filesAndWebStreamsMayOpen|linksInAPlaylistOpenOnlyAsWebStreams|linksOfOtherKindsAreNotGivenToMpv|linkOfAnotherKindIsNotOpenedAhead|aLinkThatIsNotOpenedIsMarkedAndTheListGoesOn' | ForEach-Object Line`
5. **The flat VR view**, three scripts, one after the other, in the background, with
   nothing else running. They play the project's own clips in windows of their
   own, without sound. The last line of each is its verdict: `PASS`, `FAIL: <why>`
   or `NOT CHECKED: <why>`. This paragraph is for the scripts of step 6 too.
   If it ended by itself without such a line, it is
   a FAIL. If it ended with a Python `Traceback`, `SyntaxError`,
   `IndentationError`, `can't open file` or `usage:` instead, the script itself broke, or the copy that you
   saved of it. Compare such a copy with this page, mend it and run it again. Else copy what it says,
   and count it as NOT CHECKED, unless a line above it says `FAIL`. But a `NOT CHECKED`
   or a `Traceback` whose reason is a closed connection, a broken pipe,
   `[Errno 22]` or an app that exited is a FAIL: the player went away. (Not so where
   `network_folder.py` says that its folder `can't be read`, whatever error stands
   behind it: no player has started by then.) If a script was cut off from outside,
   as by your shell's time limit, that is no FAIL. Run it once more, but first end
   only the player that it left, with:
   `Get-Process VideoPlayer -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq '<worktree>\stage\VideoPlayer.exe' } | Stop-Process`
   - After its shader's file has gone (15 seconds; up to 4 minutes if the player
     hangs):
     `deps\venv\Scripts\python.exe tests\formats\vr_file_again.py --app stage\VideoPlayer.exe`
   - **Is it sharper than before, and does it keep up?** (#668; about 2 minutes.)
     No real graphics chip has run it yet. A window as large as the screen shows
     a grey chart and then an 8K clip:
     `deps\venv\Scripts\python.exe tests\formats\compare_vr_view.py --app stage\VideoPlayer.exe --libmpv stage\libmpv-2.dll`
     If it says `NOT CHECKED` because the old view lost frames too, close what you
     started and run it once more.
   - **A 360 film stored as a cube, as YouTube's are** (#695; about a minute). No
     real graphics chip has drawn one in the player yet. `cube.py`, below, makes one whose
     brightness is known in every direction and looks at it five ways. Then it times
     the 8K clip as if it were a cube:
     `deps\venv\Scripts\python.exe "<folder>\cube.py" --app stage\VideoPlayer.exe --libmpv stage\libmpv-2.dll`
     Good: each look is at most 8 of 255 off. Its line `speed` is only a note: copy it.
     If it says `FAIL: the flat view did not come on`, `FAIL: the player reads the drawn cube as
     layout ...` or `FAIL: the app could not save its window's picture`, run it once more: that run
     counts. Give both. Any other FAIL is one at once.
6. **A key held down, a disk pulled out, a film saved again, and a silent network folder**
   (about 9 minutes, in the background, nothing else running). First:
   `deps\venv\Scripts\python.exe tests\formats\hold_and_unplug.py --app stage\VideoPlayer.exe --libmpv stage\libmpv-2.dll`
   It makes a 4K clip first, then plays in windows of its own, without sound. Each
   part has its own verdict, and the last line is that of the whole:
   - `keys` (#673): Right and Left held in a 4K film, to its end and back. Good: at
     most one of the six rounds has the window standing still for over 150 ms. On
     Linux it stood still for 200 ms and more in every round before #673, and for
     50 ms at most after it. If it says `NOT CHECKED`, run it once more, with
     `--only keys`.
   - `disk` (#663): a film on an ISO file that the script mounts as a disk and
     takes away while the film plays, while it is paused, and for good. Good: the
     film plays on from the same place twice; in the third case the next film
     starts after about 20 seconds; the window always answers. This is the only
     look at it on Windows: how the player waits for a disk was rewritten once more
     (#690), and most of its tests need Linux. Mounting an ISO file needs no
     administrator. If Windows asks for one all the same, or won't take the disk
     out while a film on it is open, that is `NOT CHECKED`: leave it at that, and
     don't try another way.
   - `saved` (#684): a film is written over, or replaced by a new file of the same
     name, while the player has it open. For each way it says whether Windows let
     it be saved. Both answers are good: what must hold is that Left at the film's
     end plays the new version if it was saved, and the old one if not. If it says
     `NOT CHECKED`, run it once more, with `--only saved`.
   - `black`: only a note, unless it says `FAIL`. Is the picture black for a moment
     after V? Copy its lines.

   `NOT CHECKED: another run of this script is going on`: wait for that run to end,
   for up to 45 minutes, then start it again. If it still says so, that part is NOT
   CHECKED: go on with the rest of this step. `NOT CHECKED: stopped (...)`: it was cut off. Run it once more. If a line
   above it says `FAIL`, copy that line into the answer in any case, and count it as
   a FAIL unless the second run says `PASS`.

   **When the script has ended, however it ended**, run
   `deps\venv\Scripts\python.exe tests\formats\hold_and_unplug.py --clean-up`
   It takes out the script's own disk if it is still in, and nothing else. It should
   say `PASS`. If not, quote it, wait a minute, run it once more, and leave it at
   that.

   **A network folder that stops answering** (about a minute and a half): nothing but a
   real computer can show this. The script puts in a network folder of its own, with a
   drive letter that is free, from a small server that only this PC can reach. Then it
   lets that server fall silent. It takes no letter that Windows keeps for a network
   drive that is away, and Windows doesn't remember the folder. It may keep copies of the
   script's own grey films in a cache of its own (up to 35 MB): leave them. Windows starts its own
   WebClient service for such folders if it was off, and that stays on until the next
   restart. The script then says so in a `note:` line, also if the folder didn't open: copy
   it into the answer.
   `deps\venv\Scripts\python.exe tests\formats\network_folder.py --app stage\VideoPlayer.exe`
   Good: `start` (the player opens although its film's folder is silent, and plays the
   film once it answers) and `next` (it is said that the folder doesn't answer, and Next
   plays the film after it) each say how long it took, and the last line is `PASS`. On
   Linux the window was there after 0.6 s, the message came after 4 to 5 s, and Next took
   under half a second. `midway: not possible here` is expected: Windows fetches such a
   film whole before it opens it, and the film only has to play once the folder answers.
   This script has never run on a real PC. `NOT CHECKED: Windows could not open the
   test's network folder` mostly means that Windows' own service for such folders is off or missing,
   and `can't be read` that this service gave the script no file: copy the words and leave
   it at that. Start no service and change no setting for it.
   `another run of this script is going on` and `stopped (...)`: as for the script before it.
   **When it has ended, however it ended**, run
   `deps\venv\Scripts\python.exe tests\formats\network_folder.py --clean-up`
   It takes out the script's own drive letter if it is still in, and nothing else. It
   should say `PASS`. If not, quote it, wait a minute, run it once more, and leave it at
   that: the letter goes at the next sign-out. Don't use `net use ... /delete`: it can also
   take away what Windows remembers of the owner's own drives.
7. **One real OneDrive download** (5 to 15 minutes, most of it waiting), only if
   the owner's prompt allows it, else NOT CHECKED. The 0.2.0 notes say that a file
   that is only online in OneDrive "downloads first, showing its progress, then plays", and no test
   can make such a file. In OneDrive, touch only the new folder `vp-cloud-check`:
   list, open and change nothing else there. Don't start OneDrive, sign in to it
   or change its settings. The three blocks are in `<folder>` since step 2. Run each
   in the background with `powershell -NoProfile -ExecutionPolicy Bypass -File <file>`.

   i. **Look first**, in step 2 already. Both must hold; if one doesn't, this step is NOT CHECKED, and
      which one:
      - `Get-Process OneDrive` finds it;
      - `[bool]$env:OneDrive -and (Test-Path -LiteralPath $env:OneDrive -PathType Container) -and ($env:OneDrive -ne $env:OneDriveCommercial)`
        is True (a work account's OneDrive is left alone).

   ii. **Make the clip and have it online only** (up to 15 minutes). It is the
      project's `clip_30s.mp4` with 200 MB of padding that players skip:
      ```powershell
      $ErrorActionPreference = 'Stop'
      if (-not $env:OneDrive) { throw 'no OneDrive folder' }
      $dir = "$env:OneDrive\vp-cloud-check"; $clip = "$dir\vp-cloud-clip.mp4"; $part = "$env:TEMP\vp-cloud-clip.mp4"
      New-Item -ItemType Directory $dir | Out-Null; 'folder made'
      Copy-Item "<worktree>\tests\data\clip_30s.mp4" $part
      $out = [IO.File]::Open($part, 'Append'); $out.Write([byte[]](0x0C,0x80,0,8,0x66,0x72,0x65,0x65), 0, 8)
      $rng = [Security.Cryptography.RandomNumberGenerator]::Create(); $mb = New-Object byte[] 1MB
      1..200 | ForEach-Object { $rng.GetBytes($mb); $out.Write($mb, 0, $mb.Length) }; $out.Close()
      Move-Item $part $clip
      foreach ($i in 0..179) {
          if ($i % 12 -eq 0) { attrib -P +U $clip }
          Start-Sleep 5
          $a = [int][IO.File]::GetAttributes($clip); if ($a -band 0x400000) { break }
      }
      'attributes: 0x{0:X}, after {1} s' -f $a, (5 * ($i + 1))
      ```
      - Good: the number has the bit 0x400000 (0x501620 is expected). Go on.
      - If it stopped without `folder made`, a folder of that name was there
        already and isn't yours: leave it. NOT CHECKED, and skip iii and iv.
      - If it stopped later, or the bit isn't there after 15 minutes (OneDrive
        full, paused or signed out), go to iv: NOT CHECKED, with the number.
      - Don't open, copy or hash the clip before iii: that downloads it.

   iii. **Play it.** A window opens, without sound, until the download and a
      30-second clip are done:
      ```powershell
      $exe = "<worktree>\stage\VideoPlayer.exe"
      $clip = "$env:OneDrive\vp-cloud-check\vp-cloud-clip.mp4"; $log = "$env:TEMP\vp-cloud-log.txt"
      $env:VP_SETTINGS_DIR = "$env:TEMP\vp-cloud-settings"; $env:VP_NO_SYSTEM_MEDIA_KEYS = '1'
      $env:QT_FORCE_STDERR_LOGGING = '1'; $env:VP_MPV_LOG = 'info'
      Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
      $ui = [Windows.Automation.AutomationElement]
      $labels = New-Object Windows.Automation.PropertyCondition($ui::ControlTypeProperty, [Windows.Automation.ControlType]::Text)
      $p = Start-Process -PassThru $exe -RedirectStandardError $log -ArgumentList '--new-instance', '--exit-on-end', '--mpv-option', 'ao=null', "`"$clip`""
      $null = $p.Handle; "player's process id: $($p.Id)"; $last = ''; $until = (Get-Date).AddMinutes(9)
      while (-not $p.HasExited -and (Get-Date) -lt $until) {
          Start-Sleep -Milliseconds 200; $p.Refresh(); $look = [Diagnostics.Stopwatch]::StartNew()
          try { $now = ($ui::FromHandle($p.MainWindowHandle).FindAll('Descendants', $labels) | ForEach-Object { $_.Current.Name }) -join ' / ' } catch { $now = $last }
          if ($look.ElapsedMilliseconds -gt 2000) { "the window took $($look.ElapsedMilliseconds) ms to answer" }
          if ($now -ne $last) { '{0:HH:mm:ss.f}  {1}' -f (Get-Date), $now; $last = $now }
      }
      if ($p.HasExited) { "exit code $($p.ExitCode)" } else { 'still open: closed by this script'; Stop-Process -Id $p.Id }
      Get-Content $log -Encoding UTF8
      'attributes: 0x{0:X}' -f [int][IO.File]::GetAttributes($clip)
      ```
      Good:
      - the window says `Downloading vp-cloud-clip.mp4 from OneDrive`, with
        `<n> % of 200.1 MB`, n growing, and `It plays when it's here.` under it
        (the number's form follows Windows' region);
      - then the time runs from `0:00 / 0:30`, and after about 2 seconds the
        controls hide and the text goes empty: that is right;
      - `exit code 0`, and no line says that the window took long to answer;
      - the log has, in this order, `Playing 1/1:`,
        `Not on this computer yet, being downloaded:` (once), `Downloaded:`,
        `Playing 1/1:` again, `VO: [libmpv] 160x90` and
        `every file played to its end`.

      `still open: closed by this script` with the percentage still growing is NOT
      CHECKED (the line is too slow): give the last percentage. Still open in any
      other way is a FAIL. If the script is cut off, end only the player with the
      id it printed. If it prints no window text, write "message NOT CHECKED"; the
      log still counts.

   iv. **Delete the clip**, also after a failure, if ii said `folder made`:
      ```powershell
      $dir = "$env:OneDrive\vp-cloud-check"
      [IO.File]::Delete("$dir\vp-cloud-clip.mp4")
      foreach ($i in 1..6) {
          attrib -R $dir
          try { [IO.Directory]::Delete($dir); 'deleted'; break } catch { "$_"; Start-Sleep 10 }
      }
      ```
      If the folder won't go, write "empty folder vp-cloud-check left in
      OneDrive", and force nothing. Leave OneDrive's recycle bin alone.
8. **Add the installer to the public release**, only if the verdict (below) is PASS.
   The file is the copy in `~\VideoPlayer-0.9.1\`. Touch no other release or draft, never replace a
   file that is there, and never move the tag.
   **First do step 9 and push it**, with `In the release: not yet`, so that nothing here can
   hold the answer back. After this step, correct that line and push once more.

   i. **Look at the release:**
      `gh api repos/ilyagvoz/video-player/releases/tags/v0.9.1 --jq '.html_url, .draft, .target_commitish, (.assets[] | [.name, .size, .state, .digest] | @tsv)'`
      and `git ls-remote origin refs/tags/v0.9.1`. It must be public (`false`), both must name the
      commit above, and it must hold no installer yet. If it holds one of that name with your
      file's size and SHA-256, an earlier run added it: go on with ii, and leave the
      upload out. Anything else: upload nothing, and say so in the answer.
   ii. **Write the lines**, in step 1's worktree on the newest `origin/main`, and commit them without
      pushing yet. In `docs/release-notes/0.9.1.md`:
      - Under "Download", the whole **Windows 10/11** point becomes:
        ``- **Windows 10/11 (64-bit):** `VideoPlayer-0.9.1-windows-x64-setup.exe` below. Run it. It replaces an older Video Player in place and keeps your settings. Installing for you alone needs no administrator's approval; installing for all users asks for one.``
      - The sentence that begins with `The app still has no Apple signature` becomes: `The app still has no Apple or
        Microsoft signature, so the first launch needs one extra step, as before. On Windows, when it says
        "Windows protected your PC", click **More info**, then **Run anyway**.` What follows, about
        macOS, stays.
      - Under "Checked for this release", the **Windows** point says in two to four plain sentences what this run
        showed, no more: that the installer attached here was built on a real Windows PC from this
        release's own commit; whether every automatic test passed, or which failed by chance; that it was
        installed over the copy that was there and played sample files; and what `lists.py` showed, in
        the words of the **Mac** and **Linux** points. Then a point **Not checked on Windows**, with what was
        left out or came out as NOT CHECKED.
      - Under "SHA-256", one more point in the form of the others, with the installer's name and its SHA-256
        in small letters.

      In `README.md`, under "Install", take out the sentence in brackets that says that 0.9.1 has no Windows installer yet.
      Change nothing else in the two files. If one of these places isn't there, or
      says something else by now, leave it, and say so in the answer.
   iii. **Upload, once,** with the longest time limit you have:
      `gh release upload v0.9.1 "$HOME\VideoPlayer-0.9.1\VideoPlayer-0.9.1-windows-x64-setup.exe" --repo ilyagvoz/video-player`
      Then i's first command again: the installer must be `uploaded`, with your file's size and
      SHA-256 (large or small letters are the same).
   iv. **Only then the text:** push ii's commit (as in step 9), and give the release the same text:
      `gh release edit v0.9.1 --repo ilyagvoz/video-player --notes-file docs\release-notes\0.9.1.md`
      `gh api repos/ilyagvoz/video-player/releases/tags/v0.9.1 --jq .body` must now show the new Windows lines.

   If the upload fails, or `gh` is missing or not signed in, don't try
   another way, and delete nothing. Only look once at what GitHub holds, take back ii's commit
   (`git reset --hard origin/main` in step 1's worktree, once `git log --oneline origin/main..HEAD` shows that commit alone),
   and write what happened. If GitHub then shows a file of that name that isn't yours whole, write that
   first in the answer: Cloud must know at once. The verdict stays PASS, and the installer stays in its folder.
9. **Answer below**, once (but for step 8's line), with everything, in step 1's worktree (before you write,
   `git fetch origin main` and `git checkout --detach origin/main` there), `Status: open`, and `For:` as "The
   verdict" says (`~` for the home folder, `<user>` for a user name, `<OneDrive>`
   for that folder's path). If the push is refused because `main` has moved on,
   `git fetch origin main` and `git rebase origin/main` there, then push again: a
   `checkout` now would drop the answer. If it can't be pushed at all, keep that
   worktree, and say in your last message that the answer isn't pushed, and where it is.
   - first the verdict, then one line for each fault, the worst first;
   - `Installer kept: yes`, with its name, size and SHA-256, or `no` and why;
   - `In the release: yes`, with the size and SHA-256 that GitHub shows, and whether its text
     has the new lines; or `no`, and what happened, word for word;
   - step 2: the disk space, what `colour.ps1` said, the first and last line of
     `screen.log`, and those between them that don't end in `ok` (of many alike,
     the first and the last);
   - step 3: the whole summary (`dist\local-build-summary.txt`), with `~` wherever
     the home folder stands in it, and the `Totals` line of
     `build\window-size-output.txt`;
   - step 4: everything the script printed (`~` here too), the `Totals` line of
     `build\test-logs\tst_window.txt`, the line of
     `aShaderTheChipRefusesGivesWayToTheFilter`, the lines of `tst_vanished_files.txt`, and all
     that `left.py` and `lists.py` printed, with the lines of the tests about links; or "not run", and why;
   - steps 5 and 6: all the lines that their five scripts printed, with what
     both `--clean-up` runs said, and the screen's size and scale (the line `Screen ...,
     scaling ...` of `build\window-size-output.txt` or, if step 3 stopped before
     that, of `build\test-logs\tst_window_size.txt`);
   - in one line: did Windows let the open film be written over, and replaced
     (step 6's `saved`)? A sentence of the release notes waits for it;
   - step 7: PASS, FAIL or NOT CHECKED; ii's last line; what iii printed (at most
     ten of the percentage lines; the log whole if it isn't a PASS); and whether
     the folder is gone;
   - each failed function's output, and its count out of 20.
10. **Clean up.** End the watcher: `New-Item -ItemType File "<folder>\screen.stop"`,
   and wait 30 seconds: until it has ended, it may hold the worktree's folder.
   Go to the owner's clone first (a worktree can't be removed from inside it), and
   never remove the clone. Once the answer is pushed, remove step 2's worktree (it
   holds a whole `deps\` and its build) with `git -C <your clone> worktree remove --force <worktree>`. Remove
   the one you answered from without `--force`, and only if, after `git fetch origin main`,
   `git log --oneline origin/main..HEAD` prints nothing in it. Then
   `git -C <your clone> worktree prune`. Remove step 2's
   only if both of step 6's `--clean-up` runs said `PASS`, or if step 6 never ran: the
   scripts find their disk and their network folder by that folder. Keep it also if something is still to do in it.
   If you keep it, say so in your last message. `<folder>` may stay: git ignores it. If step 7 ran,
   delete its own files, those that are there: `vp-cloud-log.txt`, `vp-cloud-clip.mp4`
   and the folder `vp-cloud-settings` in `$env:TEMP`, each by its full path, and nothing
   else there. Then tell the owner in one line that it
   has ended, and the verdict.

### If a test failed

This is for steps 3 and 4, and also for a test that then passed by itself.

**First: was the screen there?** Look in `screen.log` at the time of the test. For
step 3, the copy of `LastTest.log` that you made has the time when each test started
and ended. In step 4, a test's log in `build\test-logs\` was last written when it
ended.

- **The screen was lost at that time.** That excuses only a `FAIL!` line of a test
  that shows a window: `tst_hdr_colour`, `tst_window`, `tst_window_size`, `tst_seek`,
  `tst_access`, `tst_big_folder`, `tst_open_files`, `tst_odd_names`,
  `tst_mixed_folder`, `tst_vanished_files`, `tst_closing`, `tst_cloud_files`,
  `tst_open_size`, `tst_launch` or `tst_shipped`. A crash, a test that ran out of
  time or `(ended early)`, and any other test are judged by the next point. For an
  excused one, let the script finish, copy its results aside (step 3:
  `dist\local-build-summary.txt` and `build\ctest-output.txt`; step 4:
  `build\test-logs\`), and wait for the screen, for up to two hours. Once it is
  back (as in step 2), do the whole step again (step 3 without `-Clean`), once, and
  give both results. If the screen doesn't come back, or is
  lost again, do what needs no screen, and answer NOT FINISHED.
- **It was there, or `screen.log` can't tell:** it is a failure of the test. Run
  that function alone 20 times and write how many passed:
  `powershell -ExecutionPolicy Bypass -File "<folder>\alone.ps1" <test> <function>`
  The script counts a run as passed if it says `0 failed`. Take off each run with a
  `SKIP` line for the very row that failed (or for the whole function, if it has no
  rows), unless that line says that the checks before it passed. Then run it more
  often (a number after the function's name), until 20 runs count, but no more than
  40 in all. If fewer count by then: one failure among them is a fault. With
  none, that function is NOT CHECKED, and the verdict NOT FINISHED unless something
  else is a FAIL (in step 3, go on as after a failure by chance). A test that isn't
  a `tst_` program: 20 times `ctest --test-dir build -R '^<test>$'`, with the
  `ctest.exe` that `build\CMakeCache.txt` names in `CMAKE_CTEST_COMMAND`.
- **`tst_hdr_colour` says `NO SCREEN: ...`:** it found no picture on the screen at
  all. That is a lost screen, not a fault of the player, and not a pass either:
  treat it as "The screen was lost", also if `screen.log` says `ok`. If the repeated
  step says `NO SCREEN` again although `colour.ps1` says 4 of 4 (or, if that script
  doesn't work here, although six lines of `screen.log` in a row end in `ok`), the
  screen is there and the test can't see it. Make the installer (if step 3 made
  none) and do the steps that are left, as under "A real fault" below, then answer
  NOT FINISHED, `For: Cloud`, unless something else is a FAIL, and don't tell the
  owner to switch the monitor on.

- **`seekBackFromTheListsEndPlays` says `Left at the end: paused at 29.8 s`** (any time
  of 29 s or more): the film stayed at its end when the test pressed Left. By itself that
  is no fault of the player: the test asks for the keyboard right before, but another window
  can still take it, and without it the key does nothing. Under Wine, a stand-in for Windows, it
  failed so now and then before the test asked. In both failures that were looked at more closely, the test's
  window had lost the keyboard. A line with `keysactive::activate` that ends in `returned FALSE` says just that,
  and counts as these words, also with such a `Left at the end` line after it. Run it alone 20 times all the same, and give the count. If
  every failure has these words, with 29 s or more, and at least one of the 20 runs passed,
  `left.py` decides: with its `PASS`, it is a failure by chance, however many of the others
  failed; with its `FAIL`, it is a fault. If none of the 20 passed, or `left.py` says `NOT
  CHECKED` twice, or a failure has other words or a time under 29 s (the film went back, but
  didn't play), the rule below counts, as for any other test.

20 of 20 is chance; a failure among the runs that count is a fault. So is a function
that failed in both steps (an excused failure doesn't count for this), or that
crashed, ran out of time or `(ended early)`, whatever these runs say.

**If step 3's `Tests (ctest)` stopped the build:**

- By chance: copy the same two files aside, each time into a new folder in `<folder>`, run the
  build command again without `-Clean`, go on with that run, and give every
  summary. If another function stops that run, also by chance, do this once more.
- A real fault, the same function failing twice, or a third stop (none of these
  counts a stop that the lost screen excuses): the verdict is FAIL, so leave step 8
  out. **Make the installer all the same:** if Cloud finds that only the test was
  wrong, this run needn't be done again. This is `<folder>\installer.cmd`, saved in step 2:
  ```bat
  call "%~2\VC\Auxiliary\Build\vcvars64.bat"
  if not defined WindowsSdkDir exit 1
  cd /d "%~1"
  deps\venv\Scripts\cmake.exe --install build --prefix "%CD%\stage"
  if not %ERRORLEVEL%==0 exit 1
  "%~3" "/DStageDir=%CD%\stage" "/O%CD%\dist" build\packaging\VideoPlayer.iss
  exit %ERRORLEVEL%
  ```
  Run it with the two paths that step 2's `-CheckTools` printed:
  `& "<folder>\installer.cmd" "$PWD" "<after Visual Studio C++:>" "<after Inno Setup 6:>"; "exit code $LASTEXITCODE"; Test-Path stage\Qt6Core.dll, stage\opengl32sw.dll, stage\msvcp140.dll, stage\plugins\platforms\qwindows.dll`
  With `exit code 0` and four times `True`, keep the installer as step 3 says, and
  write `Installer kept: yes, made by hand after a failed step, never installed`.
  Neither install it nor run the smoke test on it: both would change the owner's
  own player. With any other result, read what it printed. If the slip is in
  `installer.cmd` or in the line that runs it (a path, a quote, or how the file was
  saved: it must be plain ASCII with no byte-order mark), mend that and run it
  again, twice at most. **Then do steps 4 to 7**, so that one answer names every
  fault. But if one of the four still says `False`, do only step 4: that player
  can't start.

### The six scripts

`screen.ps1`, the watcher. It writes a line every 10 seconds until there is a file
`screen.stop` beside it, or for 7 hours:

```powershell
$log = "$PSScriptRoot\screen.log"; $stop = "$PSScriptRoot\screen.stop"
Remove-Item $stop -ErrorAction SilentlyContinue
Add-Type -Namespace VpCheck -Name Power -MemberDefinition `
    '[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint esFlags);'
$power = @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-Kernel-Power'; Id = 506, 507 }
$end = (Get-Date).AddHours(7); $before = Get-Date
while ((Get-Date) -lt $end -and -not (Test-Path $stop)) {
    $bad = @()
    # Stay awake, screen on: the same request as build-windows.ps1's.
    if (-not [VpCheck.Power]::SetThreadExecutionState([uint32]2147483651)) { $bad += 'STAY-AWAKE REFUSED' }
    try {
        if (-not @(Get-PnpDevice -Class Monitor -ErrorAction SilentlyContinue | Where-Object Present)) { $bad += 'NO MONITOR' }
    } catch { $bad += 'MONITOR UNKNOWN' }   # no such command here
    if (Get-Process LogonUI -ErrorAction SilentlyContinue) { $bad += 'LOCKED' }
    # 506: Windows went into Modern Standby (screen off); 507: it came out.
    $last = Get-WinEvent -FilterHashtable $power -MaxEvents 1 -ErrorAction SilentlyContinue
    if ($last.Id -eq 506) { $bad += 'STANDBY' }
    if (((Get-Date) - $before).TotalSeconds -gt 40) { $bad += "NOT WATCHED SINCE $($before.ToString('HH:mm:ss'))" }
    $before = Get-Date
    "$($before.ToString('yyyy-MM-dd HH:mm:ss')) $(if ($bad) { $bad -join ', ' } else { 'ok' })" | Add-Content $log
    Start-Sleep -Seconds 10
}
```

`colour.ps1`, the look at the screen (about 3 seconds):

```powershell
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
$box = New-Object Windows.Forms.Form
$box.FormBorderStyle = 'None'; $box.StartPosition = 'Manual'; $box.ShowInTaskbar = $false; $box.TopMost = $true
$area = [Windows.Forms.Screen]::PrimaryScreen.WorkingArea
# Large, and read well inside: at a scaled screen the box and the look count pixels differently.
$box.Location = New-Object Drawing.Point $area.X, $area.Y
$box.Size = New-Object Drawing.Size 600, 600
$dot = New-Object Drawing.Bitmap 1, 1; $look = [Drawing.Graphics]::FromImage($dot); $good = 0
$box.Show()
foreach ($name in 'Red', 'Lime', 'Blue', 'Black') {
    $want = [Drawing.Color]::FromName($name); $box.BackColor = $want
    foreach ($i in 1..15) { $box.Refresh(); [Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 50 }
    $look.CopyFromScreen($area.X + 250, $area.Y + 250, 0, 0, $dot.Size); $got = $dot.GetPixel(0, 0)
    $off = [Math]::Abs($got.R - $want.R) + [Math]::Abs($got.G - $want.G) + [Math]::Abs($got.B - $want.B)
    if ($off -lt 150) { $good++ } else { "$name came back as $($got.R), $($got.G), $($got.B)" }
}
$box.Close(); "$good of 4 colours came back from the screen"
```

`alone.ps1`, one test function by itself, 20 times unless you say how often:

```powershell
param([string]$Test, [string]$Function, [int]$Times = 20)
$b = "$PWD\build"
$c = Get-Content "$b\CMakeCache.txt"
$qt = ($c -like 'CMAKE_PREFIX_PATH:*') -replace '^[^=]*=', ''
$mpv = ($c -like 'MPV_DIR:*') -replace '^[^=]*=', ''
$env:PATH = "$qt\bin;$mpv;$env:PATH"
$env:QTEST_FUNCTION_TIMEOUT = '60000'
if ($Test -eq 'tst_window_size') { $env:VP_REQUIRE_PIXELS = '1' }
$offscreen = 'tst_playlist', 'tst_playback', 'tst_sizing', 'tst_container_crop',
    'tst_vr_view', 'tst_matroska_start', 'tst_iamf_mix', 'tst_ambisonic_sound', 'tst_ts_joins',
    'tst_single_instance', 'tst_startup_trace', 'tst_no_opengl', 'tst_player',
    'tst_keep_awake'
if ($offscreen -contains $Test) { $env:QT_QPA_PLATFORM = 'offscreen' }
$good = 0
foreach ($i in 1..$Times) {
    $log = "$b\alone-$Test-$Function-$i.txt"
    Remove-Item $log -ErrorAction SilentlyContinue   # an earlier run's
    Start-Process "$b\bin\$Test.exe" -WorkingDirectory "$b\bin" -NoNewWindow `
        -Wait -ArgumentList $Function, '-o', "`"$log,txt`""
    $all = @(Get-Content $log -ErrorAction SilentlyContinue)
    $all -match '^(FAIL|SKIP|XPASS|Totals)'
    if ($all -match '^Totals: \d+ passed, 0 failed,') { $good++ }
}
"$Test ${Function}: $good of $Times passed"
```

`left.py`, for the end of step 4:

```python
"""The Left key at the end of the list, pressed in the player's own window: the
film plays on from about 5 seconds before its end. Run from the top folder of
the code. Its own copy of a clip, settings and window; no sound."""
import argparse, ctypes, os, shutil, sys, tempfile, time
sys.path.insert(0, os.path.join(os.getcwd(), "tests", "formats"))
import compare_vr_view as c
import hold_and_unplug as h
vr, user32 = c.vr, ctypes.WinDLL("user32")
user32.GetForegroundWindow.restype = ctypes.c_void_p

p = argparse.ArgumentParser()
p.add_argument("--app", required=True)
p.add_argument("--rounds", type=int, default=5)
args = p.parse_args()
box = tempfile.mkdtemp(prefix="vpleft-")   # alone in its folder: the only film in the list
clip = shutil.copy(os.path.join("tests", "data", "clip_30s.mp4"), box)
run, bad, why = vr.Run(args.app, clip), 0, ""


def until(what, limit):
    end = time.monotonic() + limit
    while time.monotonic() < end:
        if what():
            return True
        time.sleep(.02)
    return False


try:
    run.connect()
    if vr.wait_position(run, 1, 60) is None:
        raise c.NotChecked("the clip did not play")
    window = h.window_of(run.proc.pid)
    for n in range(1, args.rounds + 1):
        run.ipc.command("script-message", "vp-test-skip", "24" if n == 1 else "2")   # then it plays to its end
        if not until(lambda: run.get("eof-reached") is True and run.get("pause") is True, 30):
            raise c.NotChecked("the clip did not come to its end")
        time.sleep(.1 if n % 2 else 1)   # right at the end, as the test presses it, and a little later
        user32.SetForegroundWindow(ctypes.c_void_p(window))   # keys go to the window in front
        if not until(lambda: user32.GetForegroundWindow() == window, 3):
            raise c.NotChecked("another window is in front, so the player has no keyboard")
        for message, more in ((0x100, 0x014B0001), (0x101, 0xC14B0001)):   # Left down, and up, to this window only
            user32.PostMessageW(ctypes.c_void_p(window), message, ctypes.c_size_t(0x25), ctypes.c_ssize_t(more))
        until(lambda: run.get("pause") is False and 24 < (run.get("time-pos") or 0) < 27, 4)
        first = run.get("time-pos") or 0
        time.sleep(1)
        then = run.get("time-pos") or 0
        good = 24 < first < 27 and then > first + .3
        if not good and user32.GetForegroundWindow() != window:
            raise c.NotChecked("another window came to the front, so the player had no keyboard")
        bad += not good
        print(f"  {n}: {'plays on' if good else 'DOES NOT PLAY ON'}: at {first:.1f} s, then {then:.1f} s", flush=True)
except (c.NotChecked, h.NotChecked) as e:
    why = str(e)
    if run.proc.poll() is not None:   # no window of the player's is left to be in front
        why, bad = f"the player went away (exit code {run.proc.returncode})", bad + 1
except (c.IpcError, OSError) as e:
    why, bad = f"the player went away: {e}", bad + 1
finally:
    run.end()
    shutil.rmtree(box, ignore_errors=True)
print(f"FAIL: {bad} of {args.rounds} times{' (' + why + ')' if why else ''}" if bad else f"NOT CHECKED: {why}" if why else "PASS")
```

`lists.py`, for the end of step 4:

```python
"""Playlists in the player itself: links of the kinds it doesn't open are refused
and the next film plays, while lists of files and of web streams play whole. Run
from the top folder of the code. Its own clips, lists, settings and window, and a
small web server that only this PC can reach; no sound."""
import argparse, functools, http.server, os, pathlib, re, shutil, subprocess, sys, tempfile, threading

p = argparse.ArgumentParser()
p.add_argument("--app", required=True)
args = p.parse_args()
box = pathlib.Path(tempfile.mkdtemp(prefix="vplists-"))
films = box / "films"   # what the web server shows, and the lists name
films.mkdir()
for name in ("clip_160x90.mp4", "tone.opus"):
    shutil.copy(os.path.join("tests", "data", name), films)
LINKS = ("av://lavfi:testsrc", "AV://lavfi:testsrc", "udp://127.0.0.1:9/a", "ftp://127.0.0.1:9/a.mp4", "smb://127.0.0.1/a/a.mp4")
faults = []


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a):
        pass


def m3u(*entries):
    return "#EXTM3U\n" + "".join(e + "\n" for e in entries)


def pls(*entries):
    return "[playlist]\n" + "".join(f"File{n}={e}\n" for n, e in enumerate(entries, 1)) + f"NumberOfEntries={len(entries)}\n"


def look(what, opened, refused, played):
    """Opens `opened`; so many links must be refused and so many files play."""
    env = dict(os.environ, QT_FORCE_STDERR_LOGGING="1", VP_NO_SYSTEM_MEDIA_KEYS="1", VP_MPV_LOG="info",
               VP_SETTINGS_DIR=str(box / "settings"))
    late = ""
    with open(box / "app.log", "wb") as log:
        run = subprocess.Popen([args.app, "--new-instance", "--exit-on-end", "--mpv-option", "ao=null", opened],
                               stdout=log, stderr=subprocess.STDOUT, env=env)
        try:
            run.wait(90)
        except subprocess.TimeoutExpired:
            run.kill()
            run.wait()
            late = ", still open after 90 s"
    text = (box / "app.log").read_text("utf-8", "replace")
    started, failed = len(re.findall(r"^Playing \d+/\d+: ", text, re.M)), len(re.findall(r"^Can't play ", text, re.M))
    no, yes = text.count("the player doesn't open links of this kind"), started - failed
    whole = "End of the list: " + ("a file failed to play" if refused else "every file played to its end") in text
    good = whole and not late and no == failed == refused and yes == played and ("VO: [libmpv] 160x90" in text) == (played > 0)
    print(f"  {what}: {'good' if good else 'WRONG'}: {no} of {refused} links refused, {yes} of {played} files played, "
          f"exit code {run.returncode}{late}", flush=True)
    if not good:
        faults.append(what)
        print("    " + "\n    ".join(text.replace(str(box), "<box>").splitlines()[-15:]), flush=True)


try:
    web = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=str(films)))
    threading.Thread(target=web.serve_forever, daemon=True).start()
    site = f"http://127.0.0.1:{web.server_address[1]}"
    film, song = str(films / "clip_160x90.mp4"), str(films / "tone.opus")
    lists = (("refused, m3u", "r.m3u", m3u(*LINKS, film), len(LINKS), 1),
             ("refused, m3u8", "r.m3u8", m3u(*LINKS, film), len(LINKS), 1),
             ("refused, pls", "r.pls", pls(*LINKS, film), len(LINKS), 1),
             ("refused, a list in a list", "outer.m3u", m3u("r.pls"), len(LINKS), 1),
             ("files, m3u", "f.m3u", m3u("films/clip_160x90.mp4", song), 0, 2),
             ("files, m3u8", "f.m3u8", m3u(pathlib.Path(film).as_uri(), song), 0, 2),
             ("files, pls", "f.pls", pls(song, film), 0, 2),
             ("web streams, m3u", "w.m3u", m3u(site + "/clip_160x90.mp4", site + "/tone.opus"), 0, 2),
             ("web streams, pls", "w.pls", pls(site + "/tone.opus", site + "/clip_160x90.mp4"), 0, 2))
    for what, name, text, refused, played in lists:
        (box / name).write_text(text, "utf-8")
        look(what, str(box / name), refused, played)
    look("refused, on the command line", LINKS[0], 1, 0)
except OSError as e:
    print(f"NOT CHECKED: a file, the web server or the player could not be used ({e})")
    sys.exit(2)
finally:
    shutil.rmtree(box, ignore_errors=True)
print("FAIL: " + "; ".join(faults) if faults else "PASS")
```

`cube.py`, step 5's third script:

```python
"""A 360 film stored as a cube, as YouTube's are, on a real graphics chip
(#695). Run from the top folder of the code. PICTURE: a drawn cube, whose
brightness is known in every direction, looked at five ways, edges and corners
in view. SPEED, a note only: compare_vr_view.py's 8K clip read as a VR180,
then as a cube, ahead and into a corner. Its own clips, settings and window."""
import argparse, math, os, shutil, sys, tempfile, time
sys.path.insert(0, os.path.join(os.getcwd(), "tests", "formats"))
import compare_vr_view as c
from PIL import Image
vr = c.vr

W, H = 1536, 1024   # the drawn cube: three faces across, two down
MOST = 8   # of 255, as far as the picture may be off
LOOKS = (("ahead", 0, 0), ("a corner", 45, 35), ("behind", 135, -35), ("up", 0, 90), ("down", 0, -180))   # turns


def scene(x, y, z):   # right, up, ahead
    return 126 + 40 * math.sin(6 * x + 3 * y) + 40 * math.sin(6 * z - 4 * y + 1) + 15 * y


def draw(path):
    wide, high = (W - 4) / 3, H / 2 - 4   # YouTube repeats two pixels round each row
    faces = (lambda a, b: (-1, -b, a), lambda a, b: (a, -b, 1), lambda a, b: (1, -b, -a),
             lambda a, b: (-b, -1, -a), lambda a, b: (-b, a, -1), lambda a, b: (-b, 1, a))
    across = [((x - 1.5) / wide) for x in range(W)]
    across = [(min(max(int(n), 0), 2), n) for n in across]
    across = [(f, math.tan((n - f - .5) * math.pi / 2)) for f, n in across]
    grey = bytearray()
    for y in range(H):
        row = 2 * y // H
        b = math.tan(((y - 1.5 - row * H / 2) / high - .5) * math.pi / 2)
        for f, a in across:
            x, u, z = faces[3 * row + f](a, b)
            n = 1 / math.sqrt(x * x + u * u + z * z)
            grey.append(round(scene(x * n, u * n, z * n)))
    frame = b"FRAME\n" + grey + bytes([128]) * (W * H // 2)
    with open(path, "wb") as f:   # two pictures, a minute each
        f.write(b"YUV4MPEG2 W%d H%d F1:60 Ip A1:1 C420mpeg2\n" % (W, H) + 2 * frame)


def opened(app, film):
    began = time.monotonic()
    try:
        return c.open_app(app, film)
    except c.NotChecked as e:   # it waits a whole minute, unless the player ends by itself
        if "did not come on" in str(e) and time.monotonic() - began < 59:
            raise c.IpcError("it ended by itself as the film opened") from e
        raise


def picture(app, box, faults):
    film = os.path.join(box, "drawn_eac360.y4m")   # the name says what it is
    draw(film)
    run, look = opened(app, film), [0, 0]
    try:
        run.ipc.command("set_property", "pause", True)
        kind = run.get("glsl-shader-opts").get("vr_projection")
        if kind != "4":
            raise c.NotChecked(f"the player reads the drawn cube as layout {kind}, not 4")
        for name, right, up in LOOKS:
            if right or up:
                got = run.ask("vp-test-vr-turn", str(right), str(up), reply="vp-test-vr-turn-done", limit=vr.TURN_LIMIT)
                if not got or not got[0][:1].isdigit():
                    faults.append(f"{name}: the picture did not turn ({got})")
                    return
                look = [look[0] + right, look[1] + up]
            time.sleep(1)
            vr.settle(run)
            png = os.path.join(box, name + ".png")
            run.ipc.command("script-message", "vp-test-grab", png)
            if c.wait_for_grab(run.ipc, png, 60) != "ok":
                raise c.NotChecked("the app could not save its window's picture")
            with Image.open(png) as im:
                (w, h), pixels = im.size, im.convert("RGB").load()
            f = min(w, h * 16 / 9) / 2 / c.ACROSS
            yaw, pitch = (math.radians(a) for a in look)
            rows, values = [], []
            for j in range(-44, 45):
                for i in range(-79, 80):
                    x, y = w / 2 + i * f * c.ACROSS / 80, h / 2 - j * f * c.ACROSS / 80
                    px, py = (int(x) + .5 - w / 2) / f, (h / 2 - int(y) - .5) / f
                    u, a = py * math.cos(pitch) + math.sin(pitch), math.cos(pitch) - py * math.sin(pitch)
                    r, a = px * math.cos(yaw) + a * math.sin(yaw), a * math.cos(yaw) - px * math.sin(yaw)
                    n = math.sqrt(r * r + u * u + a * a)
                    v = scene(r / n, u / n, a / n) / 255
                    rows.append((1, v, v * v))   # the screen's own tone may differ a little
                    values.append(sum(pixels[int(x), int(y)][:3]) / 3)
            k = c.solve(rows, values)
            off = max(abs(v - sum(p * q for p, q in zip(k, row))) for row, v in zip(rows, values))
            print(f"  {name}: at most {off:.1f} of 255 off, in a window of {w}x{h}", flush=True)
            if off > MOST or k[1] < 100:
                faults.append(f"{name}: {off:.0f} of 255 off")
        if not run.get("glsl-shaders"):   # the player has left the chip (#699)
            raise c.NotChecked("the graphics chip refused the drawing; the processor made the picture")
    finally:
        run.end()


def speed(args):
    clip, why = vr.make_clip("ffmpeg", args.work, args.libmpv)
    if why:
        raise c.NotChecked(f"no 8K clip: {why}")
    run, lost = opened(args.app, clip), {}
    try:
        own = run.get("glsl-shader-opts")
        cube = dict(own, vr_projection="4", vr_stereo="0")
        views = {"VR180": own, "cube, ahead": cube, "cube, a corner": dict(cube, vr_yaw="45", vr_pitch="35")}
        for name in 3 * list(views):
            run.ipc.command("set_property", "file-local-options/glsl-shader-opts", ",".join(f"{k}={v}" for k, v in views[name].items()))
            run.seek(.5)
            run.ipc.command("set_property", "pause", False)
            a = vr.wait_position(run, 1, 60), run.frames_drawn(), vr.drop_counts(run)
            b = vr.wait_position(run, 4, 60), run.frames_drawn(), vr.drop_counts(run)
            if None in a + b:
                raise c.NotChecked("the 8K clip did not play")
            n = round((b[0] - a[0]) * vr.FPS)
            gone = max(b[2] - a[2], n - (b[1] - a[1]) - 2, 0)
            lost.setdefault(name, []).append(min(100 * gone / n, 100))
    except (c.IpcError, OSError) as e:
        if run.killed.is_set():   # by measure_vr.py's own time limit
            raise c.NotChecked("it took over ten minutes") from e
        raise
    finally:
        run.end()
    print("  speed, only a note: of an 8K film's 60 frames a second lost: "
          + "; ".join(f"{name} {c.middle_of(each):.1f} %" for name, each in lost.items()), flush=True)


p = argparse.ArgumentParser()
p.add_argument("--app", required=True)
p.add_argument("--libmpv")
p.add_argument("--work", default=os.path.join("build", "vr-clips"))
args = p.parse_args()
box, faults, unchecked = tempfile.mkdtemp(prefix="vpcube-"), [], []
try:
    picture(args.app, box, faults)
    try:
        speed(args)
    except c.NotChecked as e:
        print(f"  speed: not measured, {e}")
except c.NotChecked as e:   # only a chip that refused says nothing against the player
    (unchecked if "the graphics chip refused" in str(e) else faults).append(str(e))
except c.IpcError as e:
    faults.append(f"the player went away ({e})")
except OSError as e:
    unchecked = [f"a file could not be read or written, or the player not started ({e})"]
finally:
    shutil.rmtree(box, ignore_errors=True)
print("FAIL: " + "; ".join(faults + unchecked) if faults else "NOT CHECKED: " + unchecked[0] if unchecked else "PASS")
```

## The verdict

**PASS** (the installer can go into the release) needs all of these:

- the summary says `PASS`, `Version: 0.9.1` and `a648619`, with PASS for
  the smoke test, the window-size test and the install (a smoke test that you ran
  yourself, as step 3 says, counts for the first and the last);
- step 4 says `Full test run: no new failures`,
  `aShaderTheChipRefusesGivesWayToTheFilter` passed in it (or failed there by chance, as
  below; a `SKIP` is a FAIL), `left.py` says `PASS` or `NOT
  CHECKED`, and `lists.py` says `PASS`;
- step 5: `vr_file_again.py` and `compare_vr_view.py` say `PASS`, and `cube.py` says
  `PASS` or `NOT CHECKED`. If `compare_vr_view.py` says `NOT
  CHECKED` in both runs, and in the second only because the view before loses frames
  here too, look at the two numbers in the second run's last line: if the view now
  loses at most 1 point more (6 % after 5 %, say), it counts as passed, with both
  numbers beside the PASS. If more, it is a FAIL. With any other reason beside it, it
  stays NOT CHECKED. But `the app draws the view with FFmpeg's filter on
  this computer`, or `with the filter on this computer`, from any script of this page is a FAIL:
  the player gave this chip up;
- step 6: `keys` says `PASS`, and `disk`, `saved` and `network_folder.py` each say `PASS` or `NOT
  CHECKED`;
- the installer is kept, with its size and SHA-256.

A test that failed by chance (as above) doesn't change a PASS, also
where the summary or step 4's last line shows it. Nor does one that the lost screen
excuses, once its step has passed again. With `disk`, `saved`, `network_folder.py`, `cube.py` (but see below) or `left.py` NOT
CHECKED, write "PASS, the pulled-out disk not checked", "PASS, the film saved again not
checked", "PASS, the silent network folder not checked", "PASS, the cube film not checked" or "PASS, the
Left key not checked": Linux has tried all five. `black` changes no verdict unless it says `FAIL`, or that the app
draws the view with the filter; steps 7 and
8 change none: report them beside it.

If `cube.py` says `the graphics chip refused the drawing`, that is no FAIL: the player then makes the
picture with the processor, as it should. Write "PASS, but the graphics chip refused the cube view", with the
line, leave step 8 out, and Cloud decides what follows.

Anything else that failed makes it a **FAIL**, also if the screen was lost as well:
Cloud fixes it, so change nothing here. If nothing failed but something above
couldn't be run, the verdict is **NOT FINISHED**, with what and why: never count it
as passed. 4K decoding and the format test stay out here: this PC has no FFmpeg,
and the Mac runs both.

Set `For: Cloud`, whatever the verdict. The one exception: `For: Windows` where it is
NOT FINISHED only because of the screen, the disk space or a Video Player that stayed
open. Then tell the owner what to switch on, unlock, free or close, and to paste the
same text again.

## Replies
