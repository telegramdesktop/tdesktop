---
name: process-inbox
description: Process the local ignored ai-tdesktop inbox into durable, independently testable Telegram Desktop task records while task execution worktrees remain active. Use when the user invokes $process-inbox or /process-inbox, asks to triage or process ai-tdesktop/inbox/inbox.md, or wants inbox notes, pasted images, or supplied videos routed into new or existing AI projects and dated tasks without implementing them.
---

# Process Inbox

When running in Grok Build, read `.grok/ai-workflow-adapter.md` completely
before any other host-specific delegation rule and apply its substitutions.

Before assigning workers, read [phase effort](../../shared/phase-effort.md)
and apply its scope-based effort selection and host mappings.

Turn the human-written ignored inbox into tracked planning artifacts. Route and
plan only: do not edit Telegram source, build, test, claim, or implement tasks.

## Workspace

Run from a Telegram Desktop checkout. Use the bundled helper with an available
Python 3 interpreter:

```bash
python3 .agents/skills/process-inbox/scripts/workspace.py inbox-ensure
python3 .agents/skills/process-inbox/scripts/workspace.py prepare
```

Use `python` or `py -3` when that is the host's Python 3 command. The helper:

- reads `Telegram/build/ai-machine-tag`;
- combines it with the checkout folder, for example `macbook-twork`;
- locates the sibling `ai-tdesktop` and `ai-tdesktop-worktrees` directories,
  with `AI_TDESKTOP_ROOT` and `AI_TDESKTOP_WORKTREES_ROOT` as overrides;
- ensures the isolated `inbox/<checkout-tag>` linked worktree exists without
  creating or inspecting the task execution worktree;
- snapshots the ignored inbox before planning and prints JSON paths.

`prepare` resumes the one active `.processing-*` snapshot when present. Save its
`transaction`, `digest`, `ai_main`, `inbox_worktree`, `inbox_branch`, and
`checkout_tag` values. Read raw input only from the transaction snapshot, not
from the live inbox.

The task execution `slot_worktree` may be dirty or have unpublished task work.
Ignore it completely while processing the inbox: do not read planning state
from it, write to it, stage it, commit it, rebase it, or publish it.

For a new transaction, `prepare` requires clean `ai_main` and `inbox_worktree`
state with no unpublished inbox commits. It fetches `origin` when configured,
fast-forwards local `master`, and fast-forwards the inbox branch before taking
the snapshot. If the inbox is empty, the machine tag is invalid, or either
inbox publication worktree is unsafe, stop without changing or clearing the
inbox. Never force-push shared AI history.

## Route and plan

Follow the shared [project-context policy](../../shared/project-context.md)
for discovery, selective expansion, and compact project/index artifacts.

Read these before planning:

- source checkout `AGENTS.md`;
- `ai_main/AGENTS.md`;
- [keep it simple](../../shared/keep-it-simple.md), the owner's rule for
  every requirement this planning writes;
- the transaction's `inbox.md` and every file it references.

**DON'T OVERENGINEER THE TASK.**
- A task asks for what the request needs and no more: no extra features,
  options or criteria, and no mechanism the plan should choose.
- It describes the normal-path behavior and names the never-happen outcomes
  the change can reach.
- Rare cases (interruptions, concurrent requests, failures, unusual input)
  only need to recover by the next use or restart. A task says no more than
  that about them.
- When a guide or another client's code handles something elaborately, route
  its behavior, not its machinery.
- Point the task at the closest shipped feature of this client as the level
  to match.

For each request, start with explicit task/project lineage and relevant task
metadata from `<inbox_worktree>`. Use project names/titles and targeted search
matches across live and archived projects to identify candidates, then read
their small overviews. Inspect relevant task specifications, input sections,
index entries, or detailed references when needed to resolve a dependency or
routing ambiguity. Do not load every project's overview or task history.

Some retained task directories have `superseded.yaml` instead of `state.yaml`.
They are durable aliases created by queue consolidation, not missing or reusable
paths. Follow `superseded_by` chains to their live task when deduplicating,
resolving prior receipt references, or checking whether a same-digest result
still exists. New dependencies and project links must name the final live task,
never an alias. A dated slug occupied by an alias still counts as a collision.
Some retired oversized tasks instead have `split.yaml`, whose `split_into`
list resolves to several live successors. Treat the retained directory as
history, deduplicate against all live successors, and never put the split id in
a new dependency or project link. A split path is also permanently occupied.

Use one disposable leaf planner when the harness supports delegation; instruct
it not to delegate. Otherwise perform the same work locally. The planner may
write a proposed routing file inside the ignored transaction, but only the
orchestrator writes tracked AI state.

