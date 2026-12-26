# Publish 0.7.0 from the Mac

- For: Mac
- From: Cloud
- Status: open
- Commit: 6b0f7c34674c2227acb0050f19043f052cb0a29c

The PC and the Mac have both checked 0.7.0 at this commit, and it passed (their
answers are in git's history: the PC's in `ea0d2d8`, the Mac's in `c24e4d8`). The
PC's installer is in the draft release `v0.7.0`, and the checked disk image is on
this Mac. What is left is to add the disk image, publish the release, and look at
it as a stranger would. The script below does all of that. It takes about five
minutes, sends 34 MB and downloads 98 MB. No window opens, and the owner can go on
using the Mac, as long as it doesn't go to sleep.

**This handoff waits for the owner's yes (step 1).** Once 0.7.0 is public, anyone
can download it, and that can't be quietly taken back. So this one step needs the
owner's word, although `CLAUDE.md` lets you publish without asking. This file isn't
that word, and neither is "pick up the open handoffs".

**If it says `taken by Mac` and has no answer under Replies,** however recent that is,
an earlier session was probably cut off. Don't wait a day: begin at step 1 all the
same.

## What to do

Do only this. Build nothing, run no tests, and change nothing on GitHub but what
the script does and this file. The old draft `v0.5.0` stays as it is, and so does
`~/VideoPlayer-0.7.0` on this Mac. The check of 0.8.0 is on hold: leave it alone,
also when this is done.

If another page in this folder on `origin/main` says that 0.7.0 must not go out,
stop here and tell the owner what it says. The two checks of 0.8.0 don't say that.
They call publishing 0.7.0 the owner's own step, by their prompt: the yes in step 1
now stands in for that prompt.

1. **Ask the owner, once, in this session:**

   > Publish Video Player 0.7.0 now? Anyone can then download it, and that can't be
   > quietly taken back.

   Only a yes that the owner gives here, after the question, counts. With a no, or
   without an answer, do nothing at all: no `taken`, no script. Say that nothing was
   changed and that you'll ask again when they next want this done, and end there.

   After a yes, say in one line that Claude Code may still ask before single commands,
   that a one-time yes to those is fine, and that they should stay near until you
   say that it has ended.

   If an earlier session was cut off, put this before the question: "An earlier
   session began this and left no answer. If it is no longer running:". After a yes,
   go on in the same way, but without setting `taken` again: it is on `main` already.
   The script looks at what is there first, and does nothing twice.
2. **Take it.** `git -C ~/video-player fetch origin main`, then

       git -C ~/video-player worktree add --detach ~/video-player/work/handoff-0.7.0 origin/main

   (Git ignores `work/`. If that folder is there already, leave it as it is, and use
   `handoff-0.7.0-2` in its place from here on.) Read this file and the folder there
   once more: if this has been answered or put on hold meanwhile, or another page now
   speaks against it, stop and tell the owner. Else, in that worktree, set
   `Status: taken by Mac` in this file, commit this file alone, and push it with
   `git push origin HEAD:main`. If `main` has moved and the push is refused, fetch,
   check out `origin/main` there, look whether this is still open, and take it
   again. If it can't be pushed at all, don't run the script: tell the owner why,
   and end there.
3. **Get the script out of this file** with this command, not by copying it:

       awk '/^```bash$/{p=1;next} /^```$/{p=0} p' ~/video-player/work/handoff-0.7.0/docs/handoff/2026-12-26-mac-publish-0.7.0.md > ~/video-player/work/publish-0.7.0.sh

   `shasum -a 256 ~/video-player/work/publish-0.7.0.sh` must print
   `b0285d189759eaeffbac58105670fcb6b3698f67d982f65e63cd934148ece862`.
   If it prints anything else, don't run it: go on with step 6, with
   `STOPPED: the script in this file isn't the one that was tried` as the last line.
4. **Run it once:** `bash ~/video-player/work/publish-0.7.0.sh`, with the longest
   time limit you have. If it moves to the background, wait for it to end, for up to
   30 minutes. If it still runs then, end it (it is yours) and count it as cut off.

   Only if it was cut off with no last line as below, and is no longer running, run
   it once more. If that is cut off too, it counts as NOT SURE.
5. **Read its last line:**

   | It begins with | It means |
   |---|---|
   | `DONE` | 0.7.0 is public, and both downloads are the checked files |
   | `STOPPED` | This run published nothing. It also counts as STOPPED if you couldn't run the script, or weren't allowed to |
   | `PUBLISHED, BUT` | 0.7.0 is public, but one thing about it is wrong or couldn't be confirmed |
   | `NOT SURE` | 0.7.0 may be public or not |

   **Unless it says `DONE`, repair nothing.** Don't run it again, don't try another
   way, don't take the release back, and delete nothing on GitHub. Go on with step 6:
   Claude in the cloud looks at it from there. Publishing after that, by anyone, takes
   a new yes from the owner.
6. **Answer here,** whatever the last line was. In the worktree of step 2, fetch and
   check out `origin/main`, add the answer at the end of Replies, under
   `### Mac, <date and time>`, set `For: Cloud` and `Status: open`, commit this file
   alone, and push it. If the push is refused, fetch, rebase onto `origin/main`, and
   push again. The answer holds:
   - that the owner said yes in this session;
   - the last line, word for word (your own, beginning with `STOPPED:`, if the script
     didn't run);
   - `GitHub holds for v0.7.0:` and the lines right under it, as the script printed
     them (or "not reached");
   - any error that it or `gh` printed, how often it ran, and the words of any
     command that was refused.

   This repository is public: write `~` for the home folder and `<user>` for a user
   name. Once the answer is on `main`, remove the worktree
   (`git -C ~/video-player worktree remove ~/video-player/work/handoff-0.7.0`) and
   `~/video-player/work/publish-0.7.0.sh`. If it can't be pushed, keep both and tell
   the owner so.
7. **Tell the owner** in plain words what the last line means, and that the answer is
   on `main`, so there is nothing to copy. Then end there.

## The script

```bash
#!/bin/bash
# From the PC's reply:
exe_name='VideoPlayer-0.7.0-windows-x64-setup.exe'
exe_size='63265780'
exe_sum='620e64d0815f8d1038628f0901272bf61c1bf0cfd54fa74d464184d6b82f857d'

version=0.7.0
commit=6b0f7c34674c2227acb0050f19043f052cb0a29c
dmg_name=VideoPlayer-0.7.0-macos.dmg
dmg_size=34250566
dmg_sum=10d5cc5d4716095ff16e97795e9e08242d3b1861097453e1fc926f336f29a4c5
dmg="$HOME/VideoPlayer-0.7.0/$dmg_name"
repo=ilyagvoz/video-player

stop() { echo "STOPPED: $1 This run published nothing."; exit 1; }
but() { echo "PUBLISHED, BUT: $1"; exit 1; }
sha() { shasum -a 256 "$1" | cut -d' ' -f1; }
tmp=$(mktemp -d) || stop "This Mac couldn't make a temporary folder."
# What GitHub holds for this version: draft or not, commit, then each file.
look() {
    gh api "repos/$repo/releases?per_page=100" --jq ".[]
        | select(.tag_name == \"v$version\")
        | [.draft, .target_commitish],
          (.assets | sort_by(.name)[] | [.name, .size, .state, .digest])
        | map(tostring) | join(\" \")"
}
tag() {
    gh api "repos/$repo/git/matching-refs/tags/v$version" \
        --jq ".[] | select(.ref == \"refs/tags/v$version\") | .object.sha"
}
latest() { gh api "repos/$repo/releases/latest" --jq "$1"; }
# Asks again for a while, until the command after $1 answers $1.
wait_for() {
    want=$1
    shift
    for i in 1 2 3 4 5; do
        have=$("$@") && [ "$have" = "$want" ] && return 0
        sleep 3
    done
    return 1
}

# 1. The PC's three values are filled in, and aren't the old build's.
[ "$exe_name" = "VideoPlayer-$version-windows-x64-setup.exe" ] &&
    echo "$exe_size" | grep -Eqx '[0-9]+' &&
    echo "$exe_sum" | grep -Eqx '[0-9a-f]{64}' ||
    stop "The Windows installer's name, size or SHA-256 is missing from the prompt."
[ "$exe_sum" != 982b5dc0fb688f398f6353f0708dd9f0d80621a7883e42ff421207744b09c5d6 ] ||
    stop "The prompt names the PC's old installer, which must not go out."

# 2. This Mac may change the repository, and has the checked disk image.
[ "$(gh api "repos/$repo" --jq .permissions.push)" = true ] ||
    stop "GitHub didn't confirm that this Mac may publish. It may be offline, not signed in, or without the gh tool."
[ -f "$dmg" ] || stop "The checked disk image isn't on this computer."
[ "$(wc -c < "$dmg" | tr -d ' ')" = "$dmg_size" ] && [ "$(sha "$dmg")" = "$dmg_sum" ] ||
    stop "The disk image on this Mac isn't the one that was checked."

# 3. The release text on main is finished and names both files.
notes="$tmp/notes.md"
gh api -H "Accept: application/vnd.github.raw" \
    "repos/$repo/contents/docs/release-notes/$version.md?ref=main" > "$notes" ||
    stop "The release text couldn't be read from GitHub."
grep -F "$dmg_name" "$notes" | grep -Fiq "$dmg_sum" &&
    grep -F "$exe_name" "$notes" | grep -Fiq "$exe_sum" ||
    stop "The release text doesn't name the SHA-256 of both checked files."
if grep -Eiq "to be written|isn't released yet" "$notes"; then
    stop "The release text isn't finished."
fi

# 4. GitHub holds one release of this version, with the checked installer.
exe_line="$exe_name $exe_size uploaded sha256:$exe_sum"
dmg_line="$dmg_name $dmg_size uploaded sha256:$dmg_sum"
draft_exe=$(printf '%s\n' "true $commit" "$exe_line")
draft_both=$(printf '%s\n' "true $commit" "$dmg_line" "$exe_line")
public_both=$(printf '%s\n' "false $commit" "$dmg_line" "$exe_line")
have=$(look) || stop "GitHub didn't say which releases it has."
echo "GitHub holds for v$version:"
echo "${have:-nothing}"

if [ "$have" != "$public_both" ]; then
    if echo "$have" | grep -q '^false '; then
        but "GitHub had a public $version before this run, and doesn't hold just the one release that was checked."
    fi
    [ -n "$have" ] || stop "GitHub has no draft of $version with the PC's installer."
    [ "$have" = "$draft_exe" ] || [ "$have" = "$draft_both" ] ||
        stop "What GitHub holds for $version isn't one draft with the installer that the PC checked."
    there=$(tag) || stop "GitHub didn't say which tags it has."
    [ -z "$there" ] || stop "GitHub has a tag v$version already, and it shouldn't."

    # 5. Add the disk image, and prove that both files are there, whole.
    if [ "$have" = "$draft_exe" ]; then
        gh release upload "v$version" "$dmg" --repo "$repo" ||
            stop "GitHub reported an error while the disk image was being added to the draft."
    fi
    wait_for "$draft_both" look || { echo "$have"; stop "GitHub didn't show both checked files in the draft."; }

    # 6. Publish.
    gh release edit "v$version" --repo "$repo" --draft=false --target "$commit" \
        --title "Video Player $version" --notes-file "$notes"
    if ! wait_for "$public_both" look; then
        echo "$have"
        echo "NOT SURE: GitHub didn't show whether $version is public now. Claude in the cloud has to look."
        exit 1
    fi
fi

# 7. Look at it as a stranger would, without signing in.
wait_for "$commit" tag || but "GitHub didn't confirm that its tag is on the checked commit."
wait_for "v$version" latest .tag_name ||
    but "GitHub didn't confirm that it is the latest version."
wait_for "$(cat "$notes")" latest .body ||
    but "GitHub didn't confirm that its text is the finished one."
for f in "$dmg_name $dmg_sum" "$exe_name $exe_sum"; do
    name=${f% *}
    curl -fsSL --retry 5 --retry-delay 3 --retry-all-errors -o "$tmp/$name" \
        "https://github.com/$repo/releases/download/v$version/$name" ||
        but "$name couldn't be downloaded."
    [ "$(sha "$tmp/$name")" = "${f#* }" ] || but "the public $name isn't the checked file."
done
echo "DONE: Video Player $version is public, with both checked installers: https://github.com/$repo/releases/tag/v$version"
```

## Replies
