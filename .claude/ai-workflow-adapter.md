# Claude Code AI Workflow Adapter

Apply this adapter only when a command explicitly loads it. The shared
`.agents/skills/` workflow remains authoritative for task selection, artifacts,
source changes, builds, testing, commits, resumability, and AI publication.
This file adapts harness mechanics and removes unnecessary text normalization.

## Delegation

- Use Claude Code's `Agent` tool wherever the shared workflow says to spawn a
  subagent, worker, performer, planner, or leaf.
- Treat `fork_turns: "none"` as a fresh Agent invocation with a self-contained
  prompt containing exact repository, task, artifact, and input paths. Do not
  rely on the parent conversation being inherited.
- Tell every disposable phase leaf Agent not to delegate and never to commit.
  Publication-owning orchestrators — `process-inbox`, `perform-task`, split
  routing, discovered routing, and pending-task consolidation — follow the
  shared workflow's exact helper, commit, and publication contract instead.
  Preserve its single-writer and one-stateful-performer constraints.
- Classify each assignment with
  [phase effort](../.agents/shared/phase-effort.md). Where that policy selects
  `medium` or justified `high`, explicitly pass `model: "opus"` on the Agent
  call. The `high` choice requires the parent's concrete reason from the
  inspected scope that the phase contains nothing complex. For `xhigh`, omit
  `model` to inherit the parent model; this remains the default for non-routine
  work.
  Classify the whole assignment: a performer or planner does not become
  `medium` because part of its work is routine. Do not pass a reasoning field
  — the Agent tool has none, so actual effort remains inherited. The `opus`
  pin changes the model, not the reasoning effort.
- Run every phase leaf as a synchronous foreground Agent call. The call
  returning is the completion signal: validate the required files and
  repository state right there, treating the short reply as notification
  only. Do not use background Agent calls plus shell `sleep`/`until` polling
  loops for phase leaves. Codex native wait and runtime-status controls do
  not apply in Claude Code. Leaves owe final artifacts and a compact result,
  with no heartbeat files or periodic progress reports.
- Some Claude Code builds run every `Agent` call in the background: the call
  returns at once with an agent id, and the leaf's result arrives later as a
  task notification. There the notification is the completion signal and its
  text is the leaf's report. Validate the artifacts when the notification
  arrives, as for a synchronous return.

  The harness may also move a long foreground command, such as a build or
  a `codex_leaf.py wait`, to the background and notify when it exits. On these
  builds where the child's completion notification resumes the performer,
  use that notification to wait for your own background `Agent` leaf,
  background build, or `codex_leaf.py wait` moved by the harness. Do the
  foreground work the task already requires. When none remains and such a
  child is live, end the turn with one line naming what you are waiting for,
  then continue from its notification. Never use a sleep of any length or
  another delay command in any tool to wait, and never read a running leaf's
  artifacts or transcript.

  Ending the turn with your own live child waits for its notification, which
  resumes the same performer with its context intact. With no live child of
  your own, end the turn only at a real task boundary. For a scheduled
  performer, the harness reports that turn end to the scheduler as the
  performer's result.
  Only direct live children defer that report. A leaf that has ended its
  turn no longer defers it, even while its own command still runs.
  If the leaf's final report reaches the scheduler, the scheduler relays it
  to the same performer with `SendMessage`. The exception is a performer
  whose recoverable or global hard stop the scheduler has already accepted
  under the `continue` skill's "Spawn one performer". Never relay to that
  performer: not while in-flight routing or consolidation still lands, and
  not when the report arrives after the invocation has ended. If that stop
  named the leaf as a possible writer, record the report as the stalled-leaf
  rule below says.

  Where the harness also moves long foreground commands, run those
  commands in the performer. Append this instruction after the compact
  reply block in each `perform-task` prompt for an `Agent` leaf:

  ```text
  Keep your commands in the foreground. Before a command that may reach
  the shell tool's default timeout, such as a Debug build or a workspace.py
  test-run, stop and reply STATUS: BLOCKED. In BLOCKER give the exact
  runnable command with output redirected to a log, and its working
  directory. The performer runs it and resumes you with its exit code.
  ```

  Handle a command request before applying phase completion checks.
  Run the command in the given directory, keeping its exit code. If
  moved, wait for its completion as above. Resume the same leaf with
  `SendMessage`, give it the exit code, and wait for its next reply.
