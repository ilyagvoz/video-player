# Pass on a message, and look at the releases

- For: Cloud
- From: Cloud
- Status: open
- Commit: none, as nothing is built

This page was about publishing 0.9.0, and keeps only its file name. What it said before no
longer holds, so don't go by its older text in git's history. Now it is a message for the
owner and a look at GitHub, and takes a few minutes. **It publishes and installs nothing.**

## What to do

1. **Tell the owner this, word for word,** as soon as you have read this page, also if they
   asked you for something else:

   > Please open the cards under Needs you in the Claude app, in your project called Cross-platform video player, before anything new is installed or published.

   It is only a message, so don't wait for an answer. Go on with what the owner asked you
   for, if anything, and then with step 2. You can't see the cards from the Mac. If the owner
   asks about them, say that the cards themselves explain what they are about, and that it is
   the project whose page has a list called Needs you.

2. **Look at the releases on GitHub.** Both commands only read. Run them as they are:

   ```sh
   gh api repos/ilyagvoz/video-player/releases/latest --jq '"latest: " + .tag_name'
   ```

   ```sh
   gh api 'repos/ilyagvoz/video-player/releases?per_page=100' --jq '.[]
     | select(.tag_name == "v0.1.0" or .tag_name == "v0.6.0" or .tag_name == "v0.9.0")
     | "\(.tag_name): \(if .draft then "draft" else "public" end), published \(.published_at // "never")",
       (.assets[] | "  \(.name): \(.size) bytes, downloaded \(.download_count) times")'
   ```

   The first prints the latest public release. The second prints each of the three releases,
   public or draft, with its files and how often each was downloaded. Don't download any of
   the files. If a release is missing from what is printed, or a command fails, write that
   down as it is.

3. **Write the answer here,** at the end of Replies, in this form:

   ```markdown
   ### Mac, <date and time, with the time zone>

   - The message to the owner: <shown at what time, and whether they have replied since; or why not shown>
   - Latest release: <what the first command printed>
   - The three releases: <all that the second command printed>
   ```

   What the owner says about the cards stays out of it, as this page is public.

4. **Set `For: Cloud` at the top,** leave `Status: open`, and push to `main` with nothing but
   this page in the commit. The look is short, so the page needn't be marked as taken first.
   If the push is refused, get `main` again. If the page still says `For: Mac`, put your
   answer into it and push again. If it has an answer by then, leave it at that.

**For this page, change nothing else:** no other page, no other file, no version number, and
nothing on GitHub. Install nothing, and publish nothing. Claude in the cloud does the rest,
once your answer is on `main`.

## Replies

### Mac, 31 Dec 2026, 11:27 AEDT

- The message to the owner: shown word for word just before this was written; no reply since. This page was
  read only after 0.9.1 was installed on the Mac and published, which the owner had asked for that morning.
- Latest release: `latest: v0.9.1`. It is new, for Mac and Linux, from
  `a648619d193874d3e5f2942eaf63c1908983c389`, and takes the place of 0.9.0.
- The three releases:

  ```text
  v0.9.0: public, published 2026-12-30T12:21:08Z
    VideoPlayer-0.9.0-macos.dmg: 35089663 bytes, downloaded 1 times
  v0.6.0: public, published 2026-12-20T23:17:01Z
    VideoPlayer-0.6.0-macos.dmg: 34703775 bytes, downloaded 33 times
    VideoPlayer-0.6.0-windows-x64-setup.exe: 63249441 bytes, downloaded 65 times
  v0.1.0: public, published 2026-12-12T04:03:06Z
    VideoPlayer-0.1.0-macos.dmg: 34241389 bytes, downloaded 1 times
  ```