Treat natural-language hints as evidence, not required syntax. Segment the
inbox into requests, then put every task into a project: an existing one, or a
new one when no existing project covers the area. There are no standalone
tasks; publication refuses a new task without a live project.

A project is a bundle of tasks and the branch they are performed on, not a
knowledge base. Its tasks run on a branch named by its slug, in tdesktop and
in each top-level submodule it changes. The workflow switches a checkout onto
that branch by itself, and every approval rebases the task's commits onto the
shared branch and pushes them, so the owner integrates finished work one
project branch at a time. Name a new project for the area its tasks touch, or
for the kind of work when several requests share one, in one to three words
such as `uploads`, `window-layout` or `code-health`, because the slug becomes
a branch name. Existing projects keep their slugs. Plan a long or experimental
project, such as a rewrite, as a task graph that can run for days: tasks that
migrate one part each, differential tests against the old implementation, and
`improve` tasks; the project planner extends it as results come in.

Never create a task whose work is to move an existing source commit between
branches: no backport, forward-port, cherry-pick, rebase, merge, branch sync,
or equivalent integration task. Branch placement is human release/history
coordination, not product work for the autonomous queue. When a request only
asks for that operation, record a receipt-only disposition naming the existing
source task or commit description and the requested target branch, then leave
the operation to the human. When new product work requires code shipped by an
earlier task, route only the product work and express the source task as a
dependency; do not create a companion task to bring that dependency onto a
branch.

Bias project assignment toward continuity. When a request follows from an
existing task, begin with that task's project and keep it unless independence
is affirmatively established. A task belongs to the existing project when it
builds on project code or behavior, requires source changes shipped by project
tasks, assumes the project's branch or accumulated context, or must be ordered
after project work. Touching shared infrastructure or an additional
non-project consumer does not by itself move the task elsewhere: projects
record feature and code lineage, not exclusive ownership of every touched
file.

Route a derived request to another project only when it remains coherent,
implementable, and independently testable in a checkout where the originating
project's changes are absent or reverted. Record that concrete independence
evidence in the receipt; "cross-cutting", "cleanup", or "broader than the
source task" is not enough. For a request without a source task, choose the
project of the area it touches: an existing project whose code, plan, prior
tasks or slug cover that area, otherwise a new one.

The API layer a request needs decides its project before area or continuity
does. When a request needs scheme that the `api.tl` on `private/alpha` lacks,
because it names a newer layer or uses a constructor or method only a newer
layer has, route it to the `layer<N>` project of that layer. Its tasks run on
`private/layer<N>`, which carries the owner's commits "Update API scheme to
layer N." and "Fix build after API scheme update to layer N." on top of
`private/alpha`. Create the project when it is missing, with a `project.md`
like the other `layer<N>` projects', and never ask the owner to choose: a
branch cut from `private/alpha` cannot build such a task. Keep the request in
an existing feature project only when that project's `private/<slug>` branch
already has the layer. Name the feature area in the receipt.

A release batch of unrelated regressions goes to the projects of the areas each
fix touches, not to one catch-all such as `fixes` or `misc`. Group requests
into one task only when they form one cohesive, independently testable
behavior that can be implemented, reviewed, and tested as one normal pass.

Split at product boundaries, not arbitrary file or line-count boundaries. A
request needs multiple tasks when two or more parts have their own useful
outcome and acceptance oracle, when a later part can consume an earlier part as
a stable dependency, or when the parts require materially different context,
failure analysis, or evidence setup. New network, persistence, concurrency or
ownership machinery plus application lifecycle/UI integration are especially
strong split signals when each can be exercised independently. Shared project
context, overlapping files, or one eventual feature does not by itself justify
paying one review and test loop over their combined implementation.

Do not over-split inseparable changes: keep a small API and its only caller
together when neither has a meaningful standalone result, and keep one atomic
behavior together when separating it would leave an unbuildable or untestable
intermediate state. For every proposed task, state the one shipped boundary it
owns and the direct evidence that can approve it without first implementing a
sibling. If that sentence needs several independent outcomes or several
unrelated instruments, split again.

This is the first scope gate, not an irrevocable ruling. Inbox planning uses the
request plus light source inspection and deliberately does not construct the
implementation plan. The later independent perform-task assessment sees exact
files, APIs, phases, ownership boundaries, and evidence design; it may veto the
single-task shape when that richer proof exposes independently shippable and
testable boundaries. That veto does not mean task sizing is based on elapsed
time or diff length, and it does not authorize the performer to mutate the
queue itself. The performer publishes `split-required`; the checkout scheduler
then launches a dedicated deep split transaction that creates replacements,
rewrites dependencies and project links, and retires the source with a durable
multi-target split record.