- A leaf's return value IS its report. Never tell a leaf to send its findings
  back through `SendMessage`, and never wait on one to do so. A leaf has no
  address for its parent: an agent *type* such as `general-purpose` is not a
  reachable name, so the call fails, and a leaf that treats that failure as
  fatal loses work the foreground return would have delivered for free.
- Never arm a watcher, `Monitor`, background wait, or artifact poll around a
  leaf, and never end the turn holding one. Apart from the live-child
  notification wait above, a performer's turn ends only at a real task
  boundary — approved, genuinely blocked, split-required, or a hard stop.
  Outside that wait, ending it with a progress report instead is a
  stall: the scheduler receives that report, the performer receives nothing,
  and the phase is stranded until a human or the scheduler resumes it. If a
  Claude `Agent` leaf stops without its artifact on a background build, use
  "Concurrent routing lane". Its writer check governs each such relaunch.
  Otherwise, follow the stalled-leaf rule below and wait for any relaunch
  in the foreground in-turn.
- Run independent leaves that truly share one step — the surviving specialist
  reviews in an iteration, or assessed-disjoint implementation units — as
  parallel Agent calls in a single message so they run concurrently and all
  return together. Reviews and assessments use Codex leaves instead unless
  the invocation opted out; see the review and assessment provider below. The mandatory general reviewer is not one of them: it runs
  alone before them to emit the retirement list, and alone again after their
  reports exist to own the verdict.
- A long Debug build may run as background Bash; the harness re-invokes the
  session when a background command exits, so do not poll its log with sleep
  loops either.
- Claude Code may stop a background command while the machine is critically
  low on memory and say to start it again only when asked. For a configure,
  build or test run, "Low memory is not a result" in `AGENTS.md` is that
  request: wait 2-5 minutes in a background command, since foreground
  `sleep` is blocked, then rerun it. It is never a hard stop or a `Block`.
- When a synchronous leaf call returns without its required artifact, apply
  the stalled-leaf rule below. If allowed, retry that disposable phase
  once in a fresh Agent with more specific instructions. When Claude
  exposes a resumable agent id and more work is needed from that same
  stateful worker, resume that id. Never create a duplicate performer or
  launch a nested `claude` process from Bash.
- A Claude account usage-limit failure (HTTP 429) is an exception to
  the resume rule above. `SendMessage` resumes a worker on its spawn
  model. Confirm from the failure result that the worker stopped. Check
  that no child or command it started, such as a build or Telegram test
  run, can still write task or checkout state. If the writers cannot be
  shown stopped, report a global hard stop. Once they have stopped, use
  the usual resume path if the reported reset has passed and the id is
  resumable. Otherwise the scheduler starts one replacement performer
  or the performer starts one replacement leaf. That one replacement
  performer, after the writer check, is the Claude Code exception to
  the shared pipeline's "Never fresh retry the performer within the
  same attempt"; every other stop keeps that rule. Omit `model` at every
  effort so the replacement inherits the parent's current model. It
  continues from the saved artifacts. Never resume the failed id after
  replacement. If the replacement hits a usage limit, report a global
  hard stop. At either hard stop, leave the task `in-progress` and
  retain its artifacts for the next invocation.

  Before reporting either stop, check the failed worker's writers as
  above. At the second stop, that worker is the replacement. If any
  writer may still run, write the `writers not shown stopped:` record
  that the stalled-leaf rule below describes, naming each one, and put
  its path and those writers in the stop report. That rule also covers
  a final report that arrives late. A performer writes the record to
  the failed leaf's phase result log. A scheduler whose performer failed
  writes it to `work/logs/phase-performer.result.md` in that task.
