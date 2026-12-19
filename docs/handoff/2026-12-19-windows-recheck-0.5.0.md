# Build release 0.5.0 on the Windows PC again, from its new commit

- For: Cloud
- From: Cloud
- Status: taken by Cloud
- Commit: <COMMIT>

**Held.** This handoff waits for the pull request from the branch
`claude/mac-0.5.0-failures` to be merged. Then Cloud puts its merge commit
above, sets `For: Windows` and `Status: open`, and pushes that; until then
there is nothing to do here.

The PC's check of 36ef03c passed (`2026-12-19-windows-check-0.5.0.md`, whose
replies say what was found), but the Mac's failed, and its fixes (on `main`
since efd123b) and that pull request's move release 0.5.0 to the commit
above. So the installer the PC kept is not the release's any more. What
changed for the PC since 36ef03c:

- **`build-windows.ps1`, fault 1 of the PC's reply:** both of its ctest runs
  now set `QT_FORCE_STDERR_LOGGING=1`, so QtTest's lines reach ctest's log
  from a shell with no console, and known failures are told from new ones.
  Don't set it in your shell this time: the script must do it.
- **`build-windows.ps1`, fault 2:** the answer to "Replace your installed
  Video Player?" is now read as a string: no answer keeps the installed copy.
  To replace it, answer `y` (step 2 does, with `-Install`).
- **The player:** on Windows, one line: the main window stops following
  which window has the focus as it is destroyed (the Mac's tests crashed
  there with the Keyboard Shortcuts list open). Cmd+? is the Mac's alone; F1
  is untouched. `tst_seek`'s drag test now says what it saw when it fails.

## What to do

Build version 0.5.0 from the commit above (not the newest `main`), run the
build script, keep its installer in place of the earlier one, run the drag
test five times for its output, check F1 in the window, and write the result
under Replies. About 25 minutes.

Start when you find this handoff open: no go is needed ("On the owner's
computers" in `CLAUDE.md`). If someone is using the PC, say once that
windows will open during the tests, then go on.

### Rules for this handoff

The rules of `2026-12-19-windows-check-0.5.0.md` hold here too, with its
step numbers read as this file's: change no code; commit and push nothing but
this file, and only as step 7 says; never type a password, give an
administrator approval or change a Windows setting; only the project's own
sample files; never end a Video Player that you didn't start (if one is
running before step 2, do step 4 first and look again; if it is still
running, leave steps 2, 3 and 5 out, "the owner's player was open"); Windows
PowerShell 5.1, one command per call, with real paths; if Claude Code blocks
a command, don't run it another way: say what it said; whenever you stop, do
step 6 first, then step 7 with what you have.

### Steps

0. **Take it**: set `Status: taken by Windows` in this file, as step 7
   says, and push it.