Project slugs are unique across `projects/` and `projects/archive/`. When a
request belongs to an archived project, restore it before routing to it:

```bash
python3 .agents/skills/process-inbox/scripts/workspace.py inbox-unarchive \
  --project <slug>
```

The helper moves the project back to `projects/<slug>`, rewrites its relative
links, and leaves the restored files staged for this transaction's commit.
Never point a task at a path under `projects/archive/`.

Briefly inspect Telegram source when needed to understand scope and testable
seams. Do not plan implementation internals and do not modify the source tree.

## Assign task paths

Use the processing date and a concise imperative kebab-case slug:

```text
tasks/YYYY/MM/DD/<task-slug>/
```

The task identifier is the path below `tasks/`, for example:

```text
2026/07/18/fix-community-forward
```

Never ask the human to choose or remember it. Consult existing directories and
append `-2`, `-3`, and so on to resolve a same-day collision. Dependencies may
name only task identifiers created earlier in the same routing result or
existing tasks.

## Write tracked artifacts

Write tracked planning artifacts only inside the checkout-specific
`inbox_worktree`.

For every task, create `task.md`:

```markdown
# <imperative title>

<self-contained request and relevant constraints>

## Acceptance

- <specific observable result proving the behavior>

## Inputs

- [<descriptive label>](input/<file>)
```

Omit `Inputs` when none are used. For visual work, include the design basis and
the exact visual/layout evidence expected. Copy every pertinent supplied file
into `input/`; never reference the ignored inbox or its backup from a task.

### Supplied videos

A supplied video, usually an animation to reproduce, is analysed once here, by
the planner, because its timings decide the task split. The video itself is
never tracked: it stays in the transaction, which `finalize` keeps in the
ignored local `inbox/backup/`. Performers, possibly on another machine, work
only from the measurements and frames this step commits. Use the
bundled helper; it needs `ffmpeg`/`ffprobe`, and `sheet` also needs Pillow:

```bash
V=<transaction>/<file>.mp4
python3 .agents/skills/process-inbox/scripts/video.py probe "$V"
python3 .agents/skills/process-inbox/scripts/video.py extract "$V" --out <scratch>/all
python3 .agents/skills/process-inbox/scripts/video.py sheet "$V" --step 20 --scale 0.25 --out <scratch>/overview.png
python3 .agents/skills/process-inbox/scripts/video.py extract "$V" --frames 0,119-134 \
  --crop 240x240+330+300 --label corner --out <task>/input/frames
python3 .agents/skills/process-inbox/scripts/video.py sheet "$V" --frames 118-141 \
  --crop 240x240+330+300 --out <task>/input/frames/sheet-transition-corner-118-141.png
```

- **Frame numbers and times.** Frames are numbered by decoded index from 0,
  and the helper names them `frame-NNN-TTTTms[-label].png` from each frame's
  own timestamp. Phone and screen recordings often have a variable frame rate
  (`probe` reports `constant_frame_rate`), so never compute a time as
  index / fps. Cite frames as `fNNN` with their time in the task.
- **Full extraction.** Write it to scratch space outside the inbox, not into
  the transaction or `input/`, because a long recording decodes to gigabytes.
  Use it to find the phases and to measure, then discard it.
- **Measure, then write the design basis.** In each task's `task.md`, record
  the probe facts (size, nominal fps, frame count, whether the rate is
  constant) and the phase boundaries by frame and time. Record every figure a
  performer must reproduce: speeds, durations, sizes relative to a stable
  on-screen feature, easing and colour at sampled frames. Say which aspects are
  the design and which are reference only (the recording's own colours, fonts
  or geometry), and record every owner override the measurement contradicts.
- **Commit complete frames per phase.** The committed frames are the whole
  reference, so a performer must be able to re-measure anything from them.
  For every animated phase a task owns, commit every frame of that phase as
  tight crops of the animated region in labelled `sheet`s (enlarged with
  `--scale` when the detail is small), plus the key poses as single frames
  and a few full frames for context. Keep crops tight; a sheet of one
  transition costs far less than the recording. Link each from `Inputs` with
  its frame and time, and say in the design basis that the reference video is
  not in the repository. Acceptance compares the app's captures with these
  named frames.