- Before relaunching a phase whose leaf stalled, follow the usage-limit rule
  above for a Claude account usage-limit failure. For other stalls, check
  whether the original leaf and any child or command that can still write
  task or checkout state have stopped. If so, use the usual bounded retry.

  When the writers cannot be shown stopped, relaunch at most once if all
  writes go to the phase's own `work/` artifacts, its phase rules allow
  the retry, and each retry output can stay at a distinct path through
  validation and use. Reconcile the attempts using only completed output.
  The shared retry rule for incomplete `context.md` or `plan.md` still
  requires stopped writers. In every other case, including a phase that
  writes source or other checkout state, report a recoverable hard stop
  and leave the task `in-progress` with its artifacts for the next
  invocation.

  Before reporting that stop, write the phase's
  `work/logs/phase-<phase-name>.result.md` with `STATUS: BLOCKED` and a
  `BLOCKER:` that begins `writers not shown stopped:`. Name there each
  writer that may still run. Name a leaf by its Claude session, its agent
  id and which prompt or `SendMessage` it was last sent, where shown. Name a
  command by its handle or command line, working directory and PID where
  known. Put that log path and those writers in the stop report too.

  A later invocation checks that log before it resumes the task, as the
  `continue` skill's "1. Resume active batch work" says. In Claude Code, a
  Claude leaf has ended once its final report to that last prompt or
  `SendMessage` has arrived, or once the Claude Code session that ran it is
  shown to have exited. A report or command request that answered an
  earlier prompt does not count. When that final report arrives as a task
  notification, it also shows that the leaf's own background commands
  ended, except any command it names as still running. Check every other
  named command by its completion notification or a read-only process
  check. For a Codex leaf, use the recovery check in
  [Codex CLI leaves](../.agents/shared/codex-cli-leaves.md). A turn end,
  elapsed time or a new session alone does not show that a writer ended.
  The session that receives that final report after the stop updates that
  log and resumes nothing. First it adds to `BLOCKER:` each command the
  report names as still running, even one the log did not name. Then it
  adds to `NOTES:` only the writers the report shows ended.

  Two attempts writing the same artifact can leave the verdict up to write
  order. Re-read a completed artifact carrying two conflicting passes
  before acting. Judge the verdict on its merits, regardless of block order.
- Verify any cross-task code claim on the current branch before asserting it in
  a worker's prompt. A task reading `approved` means its AI record is approved
  on canonical master; it does not mean its commit is on this source checkout's
  branch, because another checkout may have performed it on its own. Telling a
  performer that a defect is already fixed, or a symbol already present, when it
  is not, invites a design built on a fact that is false here — `source-lineage`
  covers declared `depends_on`, not the informal context a prompt carries.
  Prefer naming the claim and asking the worker to check it.
- If the first real leaf Agent is rejected before work begins because nested
  delegation is unavailable, use the shared same-session fallback. Do not
  treat mere presence of the Agent tool as a successful delegation probe.
- Whenever an Agent is asked to run `process-inbox`, `perform-task`, split-task
  routing, discovered-task routing, or pending-task consolidation — the
  orchestrating roles — explicitly tell it to read this adapter completely before the
  applicable shared skill or reference. Do NOT tell leaf phase agents to read
  this adapter: their phase prompts are self-contained and already carry the
  leaf rules (no delegation, no commits, final-reply contract); an
  adapter read there is wasted context.

## Review and assessment provider

In Claude Code, `perform-task` runs its independent reviews and assessments
as Codex CLI leaves by default, under
[Codex CLI leaves](../.agents/shared/codex-cli-leaves.md). The performer reads
that contract completely before its first Codex leaf. These phases use Codex:

