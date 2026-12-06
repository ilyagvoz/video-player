# CI: which checks run when

GitHub Actions minutes are the scarce resource here. The repository is
private, so every job draws on the account's monthly allowance, where **a Mac
minute counts as 10 and a Windows minute as 2**, and **every job is rounded up
to a whole minute**. A Mac job that runs for 70 seconds costs 20 minutes of
allowance. Before this setup, each push to a pull request ran up to four Mac
jobs, and one afternoon of work used about 1,500 minutes.

So the checks come in three tiers. A short first job (`plan`, from
`.github/workflows/plan.yml` and `scripts/ci/plan-checks.sh`) decides which
tiers a run gets, and writes its reason on the run's summary page.

| Tier | Jobs in CI | Runs on |
|---|---|---|
| Linux | Linux build and tests, Linux debug (app quits cleanly) | every push to a pull request, every push to `main`, every run by hand |
| Desktop | Windows: build, tests, installer, smoke test. macOS (Apple Silicon runner): universal build, tests, `.dmg`, smoke test | pull requests that aren't drafts, pushes to `main`, runs by hand (ticked by default). Starts only after the Linux build and tests pass. |
| Wide | The same `.dmg` on macOS 15 (Apple Silicon) and on an Intel Mac | desktop runs of a pull request whose changes touch `packaging/macos/` (once they have passed, later pushes that don't touch it again skip them; a failure is never skipped over), a push to `main` that touches it, or a run by hand with **wide** ticked |

A pull request whose changes, taken together, touch only documentation
(`*.md` at the top, `docs/`, any `README.md`) runs nothing, and so does a
push to `main` that touches only documentation. (For a pull request GitHub
looks at the whole pull request, not at the latest push.)

The desktop tier is skipped on a pull request's push when:

- the pull request is a **draft** (it runs when the pull request is marked
  ready for review);
- the push changed only documentation (a file moved out of the code into
  `docs/` doesn't count), it simply adds commits to the previous head (no
  force-push or rebase), **and** that head's Windows and macOS jobs all
  passed. If they failed, were cancelled or never ran, it runs. The same
  head's wide-tier jobs of the workflow at hand (its `wide-checks`; in the
  format playback workflow "Play formats on macOS" and "on Windows") must not
  have failed, been cancelled or still be running either: otherwise the run
  plans the desktop and wide tiers again, so a red Mac or Windows run never
  turns into a skipped one. That earlier
  result was for the pull request merged with `main` as it was then; if
  `main` has moved a lot since, run it by hand before merging.

## Running more by hand

Actions tab → **CI** → **Run workflow** → pick the branch → tick **desktop**
and/or **wide**. The checks show up on that commit, so on its pull request
too. From the command line:

```sh
gh api -X POST repos/ilyagvoz/video-player/actions/workflows/ci.yml/dispatches \
  -f ref=<branch> -f 'inputs[desktop]=true' -f 'inputs[wide]=true'
```

(This works once the workflow is on `main`, as GitHub only offers it for
workflows on the default branch.)

Run the wide tier before a release, and whenever something outside
`packaging/macos/` could change how the `.dmg` runs on other Macs (its
minimum macOS, for example, which is set in the workflow).

## Habits that save the most

- **Iterate in a draft pull request** and mark it ready for review when it is
  ready to be judged: Windows and Mac then run from that point on, not on
  every push of the work in progress.
- Push fixes together rather than one by one. A newer push cancels the run of
  an older one on the same pull request, but whatever Mac minutes it already
  used are spent.
- Keep job count low: two one-minute Mac jobs cost twice one two-minute job.
  Add new Mac or Windows steps to the existing desktop jobs rather than as new
  jobs.

## Wiring a new job or workflow

In `ci.yml`, a desktop job has

```yaml
    needs: [plan, linux]
    if: needs.plan.outputs.desktop == 'true'
```

and a wide one `if: needs.plan.outputs.wide == 'true'`. Name Windows and
macOS jobs so their names start with `Windows` or `macOS`: the plan step reads
the previous head's checks by those names.

Another workflow calls the plan the same way, with its own regex for the
files whose change should turn its wide tier on:

```yaml
permissions:
  contents: read
  checks: read

jobs:
  plan:
    uses: ./.github/workflows/plan.yml
    with:
      wide-paths: '^tests/formats/'
```

For the format playback workflow that means: making the clips and playing
them on Linux on every push; playing them on Windows and macOS (one Mac job of
5 to 9 minutes, so 50 to 90 minutes of allowance) only in its wide tier, that
is when the playback engine or the test changes, or by hand; and its macOS
diagnostic step only in a run by hand. The results table then expects only
Linux when only Linux ran.

The plan step decides from GitHub's answers about the previous head; when
GitHub's API fails, it runs the tier in question rather than skipping it.
`tests/ci/plan-checks-test.sh` checks its decisions against a fake API (the
Linux job runs it); add a case there with any change to the plan.

## Costs, measured

From the runs of 6 December 2026, with libmpv already in the cache, in
minutes of allowance (job time rounded up, times 10 for Mac and 2 for
Windows):

| Job | Typical | Allowance |
|---|---|---|
| Plan | under 1 min, Linux | 1 |
| Linux build and tests | 1-3 min | 2-3 |
| Linux debug | 1-2 min | 2 |
| Windows with installer | 3-4 min | 8 |
| macOS universal `.dmg` | about 2 min (10 when libmpv is built from source) | 20-30 (100) |
| Each extra Mac | under 1 min | 10 |
| Format playback, macOS | 5-9 min | 50-90 |
| Format playback, Windows | 4-6 min | 10-12 |

The macOS libmpv build is cached by the hash of
`packaging/macos/build-libmpv.sh`, where every library's version is pinned,
so it is rebuilt only when a pin changes. A pull request's cache is visible
only to that pull request, while `main`'s is visible to all: the run on
`main` after a pin change fills it for everyone.