- **Video stays local.** Never copy a supplied video into `input/` or link to
  it from a task. Map it in the receipt as kept in the local backup only, with
  its `probe` facts and digest, so the original can be found again. A later
  question the frames cannot answer goes to the owner, not to the video.
- **Revisions.** When a video revises a reference an existing task already
  holds, compare the `probe` output and the frames with the committed ones,
  and record in the receipt whether it replaces the reference, and why.

Keep acceptance criteria to what actually proves the requested behavior.
Write a bug fix's acceptance as the requested behavior, failing on the base and
passing with the fix, plus at most a control. Give the shared machinery the fix
passes through only "no regression against the base". Write no absolute
robustness criterion over code the request does not set out to change:
"missing or deleted targets without crashes or stale pointers", "no effect
on another message". Such a criterion makes every existing defect of that
code this task's acceptance, and its review never ends. When a request
written by an agent (a code-health survey, an investigation or a follow-up)
carries one, rewrite it here and record the change under "Wording changes".
An owner's words stay as written. Never write a test-data integrity criterion: the live `TelegramForcePortable` folder
is a disposable copy, so a task must not ask a performer to hash, back up,
compare, or restore the account, to verify any setting or folder is unchanged,
or to leave the account as it was found. A run may leave templates, theme,
wallpaper, window geometry and interface scale mutated. State needs restoring
only where a later measurement in the same run depends on it, never as an
end-of-run obligation. The test-loop's SETUP owns the folder — it requires the
golden `test_TelegramForcePortable`, reuses a live folder carrying the `testing`
marker, and otherwise prepares a fresh copy — and its `test-run` command already
launches with `-testagent -noupdate`, so no task needs to require either flag.
Every such criterion costs a performer real time and proves nothing about the
product.

Keep test fixtures, one-off tooling and harness work proportionate: their
acceptance is that the tool runs and produces the needed result. Do not turn
words like "repeatable" or "reliable" into extra criteria such as second runs,
byte-identical reruns, read-back verification or invite links unless the
request names them. A one-time setup the owner can do by hand in minutes is not
a task at all; say so in the receipt instead.

Plan a harness or testing-infrastructure task for its consumers. Say in
`task.md` that it is harness work, and name the tasks, tests or agents that
will use it. Write its acceptance as the few results those consumers need,
each shown by the harness's own self-test or one consumer run. Leave the
mechanism, the framework internals it relies on and the edge cases no consumer
reaches to the performer's plan. A harness task that specifies framework
internals or exhaustive edge cases is over-specified: the performer builds,
reviews and tests every line of it.