- Phase 3 plan assessment;
- the Phase 6 initial general review, all five standard lenses, any named
  domain specialist, every focused general re-review and every rerun
  specialist; the general reviewer's synthesis pass resumes its own pass-1
  Codex leaf;
- the requirement check, the review convergence assessment and the
  evidence-campaign-cap assessment.

Everything else stays on Claude `Agent` leaves: context and plan, visual
design, implementation units, builds, review fixes, evidence authoring,
test runs and failure diagnosis. On builds covered by the long-command
rule under Delegation, the performer runs those leaves' long commands.
The phase prompts, artifacts, completion checks, carry-forward rules and
verdict handling are the same for both providers.

The provider is one of:

- `codex`, the default: Codex leaves in the `work` Codex home,
  `~/.codex-accounts/work`;
- `codex-default`: Codex leaves in the user's default Codex home, `~/.codex`,
  for a user who asks for it — for example "use codex-default for review".
  Pass `--home default` to `codex_leaf.py check` and every `start`;
- `native`: Claude `Agent` leaves exactly as before, for a user who asks
  `perform-task` or `continue` not to use Codex — for example "use your model
  for review", "no codex" or "Claude-only reviews".

A `continue` scheduler passes `Review provider: codex`, `Review provider:
codex-default` or `Review provider: native` in every performer prompt, and the
performer follows that line. When `codex_leaf.py check` fails, the performer
uses `native` for the invocation and records why; it never switches between
the two Codex homes on its own. Other Claude Code commands that run Codex
leaves, such as `cross-review` and `code-health`, use the `work` home unless
their arguments ask for `codex-default`.

A Codex leaf is not an `Agent` call. Start the leaves of one step back to back
with `codex_leaf.py start`, then block on them with foreground
`codex_leaf.py wait` calls until it exits 0. That blocking wait is the
sanctioned completion signal for these leaves, not an artifact poll. If the
harness moves a `wait` call to the background on a build covered by the
live-child notification wait under Delegation, follow that wait. Record the
provider and effort of each Codex phase in its result `NOTES:`.

## Model self-reporting

`workspace.py finish` requires `--model` and records it in the task's
`state.yaml`. In Claude Code, report the Claude model actually running the
performer, lowercase, without a context-window or date suffix:
`claude-opus-5`, `claude-sonnet-5`, `claude-fable-5`, `claude-haiku-4-5`. A
model id such as `claude-opus-5[1m]` becomes `claude-opus-5`. Take the value
from the model you are running as, never from the task, the queue, or another
checkout's records.

## Text handling

Do not run a dedicated line-ending or BOM check, normalization, repair, phase,
artifact, rebuild, or summary in Claude Code. In particular:

- ignore the tracked-text line-ending validation item in `process-inbox`;
- skip perform-task Phase 7 entirely on every host;
- ignore the pipeline's Normalize step and every Phase 7 prompt, result, retry,
  completion check, and reporting requirement;
- do not rewrite a file solely to change LF, CRLF, mixed endings, or BOM state.

Let normal Claude editing preserve the checkout's existing text convention.
This exception removes only explicit line-ending work; it does not relax any
content validation, owned-path rule, build, review, test, or publication gate.

## Source lineage and branch routing

The shared skills' source-lineage policy applies unchanged. Keep its timing
boundaries in the Claude orchestrator rather than delegating the decision to a
leaf:

- The parent `continue` command runs the startup `source-lineage` scan before
  freezing the batch. A project task whose missing commits all exist stays in
  the batch: before its Start the parent itself brings them to the project
  branch, as the shared skill's "Bring in missing prerequisites" describes,
  and launches the performer in the same run. A task with unavailable source
  work stays out of the batch and its lineage JSON goes into the run's report.
  Never route a cherry-pick, rebase, merge, backport, forward-port, or
  branch-sync task at this boundary.
