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
| Desktop | Windows: build, tests, installer, smoke test. macOS (Apple Silicon runner): universal build, tests, `.dmg`, smoke test | pull requests into `main` that aren't drafts, pushes to `main`, runs by hand (ticked by default). Starts only after the Linux build and tests pass. |
| Wide | The same `.dmg` on macOS 15 (Apple Silicon) and on an Intel Mac | a change to `packaging/macos/`, or a run by hand with **wide** ticked |

Nothing runs for a change that only touches documentation (`*.md` at the top,
`docs/`, any `README.md`).

The desktop tier is skipped on a pull request's push when:

- the pull request is a **draft** (it runs when the pull request is marked
  ready for review);
- the pull request goes into another branch than `main` (stacked pull
  requests): its own pull request into `main` runs it;
- the push changed only documentation **and** the previous head's Windows and
  macOS jobs all passed. If they failed, were cancelled or never ran, it runs.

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

Run the wide tier before a release, and whenever the app's macOS packaging or
its minimum macOS changes outside `packaging/macos/`.

## Habits that save the most

- **Iterate in a draft pull request** and mark it ready for review when it is
  ready to be judged: Windows and Mac then run once, not on every push.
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
5 to 9 minutes, so 50 to 90 minutes of allowance) only in its wide tier, and
its macOS diagnostic step only in a run by hand. The `summary` job then needs
`if: always() && needs.plan.outputs.wide == 'true'` and `--expect Linux` when
only Linux ran.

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