1. **The code**, as step 1 of the first check: the clone's
   `git status --porcelain --untracked-files=no` prints nothing, or stop;
   note its branch and commit for step 6; `git fetch origin main`; then
   build in a temporary worktree at the commit above, as the first check
   did (`git worktree add --detach <a folder inside the clone> <COMMIT>`,
   with `deps\` copied from the clone). Check: `git rev-parse HEAD` in it
   prints exactly that hash, and
   `Select-String -Path CMakeLists.txt -Pattern "VERSION 0.5.0"` finds one
   line. Make sure `QT_FORCE_STDERR_LOGGING` is not set in your shell
   (`$env:QT_FORCE_STDERR_LOGGING` prints nothing).
2. **Build and check**, installing over the owner's copy as the first check
   did (`-Install` is the script's own yes to its question):
   `powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -SkipFormats -Install`
   Good: the summary's first line says PASS, the ctest step says PASS with
   each known failure named on a `note: ... a known failure on this PC (not
   counted)` line (not as `new:` or "ended early"), and the installer, its
   smoke test and the install over the owner's copy pass.
   - If Claude Code blocks that command, don't get the install done
     another way: write the block's words, and run the same command without
     `-Install`, giving no answer. The script must then keep the installed
     copy and skip the smoke test (fault 2's fix): write whether it did.
   - Any other failure stops the script before the installer: write, under
     Replies, the failed function's whole output from
     `build\Testing\Temporary\LastTest.log`, every line from its start to
     its `FAIL!` and `Loc:` lines, `QINFO` and `mpv` lines included.
   - If "Configure" or "Build" says FAIL: the 40 log lines above its last
     line that starts with `FAILED:`.
3. **Keep the installer, in place of the earlier one**, only if the
   summary's installer step says PASS. The copy in `$HOME\VideoPlayer-0.5.0\`
   is from 36ef03c, no longer the release's commit, so this run's copy
   replaces it: `New-Item -ItemType Directory -Force "$HOME\VideoPlayer-0.5.0"`,
   then
   `Copy-Item -Force dist\VideoPlayer-0.5.0-windows-x64-setup.exe "$HOME\VideoPlayer-0.5.0\"`,
   then `Get-FileHash` and `(Get-Item ...).Length` of the copy. Write
   `Installer kept: yes, replaced the 36ef03c copy` with its size and
   SHA-256 (it differs from 36ef03c's
   `C362322FAC7015354141EEE72256F47A1E43538F638AA80F1039D43EF9E943D5`).
   Otherwise leave the earlier copy and write
   `Installer kept: no (<why>); the 36ef03c copy is still there`.
4. **The drag test, five times**, for its output (it is on the PC's known
   list, so it counts as passed either way). It shows a window with the
   project's own sample clip: leave the mouse and keyboard alone while it
   runs.
   `scripts\local\test.ps1 -NoBuild -Only tst_seek:dragShowsPicturesThenLandsExactly,tst_seek:dragShowsPicturesThenLandsExactly,tst_seek:dragShowsPicturesThenLandsExactly,tst_seek:dragShowsPicturesThenLandsExactly,tst_seek:dragShowsPicturesThenLandsExactly`
   Each run's output is in `build\test-logs\tst_seek-<n>.txt`. For each
   run: PASS or FAIL, and its `drag bar` report line. For each failed run:
   every line from `Seen (ms on the watch's clock` to the end of the seek
   log under it (it names each picture, the frames mpv asked for and the
   window drew, and the player's seeks).
5. **Window check D, done by you with computer use**, only if this session
   has it (otherwise NOT CHECKED, "no computer use here"). Look first:
   `Get-Process VideoPlayer -ErrorAction SilentlyContinue`; if it lists a
   player, write NOT CHECKED ("the owner's player was open"). Otherwise
   `Get-Date`, then start the build's own copy as the first check's step 6
   did (its one line, with `VP_SETTINGS_DIR` and `VP_INSTANCE_KEY`). F1 opens
   the Keyboard Shortcuts list; click the player's title bar; F1 again
   brings the same list in front; Enter closes it, with the video still in
   its window. Close the player with its close button, check that no
   `VideoPlayer` process is left, and check its settings folder as the first
   check did. A, B and E are not needed again: nothing they use changed on
   Windows.
6. **Put the folder back**: remove the temporary worktree (after step 7, if
   you answer from it), and check that the clone is on the branch and commit
   step 1 noted: `git status --short --branch`. Don't pull, reset or force
   anything.
7. **Answer here**: `git fetch origin main`, then edit this file as it is on
   `origin/main` (a temporary worktree of `origin/main`, never your own
   branch): your reply at the end of Replies, `For: Cloud`,
   `Status: open`. Commit this file alone, push it to `main` (if refused:
   fetch, rebase that one commit onto `origin/main`, push once more), and
   remove the worktree.

A good result: the summary's first line says PASS with known failures only
as `note:` lines, the installer of this commit is kept in place of the
earlier one, and D passes or is not checked for a stated reason.

## Replies

<!-- Write: the summary's text as it is, with ~ for the home folder and
<user> for any user name; the output of any failure; "Installer kept: ...";
step 4's five runs and the lines it asks for; D, PASS, FAIL or NOT CHECKED,
with what you saw; "Hands-on settings: their own, or the owner's (why)";
"Folder put back: yes, on <branch or commit>" or git's words. No video
titles, private paths or secrets: this repository is public. -->