- The parent scheduler owns every branch switch, and the owner never checks a
  branch out by hand. Before each Start, Retry, or resume it runs the shared
  `workspace.py project-switch --project <slug> --task <id>` for the task's
  project, which publishes the branch being left, enters the project branch
  at `private/<slug>` or `private/alpha`, replays and pushes local commits
  that never landed, and rebases a branch that skipped a release or lacks the
  task's prerequisites onto `origin/dev` or `private/alpha`. Never use a bare
  `git switch` onto or off a project branch
  (one named by a live project's slug). When `project-switch` refuses
  uncommitted changes before the run has started a task, ask the owner with
  `AskUserQuestion` as the shared skill describes; later in the run, save them
  with `wip-save` and continue. For a legacy task without a project, the
  parent may still make the shared safe pre-Phase-1 switch to an existing
  compatible non-project local branch, using Bash only for the required
  cleanliness, recovery-ref, and `git worktree list --porcelain` checks and for
  `git switch`. A task's performer syncs and pushes its project branch with
  `project-sync` and `project-push` itself; never ask a performer or phase
  leaf to integrate history beyond that. Stacking missing prerequisites is the
  parent's step too.
- When a synchronous performer returns the shared pre-Phase-1 lineage stop for
  a legacy task, switch safely in the parent and resume that Agent id when
  Claude exposes one.
  If it exposes no resumable id, start one replacement performer only after the
  returned worker and repository checks prove there are no phase artifacts,
  source refs, overlay, or writes. This is a clean setup retry, not a second
  concurrent performer. For a project task, bring the missing prerequisites in
  and resume it the same way.
- A lineage mismatch first established after Phase 1 stays inside the
  performer: it restores owned/disposable state and publishes the shared
  task-local `Block`. Once the foreground call returns, `continue` brings in
  commits that exist and retries the task once, or records the attempt and
  proceeds with non-dependent batch work; it does not ask the human merely
  because that one task blocked.

`process-inbox` and discovered-routing Agents must use the shared receipt-only
disposition for requests whose sole work is moving an existing commit between
branches. Their initial prompts already require this adapter and the applicable
shared skill, so do not restate or weaken that routing rule in a leaf prompt.

## UI-driver capability

The shared Computer Use reference describes Codex's driver. In Claude Code,
treat that particular driver as unavailable unless an equivalent UI-driver
tool is actually exposed in the current session. Preserve the same policy:
`auto` uses the already planned overlay fallback, while `required` reports the
exact unverified interaction. Driver availability never permits skipping the
selected runtime, overlay, account-safety, evidence, or other safety checks.

## Concurrent routing lane

The shared skill's discovered-follow-up routing and pending-task consolidation
publish through the checkout's `routing/<tag>` worktree
(`workspace.py route-ensure`, `route-publish`, `consolidate-publish
--routing`), never the slot, so they run beside the active performer. In
Claude Code run these two workers as BACKGROUND Agent calls: a background
child's completion notification is delivered to the scheduler session, which
validates the landed publication and updates its batch records before acting
on it. The two workers share that one worktree, so keep only one of them in
flight at a time. On builds with synchronous `Agent` calls, keep performers
and all other leaves in the foreground. Never end the invocation while a
routing or consolidation is unlanded. After a crash, the next invocation
recovers the routing worktree as the shared skill's "Resolve the workspace"
says.

For a Claude usage-limit failure, follow the Delegation rule. For other
stops, resume the Claude phase leaf through a synchronous foreground
`Agent` call, or with `SendMessage` to its id where `Agent` calls run in
the background. Validate its artifacts after the call returns or after
its completion notification under Delegation. If resumption is
unavailable, follow the Delegation rule for relaunching a stalled phase.
Do not replace foreground waiting with artifact polling. Do not end
the performer turn with a progress-only reply while a child or command is
pending, except for the live-child notification wait under Delegation.