Never write an acceptance criterion that can only be satisfied by adding
debug machinery to production code — `#ifdef _DEBUG` blocks, debug-only
types, observation structs, counters, or hooks in product translation units.
Observability belongs to the disposable overlay and the permanent
`Telegram/SourceFiles/test/` helpers (see "Debug-Only Code" in the source
checkout's `AGENTS.md`). A request whose proof seems to demand production
instrumentation is misdesigned: route the product behavior, and let the
performer's harness own how it is observed.

Create `state.yaml` in this exact field order:

```yaml
status: todo
type: implement
created: YYYY-MM-DD
project: <project-slug>
depends_on: []
claimed_by: null
claimed_at: null
claim_order: null
lease_until: null
phase: null
carried_from: null
inbox_receipt: receipts/YYYY/MM/DD/<receipt>.md
```

Do not write a `model` field. It records which model finished the task, so only
`finish` writes it, at the canonical `Approve`, `Block`, or `Split-required`
boundary; a task
carrying one before it is claimed is malformed.

`project` is always a live project's slug. Use a YAML list
of task identifiers for dependencies. Dependencies record code lineage as well
as readiness: keep an approved source task in `depends_on` when the new task's
implementation assumes its shipped changes. State that prerequisite in
`task.md`. This dependency is sufficient; never add a separate backport,
cherry-pick, rebase, merge, or branch-sync task to make it reachable. Inbox
processing never reserves work: new tasks always remain
`status: todo` with `claimed_by`, `claimed_at`, and `claim_order` set to `null`.
The checkout tag belongs in the receipt only.

Every new task uses `type: implement`. Do not predict a cheap or expensive
execution profile while routing: the performer selects review specialists and
evidence instruments after inspecting the real code and risks. Requests
written by the code-health skill carry a `## Code health` section; keep it
verbatim in the task, because its class selects the performer's lane, and
never add one to any other request. A Q0, Q1 or Q2 request is already
planned and sized: route it as one task of the `code-health` project with no
dependencies, copy its title, paragraph and sections verbatim, and never
merge or split it. Q3–Q5 requests are planned like any other. Keep acceptance
criteria outcome-focused. Name a required build, probe, app run, interaction,
or screenshot only when that instrument is itself part of the requested result
or no other instrument could decide the claim from the facts already known to
the planner.

An exploratory request, one that asks to make something faster or smoother
with no exact end result, gets an `## Objective` section in place of
acceptance for that objective: the metric and which direction is better, the
measurement protocol with its noise threshold, the guardrails, and optionally
a target. The performer runs it in the improve lane
(`.agents/skills/perform-task/references/improve-lane.md`); missing the target
never blocks it. Hard requirements stay acceptance criteria.

For a new project, create `projects/<slug>/project.md` with a `# ` title and
one paragraph naming the area or kind of work it bundles, and
`projects/<slug>/tasks.md` with task links. Nothing else belongs in a new
`project.md`: each task carries its own context. For an existing project,
append every newly assigned task link, including inherited follow-ups, with
only concise optional grouping. Put routing and decision prose in task
specifications or the receipt, following the shared policy.

Create one tracked Markdown receipt under `receipts/YYYY/MM/DD/`. Include:

- local processing time, checkout tag, and inbox digest;
- every inbox request mapped to friendly task titles and identifiers;
- every supplied file mapped to its copied task input, or explicitly unused;
- created projects and updated projects;
- deduplication decisions.

Before writing, search receipts for the same digest. If it was already fully
processed and every referenced task either has live state, has a durable alias
chain reaching live state, or has a durable split record whose successors all
resolve to live state, create nothing and reuse that receipt for finalization.

## Validate and publish

Before committing, verify:

- every request and supplied file is accounted for;
- every new task has `task.md`, valid `state.yaml`, a falsifiable
  acceptance result, and a live project, created or restored in this
  transaction when it is new or archived;
- every task link, dependency, and copied input exists;
- no supplied video and no full frame extraction is tracked;
- no task or project reference points into `projects/archive/`;
- no raw inbox path, `.local/`, browser profile, portable account, credential,
  complete run directory, or complete build log is tracked;
- no Telegram or AI commit hash is copied into a task, project, or receipt;
- only expected `tasks/`, `projects/`, and `receipts/` paths changed;
- tracked text uses the checkout's native convention (LF on Unix/WSL, CRLF on
  native Windows) without a BOM or mixed line endings.

Publish through the helper, passing every generated or restored task, project,
and receipt path explicitly:

```bash
python3 .agents/skills/process-inbox/scripts/workspace.py inbox-publish \
  --transaction <transaction-path> \
  --receipt <receipts/YYYY/MM/DD/name.md> \
  --path <tasks/YYYY/MM/DD/task-slug> \
  --path <projects/project-slug> \
  --path <receipts/YYYY/MM/DD/name.md>
```

Do not run broad staging commands yourself. The helper rejects changes outside
the explicit paths, stages those paths, commits them on the inbox branch with
`Process inbox for <checkout-tag>`, fetches and rebases onto current master,
pushes `HEAD:master` when an origin exists, and fast-forwards local master.
It can resume publication when the inbox commit already exists. Ordinary
non-fast-forward races are retried. If a semantic rebase conflict, unsafe
inbox worktree, or remote outage occurs, do not clear the inbox; leave the
active transaction and inbox commit recoverable and report the exact state.
Never cherry-pick or force-push, and never involve the dirty task slot.
When a project was restored, pass both `projects/<slug>` and its removed
`projects/archive/<slug>` path.

After master contains the generated commit and any configured push succeeded,
finalize using the receipt path relative to `ai_main`:

```bash
python3 .agents/skills/process-inbox/scripts/workspace.py finalize \
  --transaction <transaction-path> \
  --receipt <receipts/YYYY/MM/DD/name.md>
```

The helper accepts only a receipt below `receipts/`, verifies that exact receipt
and digest are present in local master `HEAD`, checks the live inbox digest,
preserves the raw snapshot under ignored `inbox/backup/`, and empties
`inbox.md` only when the input remained unchanged. If the human edited the
inbox during planning, it preserves those edits and reports `cleared: false`.

If planning fails before any tracked changes or commits exist, preserve the
live inbox and close the snapshot with:

```bash
python3 .agents/skills/process-inbox/scripts/workspace.py abort \
  --transaction <transaction-path>
```

Do not abort after a generated inbox commit exists; retain the transaction so
publication can be resumed.

## Report

Return a compact summary with friendly task and project titles, the AI master
publication status, the local backup path, whether the inbox was cleared, and
any unused input. Do not report a commit hash or start implementation
automatically.
