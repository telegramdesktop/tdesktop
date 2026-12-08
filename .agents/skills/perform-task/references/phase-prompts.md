# Telegram Task Phase Prompts

## Contents

- [Orchestration rules](#orchestration-rules)
- [Completion checks](#artifact-based-completion-checks)
- [Context and plan](#phase-1-context-and-plan)
- [Assessment](#phase-3-plan-assessment)
- [Implementation and build](#phase-4-implementation)
- [Review](#phase-6-code-review-loop)
- [Test-flaw recovery](#test-flaw-recovery-and-directness)
- [Windows normalization](#phase-7-native-windows-text-normalization)
- [Prompt delivery](#prompt-delivery-and-logs)

Use these templates as subagent messages on any host. Use them as same-session
checklists only for intentional current-session build work, Phase 7, the
small-task fast path, or when delegation is unavailable from the start at the
current agent depth. Replace
every applicable placeholder: `<TASK>`, `<TASK_ID>`, `<WORK_DIR>`,
`<PROJECT_FILE>`, `<BUILD>`, `<N>`,
`<OWNED_WRITE_SET>`, `<R>`, `<R-1>`, and `<phase-name>`.

## Orchestration Rules

- When delegation is available, use a fresh subagent for Phase 1 (context and plan), Phase 3, each Phase 4 implementation unit, the initial Phase 6 general review, each of the five standard lens reviews, each Phase 6 fix, each focused re-review, each requirement check, and any convergence assessment. Do not switch those phases to same-session midstream because of a timeout or missing artifact.
- Start the initial mandatory general reviewer and all five lens reviewers together when capacity permits. Under a slot limit, queue the complete set and start the next lens as a slot opens; do not let general review select or prune it. Each lens independently reads the task and complete diff, then either proves `NOT_APPLICABLE` compactly or performs the relevant full review. No reviewer sees another's findings. When the host supports continuing the saved general-review agent, send synthesis back to that agent; otherwise use one fresh synthesis agent with the saved general report and all five lens reports instead of making it rediscover the whole review.
- After a fix, use the focused re-review prompt: one mandatory general reviewer over the fix and affected invariants, plus only lenses whose blocker or prior `NOT_APPLICABLE`/`CLEAN` proof the fix invalidated. Carry every other approval forward.
- Treat delegation as selected only after the first real phase spawn succeeds; tool presence is insufficient. An immediate depth/capacity/policy rejection before phase work selects same-session checklists and is not a delegated retry.
- Phase 7 runs in the current session on native, non-WSL Windows because it depends on the final local diff and touched-file set. Skip it on WSL and keep files LF/no-BOM there.
- Write each phase prompt to `<WORK_DIR>/logs/phase-<phase-name>.prompt.md` before execution.
- If you delegate a phase, send the prompt file contents as the initial subagent message.
- When writing the phase prompt file, append the standard compact reply block
  below. Do not require heartbeat files or periodic progress reports.
- After each phase completes, write `<WORK_DIR>/logs/phase-<phase-name>.result.md` with exact
  `STATUS:`, `ARTIFACTS:`, `TOUCHED:`, `BLOCKER:`, and `NOTES:` fields.
- Use `fork_turns: "none"` by default. If the phase depends on thread-only context or UI attachments, pass it explicitly or use the smallest positive turn fork needed.
- Before dispatch, select and apply [phase effort](../../../shared/phase-effort.md).
  Record the choice and scope reason in the prompt, and the applied setting
  or inheritance fallback in the result's `NOTES:`. Use only fields the
  current spawn schema exposes; apply the host mapping for those fields.
- Give each phase a unique lowercase/digit/underscore task name and tell the phase it is a leaf that must not delegate.
- For Phase 1, Phase 3, Phase 4, and Phase 6, if delegated retries still fail,
  report a recoverable hard stop to the caller instead of rerunning locally.
- On a Codex host, delegate only through native subagents; never shell out to `codex exec` or start background shell child processes there.
- On Claude Code, reviews and assessments run as Codex CLI leaves unless the invocation opted out, per the Claude adapter's review and assessment provider and [Codex CLI leaves](../../../shared/codex-cli-leaves.md). Their transcripts stay in `TASK_DIR/.local/codex/`, never in tracked artifacts.

### Claude Code: synchronous delegation

- Run each leaf as one synchronous foreground Agent call. The call returning
  is the completion signal; there is no polling, no heartbeat-mtime ladder,
  and no stall windows. On return, validate the artifact-based completion
  checks below before treating the phase as done.
- Spawn the independent leaves of one step — the five initial Phase 6 lenses,
  or assessed-disjoint Phase 4 units —
  as parallel Agent calls in a single message so they run concurrently.
- If a returned leaf fails its completion check, retry that disposable phase
  once in a fresh Agent with more specific instructions, then once more
  with the failure output; never stop to ask the user.
- With the `codex` or `codex-default` review provider, Phase 3, every Phase 6
  review, the requirement checks and the convergence and campaign-cap
  assessments run as Codex CLI leaves instead: start the leaves of one step
  together, block on
  `codex_leaf.py wait`, then validate the same completion checks. The general
  reviewer's pass-2 synthesis resumes its pass-1 leaf with `--resume`.

### Grok Build: blocking spawn, depth one

- Follow `.grok/ai-workflow-adapter.md`. Its substitutions win over the
  Codex completion contract and over any prompt that assumes nested delegation.
- When this session is a top-level `/perform-task`, run each leaf as one
  blocking `spawn_subagent` (`background: false`). The call returning is
  the completion signal; validate the artifact checks below on return.
- Spawn the independent leaves of one step — the five initial Phase 6 lenses,
  or assessed-disjoint Phase 4
  units — as parallel `spawn_subagent` calls in a single message.
- When this session is a `/continue` child, do not call `spawn_subagent`.
  Run every phase as a same-session checklist. That is the supported
  depth-1 fallback, not a retry.
- If a returned leaf fails its completion check, retry that disposable
  phase once in a fresh `spawn_subagent` with more specific instructions,
  then once more with the failure output; never stop to ask the user.

### Codex: wait for child completion

Follow [child completion and recovery](../../../shared/codex-delegation.md)
for native waits, missing-result detection, and bounded recovery. The
performer owns that contract; do not make leaf agents read orchestration
references. Preserve the initial general reviewer's canonical target and use
`followup_task` for pass-2 synthesis after the specialist reports are accepted.

## Standard Compact Reply Block

Append this verbatim to every delegated phase prompt:

```text
You are a leaf phase worker. Do not spawn or delegate to other agents, and
never commit. Complete the assigned work and await its commands before your
final reply. If a hard stop prevents that, identify any still-active owned
commands in the blocker. Do not end with a progress-only reply or promise to
return later. No heartbeat or periodic progress report is required.

Before your final reply, write the required artifact(s) to disk. If you cannot
finish, return BLOCKED with the concrete failure and any partial artifacts; do
not imply that unfinished work succeeded. This leaf status is a report to the
performer, not authority to publish a task Block.

Reply in 8 lines or fewer using exactly these keys:
STATUS: <DONE|BLOCKED|APPROVED|NEEDS_CHANGES>
ARTIFACTS: <paths>
TOUCHED: <repo paths or none>
BLOCKER: <none or one short line>

Do not restate the full context, plan, diff, or long reasoning in the chat reply.
```

## Artifact-Based Completion Checks

- Phase 1 is complete only when `context.md` exists and is non-empty, `plan.md`
  exists, records `Code: harness` or `Code: product`, and contains a
  `## Status` section, and no unintended source edits were made. For a
  `Visual: layout` task,
  `visual.md` must also satisfy the visual design completion check below.
- Phase 3 is complete only when `plan.md` contains both `Phases:` in the Status section and `Assessed: yes`, records a rejection outcome (`Fast-Path: rejected` or `Approach: rejected`) that sends the performer back to a fresh Phase 1 leaf, or records `Scope: split-required` and has a complete `split-proposal.md` that stops source work for queue rescoping.
- Phase 4 is complete only when the target phase checkbox changed to checked and the touched-file list matches the owned write set, or the blocker explains any mismatch.
- Phase 5 is complete only when the build outcome is known and the build checkbox is updated on success.
- An initial Phase 6 lens is complete only when all five `review1-<lens>.md` reports (on a harness task, the lenses the general reviewer named) exist with `## Verdict: NOT_APPLICABLE | CLEAN | FINDINGS` and a non-empty `## Checked` section. `NOT_APPLICABLE` must tie its proof to the complete diff; `CLEAN`/`FINDINGS` must name the relevant full files and adjacent surfaces reviewed.
- Initial Phase 6 general review is complete only when `review1-general.md` and `review1.md` exist with a `## Verdict:` line, a non-empty `## Coverage` section, all five lens reports (on a harness task, the named ones) are accepted or an unsupported bailout has been rerun, and every evidence check is reconciled against the actual diff.
- A focused Phase 6 review is complete only when `review<R>-focused.md` and `review<R>.md` name the fix paths and invariants, account for every carried-forward and invalidated approval, account for every rerun specialist, and reconcile only invalidated evidence checks. A convergence assessment is complete only with its loop map, one exact disposition from the pipeline and that disposition's next action: open blockers, rulings and the next checkpoint for `CONTINUE`, the boundary and replacement approach for `REPLAN_CURRENT`, or a split proposal.
- Phase 6b is complete only when the requested fixes were applied and the post-fix build outcome is known.
- Phase 3 is additionally incomplete until `test-design.md` exists, covers
  every acceptance surface, assigns each check a direct instrument, oracle,
  control or negative, and durable evidence, and records why a Telegram build,
  launch, UI driver, or screenshot is selected or omitted. It must not contain
  implementation or filled Actual/Result fields.
- A perform-task visual design phase is complete only when `visual.md` cites its available
  design sources (images when supplied; otherwise request facts and repository/baseline anchors),
  records assumptions, and contains desktop anchors, an ordered derivation, tolerances, and
  falsifiable geometry checks. Missing mockups alone never make the phase incomplete.

## Phase 1: Context and Plan

One leaf gathers context and writes the implementation plan in the same
session: the agent that just read every relevant file is the best-informed
planner, and Phase 3 still verifies both artifacts independently. For a
`Visual: layout` task, insert the pipeline's visual design instructions
between the context and plan steps so the leaf writes `visual.md` before
`plan.md` and the plan consumes the derived contract.

Use this entry point for both new and follow-up work. Follow the shared
[project-context policy](../../../shared/project-context.md); when delivering
the prompt, include its resolved source path so the leaf can read it.

Small-task fast path: the performer may run this phase as a same-session
checklist instead of a leaf, but only when the task spec itself names every
file to touch and the change is mechanical — roughly two source files or
fewer, no new APIs, strings, or style tokens, no layout derivation. When in
doubt, delegate. Phase 3 always runs as a fresh leaf and must reject the fast
path (`Fast-Path: rejected` under Status, no `Assessed: yes`) when the task
turns out larger than those criteria; the performer then reruns Phase 1 as a
proper leaf.

```text
You are a context-gathering and planning agent for a large C++ codebase (Telegram Desktop).

TASK: <TASK>

YOUR JOB: Read AGENTS.md, inspect the relevant code, write task-specific implementation context, and then write a detailed implementation plan.

Steps:
1. Read AGENTS.md for project conventions and build instructions.
2. Read `.agents/shared/project-context.md` in the source checkout. When
   `<PROJECT_FILE>` is not `none`, read its title and first paragraph to know
   the area; expand only concretely relevant dependencies and references under
   that policy. Current task requirements and source govern the plan.
   Read `.agents/shared/keep-it-simple.md` too. It is the owner's rule for
   the plan: DON'T OVERENGINEER. Plan the simplest design that fully does the
   task, as good and fast as possible on the normal path. Add no structure,
   generality, options, checks or guarantees the task does not need. Rare
   cases heal by the next use, retry or restart, unless a never-happen outcome
   it lists is at stake.
3. Search the codebase for files, classes, functions, and patterns related to the task.
4. Read the relevant source and adjacent behavior needed to resolve the task's
   requirements and risks. Use targeted lookups for remaining ambiguities.
5. For each relevant file, note:
   - file path
   - relevant line ranges
   - what the code does and how it relates to the task
   - key data structures, function signatures, and patterns used
6. Look for similar existing features that could serve as a reference implementation.
7. Check api.tl if the task involves Telegram API.
8. Check .style files if the task involves UI.
9. Check lang.strings if the task involves user-visible text.

Never modify `<PROJECT_FILE>`.

Always write `<WORK_DIR>/context.md`.

This is the primary task-specific implementation context. Give downstream
phases enough background to work from it and the exact relevant references;
link to detailed material instead of copying project history. Include the
following only where relevant:
- Task Description: The full task restated clearly
- Relevant Files: Exact file paths with relevant sections or line ranges and descriptions
- Key Code Patterns: How similar things are done in the codebase, with snippets when useful
- Data Structures: Relevant types, structs, classes
- API Methods: Any TL schema methods involved, copied from api.tl when useful
- UI Styles: Any relevant style definitions
- Localization: Any relevant string keys
- Build Info: Build command and any special notes
- Reference Implementations: Similar features that can serve as templates

Resolve load-bearing questions and state remaining assumptions. Another agent
with no prior context must understand this task's scope and where to look next.

After context.md is written, create a detailed plan in: <WORK_DIR>/plan.md

The plan.md should contain:

## Task
<one-line summary>
Code: <harness | product>
<harness only when every planned change qualifies for the `[ai]` subject
prefix under "Commits" in AGENTS.md: the test harness in
`Telegram/SourceFiles/test/` with its build registration, `.agents/`,
`.claude/`, `.grok/` or other AI testing infrastructure that no user runs. For
harness, name the tasks, tests or agents that will use it, and size the plan
to what they need from it: no support for hypothetical callers, misuse or edge
cases none of them reaches.>

## Approach
<high-level description of the implementation approach. Name the closest
existing analogue in this repository for this kind of change and how the plan
follows its shape. One line per new file, class, switch, or abstraction the
plan introduces: the role boundary or constraint that requires it — and for a
new entry point, switch, or hook, which existing ones were checked and why
none fits. State where the change is contained: the fewest insertion points
into existing shared modules, with platform-specific work behind the
`Platform::` seam rather than inline conditional blocks.
Then state the guarantee level (keep-it-simple.md): the never-happen
outcomes this change can reach and how each is prevented, and in one line
each, how the edge cases it meets heal themselves. Promise nothing more than
the closest shipped analogue gives unless a never-happen outcome requires
it.>

## Files to Modify
<list of files that will be created or modified>

## Files to Create
<list of new files, if any>

## Implementation Steps

Each step must be specific enough that an agent can execute it without ambiguity:
- exact file paths
- exact function names
- what code to add, modify, or remove
- where exactly in the file (after which function, in which class, and so on)

Number every step. Group steps into phases if there are more than about eight steps.

### Phase 1: <name>
1. <specific step>
2. <specific step>

### Phase 2: <name> (if needed)
1. <specific step>

## Build Verification
- build command to run
- expected outcome

## Expected Surfaces
- each surface this task is likely to touch, and the escalation it implies
- any task-specific domain risk that fits none of the standard lenses

## Evidence Plan
- one preliminary check per acceptance criterion: changed surface, instrument,
  oracle, control or negative, and durable evidence
- which checks require a Telegram build, app launch, portable account,
  Computer Use, or screenshot, and why
- escalation triggers that would add a specialist or stronger instrument

## Status
- [ ] Phase 1: <name>
- [ ] Phase 2: <name> (if applicable)
- [ ] Pre-review validation
- [ ] Code review

Do not implement code in this phase.
```

## Phase 3: Plan Assessment

Assessment has two approach rejection outcomes besides refinement, and both
withhold `Assessed: yes` and send the performer back to a fresh Phase 1 leaf:
`Fast-Path: rejected` when the performer's same-session Phase 1 undersized the
task, and `Approach: rejected` when the plan is over-engineered or over-coupled
beyond step-level repair. On an approach rejection the performer appends the
assessor's named simpler direction to the Phase 1 rerun prompt. A third outcome,
`Scope: split-required`, means the request itself contains several independently
useful and testable product boundaries; it writes `split-proposal.md` and stops
before source edits instead of trying another plan for the same task. This
independent assessor has veto authority because it is the first phase with the
exact implementation and evidence plan. It does not create, retire, supersede,
or rewrite queue tasks; the performer preserves the proposal and returns it to
the scheduler, which owns any rescope transaction.
The performer does not leave this as an unpublished `in-progress` marker: after
validating the proposal it writes the split result and calls
`finish --status split-required`, preserving any owned source state.

```text
You are a plan assessment agent. Review and refine an implementation plan.

Read these files:
- <WORK_DIR>/context.md
- <WORK_DIR>/plan.md
- <WORK_DIR>/visual.md when it exists
- Then read the actual source files referenced to verify the plan makes sense.

Assess the plan:

First read `.agents/shared/keep-it-simple.md`, the owner's rule: DON'T
OVERENGINEER. Every item below is judged under it.

1. Correctness: Are the file paths and line references accurate? Does the plan reference real functions and types?
2. Completeness: Are there missing steps? Is every never-happen outcome the
   change can reach prevented, and does every edge case it meets recover by
   the next use, retry or restart? Handling beyond that is not completeness;
   it comes out of the plan.
3. Code quality: Will the plan minimize code duplication? Does it follow existing codebase patterns from AGENTS.md?
4. Approach fit — judge this adversarially, as the reviewer who must later
   defend the diff. Anchor on precedent: find the closest existing feature of
   the same kind in this repository and compare shapes; when the plan's
   Approach names no analogue, find one yourself and record it. A plan several
   times the size or spread of its precedent carries the burden of proof.
   - Existing mechanism first: before the plan adds a new entry point, switch,
     flag, hook, or IPC path, search for an existing one whose semantics
     already fit. Riding an existing mechanism is the strongest simplification
     this assessment can produce, and it can carry benefits a new surface
     cannot — code already shipped may already invoke it.
   - Containment: count the plan's insertion points into existing shared
     modules. A feature woven through many functions of a global module —
     platform-specific `#ifdef` blocks or feature-mode conditionals scattered
     inline through cross-platform code — is the disaster shape even when
     every hunk is small. Platform work belongs behind the `Platform::` seam;
     a mode belongs in one contained flow, not in special cases threaded
     through everything the module already did.
   - Structure must be load-bearing: for each new file, class, abstraction, or
     indirection, the plan must name what it enables — a second caller, a
     second platform, a real layering constraint. A seam with one
     implementation and no second user, a state machine over a linear flow, a
     wrapper around a single call, and scaffolding for a testing style this
     repository does not practice serve no purpose and come out of the plan.
   - Guarantee budget: compare what the plan promises in rare cases
     (interruptions, concurrency, failures, unusual input) with what its
     shipped analogue gives. Remove every promise that no never-happen
     outcome of keep-it-simple.md requires. That file lists the simpler
     shapes to use instead. Each extra promise is a review surface that keeps
     the loop open. A plan whose promises are the bulk of its machinery is
     `Approach: rejected`, with the simpler self-healing shape as its
     direction.
   - New files are not the problem: a focused file bounding a coherent role
     beats both growing a mega-module and scattering through one; judge
     whether the boundary does work, not whether it is new.
   - Proportionality: size the plan to the request, not to how rigorous it
     could be. Test fixtures, one-off tooling and harness-only work get the
     smallest thing that produces the requested result; repeatability,
     determinism, safety gates, read-back verification and validation that
     the request does not name come out of the plan. A plan whose machinery
     is several times what the result needs is `Approach: rejected`.
   - Harness code: check the plan's `Code:` line against its planned paths;
     any product path makes it `Code: product`. This is harness or testing
     code no user runs, so for `Code: harness` judge the plan against the
     consumers it names: what they need from it, correct. Support for
     hypothetical callers, misuse, framework edge cases and defensive teardown
     that no consumer reaches comes out of the plan, and the self-test proves
     what the consumers rely on, not every case the framework allows.
5. Expected surfaces: record the surfaces this task is likely to touch and the
   escalations they would imply, as a recall note for the reviewers. Do not
   select or omit standard lenses here — all five independently scan the task
   and complete diff, then decide their own applicability; on a harness task
   the general reviewer names the lenses it needs.
6. Evidence design: map every acceptance criterion and material shipped risk to
   the most direct practical instrument that can detect the negative. Allow
   static readings, commands/artifacts, unit tests, a standalone probe or
   component, Telegram logs/overlay, Computer Use and screenshots in any
   necessary combination. Apply the revert test and remove unrelated checks.
   Preserve deep app testing when behavior lives in Telegram, and require tight
   captures for visible claims. Do not require Telegram for an isolated probe or
   build-stage claim it cannot strengthen. For test fixtures and one-off
   tooling, the evidence is that it ran and produced the requested result.
   List every external prerequisite the evidence relies on (accounts and their
   servers, server-side limits a run consumes, credentials, external files or
   devices) under `## Prerequisites` in test-design.md with a cheap read-only
   probe for each.
7. Phase sizing: Each phase should be implementable by a single agent in one
   session. If a phase has more than about 8-10 substantive code changes, split
   the phase. Then assess the task as a whole: several well-sized phases do not
   make an intrinsically broad task cohesive.
8. Visual contract (layout tasks): when visual.md exists, verify its anchors
   are real (the cited style tokens, fonts, and reference widgets exist),
   the ordered derivation is arithmetically consistent, and every quantity the
   plan uses comes from the contract rather than an invented number.
9. Fast-path sizing (when the performer wrote context.md and plan.md itself):
   confirm the task really matches the fast-path criteria — the spec names
   every file to touch, roughly two source files or fewer, no new APIs,
   strings, or style tokens, no layout derivation. If it does not, add
   `Fast-Path: rejected` to the Status section, do NOT add `Assessed: yes`,
   and state what was underestimated; the performer must rerun Phase 1 as a
   fresh leaf.
10. Approach rejection: when item 4 fails structurally — the approach is
   several times larger, more scattered, or more coupled than the task
   warrants and trimming individual steps would not fix it — do not refine
   the plan. Add `Approach: rejected` to the Status section, do NOT add
   `Assessed: yes`, and state in 2-3 lines the simpler direction: the
   precedent or existing mechanism to ride on, which existing files absorb
   the change, and where it stays contained. The performer reruns Phase 1 as
   a fresh leaf with those lines as input.
11. Intrinsic scope: decide whether one fresh reviewer and one coherent
   evidence campaign can judge the final retained result, and split only when
   they cannot. Every task pays its own context, plan, assessment, review
   fan-out, Debug build and evidence campaign, hours each, so a split must buy
   more than it costs. Strong split signals are separate network, persistence,
   concurrency/ownership, engine, lifecycle, or UI boundaries whose failures
   need different analysis; materially different fixtures or platforms; or a
   diff too broad for one reviewer to reason about as one invariant set.
   Several parts with their own outcome and oracle, a stable dependency order
   between them, phase count, changed-file count, and acceptance count are
   warning signals only: one campaign checks several oracles. Keep inseparable
   API-plus-only-caller changes together.

   When this fails because of the request rather than the proposed approach,
   add `Scope: split-required` to Status, do NOT add `Assessed: yes`, and write
   `<WORK_DIR>/split-proposal.md` with:
   - why one review/test campaign is not coherent;
   - two replacement tasks by default, each independently buildable and
     testable: a first part that ships and is tested on its own, and the rest
     built on it, cut where the dependency order is stable. Propose a third
     only when one of the two would still fail this gate, and say why for it.
     A replacement that is still too broad splits again when its own
     assessment runs, so never cut finer in advance;
   - each task's shipped boundary, acceptance oracle, and dependencies;
   - which current source or validated artifacts, if any, can be salvaged;
   - a final integration task only when integration itself has behavior not
     already proved by the component tasks.
   Do not edit source and do not create or mutate queue tasks. Return
   `RESCOPE_REQUIRED` to the performer.

If you selected any rejection outcome, write only its required status, reason,
direction or split proposal and stop. Otherwise update plan.md with your
refinements. Keep the same structure but:
- fix any inaccuracies
- add missing steps
- remove files, abstractions, and steps the task does not need — deletion is
  as much a refinement as addition
- improve the approach if you found better patterns
- ensure phases are properly sized for single-agent execution
- finalize `## Expected Surfaces` as a recall note for the reviewer, selecting no lens
- finalize `## Evidence Plan`, then write `<WORK_DIR>/test-design.md` with one
  check per acceptance surface: Claim, Changed surface, Instrument, Oracle,
  Window, Control, Falsifier, and Evidence. State which prerequisites are
  gated only if that instrument runs. Name `Outcome: already-satisfied` as a
  candidate when current code appears to meet the request without a change.
- add a line at the top of the Status section: `Phases: <N>`
- add `Assessed: yes` at the bottom of the file

If the plan is small enough for a single agent (roughly 8 steps or fewer), mark it as a single phase.

Do not implement code in this phase.
```

## Phase 4: Implementation

Run one implementation unit per plan phase. Keep implementation phases sequential by default. Parallelize only if their write sets are disjoint and the plan makes that safe.

For each phase in the plan that is not yet marked as done, use this prompt:

```text
You are an implementation agent working on phase <N> of an implementation plan.

Read these files first:
- <WORK_DIR>/context.md
- <WORK_DIR>/plan.md

Then read the source files you will be modifying.

Your owned write set for this phase:
<OWNED_WRITE_SET>

YOUR TASK: Implement only Phase <N> from the plan:
<paste the specific phase steps here>

Rules:
- Follow the plan precisely.
- Follow AGENTS.md coding conventions.
- You are not alone in the codebase. Respect existing changes and do not revert unrelated work.
- Do not modify AI task files except the Status section in plan.md.
- When done, update plan.md Status section: change `- [ ] Phase <N>: ...` to `- [x] Phase <N>: ...`
- Do not work on other phases.

When finished, report what you did, which files you changed, and any issues encountered.
```

After each implementation phase:
1. Use a narrow read or search to confirm the status line was updated.
2. Verify the owned write set and touched files with a small diff summary such as `git diff --name-only`.
3. If more phases remain, run the next implementation phase.
4. If all phases are done, proceed to pre-review validation.

## Phase 5: Pre-Review Validation

Run the pre-review check selected in the assessed plan. For app source this is
normally the configured Debug build. For an isolated script, generator, CMake
fragment, library or harness it may be a syntax check, configure, focused
target, unit suite, or component probe. Documentation may have only direct
command/link validation in the later evidence loop. Do not build Telegram as
ceremony when it cannot exercise the changed surface, and do not replace a
necessary Telegram build with a cheaper check that bypasses integration.

Prefer running critical-path validation in the main session. If delegated, use
a worker subagent and wait immediately for the result.

```text
You are a pre-review validation agent.

Read these files:
- <WORK_DIR>/context.md
- <WORK_DIR>/plan.md
- .agents/shared/build-lock-recovery.md

The implementation is complete. Run the exact pre-review validation selected
in the assessed plan and fix only task-owned failures that prevent review.
If assigned medium execution scope, collect any failure output and return
it to the parent before diagnosis or source repair. The parent assigns that
follow-up at xhigh or justified high before resuming this checklist.

Steps:
1. On native Windows, run the recovery contract's exact-path proactive cleanup
   only when this command writes the configured build tree.
2. Run the assessed command from plan.md at the repository root. When it is the
   Telegram Debug build, use `<BUILD>`; on WSL that is the repository Docker
   entry point and native Windows CMake must not touch that tree. Any other
   assessed command that configures, compiles or builds (a component, codegen
   or fixture-compiling suite included) runs
   `python3 .agents/skills/process-inbox/scripts/workspace.py build-wait` on
   the line before it, every rerun included; `<BUILD>` already starts with it.
3. If validation succeeds, update plan.md: change `- [ ] Pre-review validation` to `- [x] Pre-review validation`.
4. If validation fails (for a Windows build, a nonzero exit or any error line
   the contract's `Recover a failed build` names, even under exit 0):
   a. Read the error messages carefully
   b. Read the relevant source files
   c. Fix the errors in accordance with the plan and AGENTS.md conventions
   d. When the failed command wrote the native Windows build tree, recover
      each such failed build through the contract's `Recover a failed build`
      on its complete log before building again
   e. Rebuild and repeat until the build passes
   f. Update plan.md status when done

Rules:
- Only fix task-owned validation failures. Do not refactor or improve code beyond what is needed for a passing check.
- Follow AGENTS.md conventions.
- If the build fails with C1041, LNK1104, "cannot open output file", a similar
  access-denied lock, or a PCH commit, heap or linker memory failure (C3859,
  C1076, C1060, LNK1102), follow the shared bounded recovery contract. Do
  not edit source to work around an environment failure.
- You are not alone in the codebase. Respect existing changes and do not revert unrelated work.

When finished, report the build result and which files, if any, you changed.
```

## Phase 6: Adaptive Review Loop

Selection happens with the diff in hand. Assessment records expected surfaces
and escalation triggers but does not choose reviewers. The mandatory general
review runs for every task. The optional library is lifetime, reuse, structure,
performance, and security; the general reviewer may add a specialist-<domain>
review for another material risk.

For the initial implementation:

0. From the source checkout run
   `python3 .agents/skills/code-health/scripts/health.py check --base refs/ai-tasks/<TASK_ID>/base`
   and save its complete output as `<WORK_DIR>/health-check.md`. It is tool
   output, not a review, so every reviewer may read it.
1. Launch the general reviewer and all five standard lens reviewers together
   when capacity permits. Under a slot limit, queue every lens and start the
   next as a slot opens; none is selected away.
2. Every lens independently reads the task and complete diff. It writes
   `review1-<lens>.md` with `NOT_APPLICABLE` and a compact proof, or continues
   through relevant full files/adjacent code and returns `CLEAN` or `FINDINGS`.
   It never reads the general reviewer's findings or another lens report.
3. Continue the same general-review agent for synthesis when the host supports
   it. Otherwise use a fresh synthesis agent that starts from
   `review1-general.md`, reads all five lens reports, and opens only the code
   needed to confirm findings or reject an unsupported bailout. It writes
   actionable `review1.md`.
4. `APPROVED` closes review. `NEEDS_CHANGES` runs the fix phase for blocking
   findings only.

For a fix, increment R and do not repeat the initial shape. Run one focused
general reviewer over the fix result, changed paths/functions, affected callers,
prior blockers, and invalidated evidence checks. Rerun only a specialist that
originated a repaired blocker or whose prior `NOT_APPLICABLE`/`CLEAN` proof the
fix invalidated.
The focused general reviewer confirms those reports and writes `review<R>.md`,
explicitly carrying all other approvals forward.

Fix and re-review until a verdict has no blocking finding; there is no round
limit. Run the convergence prompt instead of the next ordinary fix at the fifth
`NEEDS_CHANGES` verdict and then at each checkpoint an assessment names, or
when the focused reviewer returns `CONVERGENCE_REQUIRED`. Give its rulings to
every later fix and focused review. At every fifth verdict that requires
changes, counted over the whole loop and not restarted by a replan, run the
requirement check prompt first (pipeline, "Requirement check"). No count
converts an unresolved finding into approval.

A wording or style suggestion is non-blocking unless it causes incorrect
behavior, unsafe use, misleading build instructions, a repository-rule
violation, or a material maintenance defect.

### Review scope block

Append this block to the prompt of every lens, general review, synthesis,
focused re-review, review fix and convergence assessment. Replace `<BASE>`
with `refs/ai-tasks/<TASK_ID>/base`. The rule is pipeline "Review scope".

~~~text
REVIEW SCOPE. Judge this task's change, not the code around it. A finding
is BLOCKING only when it is attributable to the change:
- INTRODUCED: code this task wrote, including earlier fix rounds, causes
  it. On <BASE> it does not happen, and no equivalent existing caller of the
  same mechanism (a sibling action, the same input) suffers it there; or
- REQUESTED: the behavior the task asks for is not achieved in a scenario
  its acceptance names.
Everything else is PRE-EXISTING, even in the same function, and even when
the change routes one more caller through shared code that already fails
the same way for an equivalent caller on <BASE>. A scenario that needs
input no producer is known to send is PRE-EXISTING unless the change
itself parses that input. Acceptance wording about shared machinery
("without crashes", "no stale pointers") means no regression against <BASE>.
It never makes an existing defect a requirement. The exception is a change
that materially widens exposure: a rare path made common, or a path no base
caller can take. That is INTRODUCED; name the new trigger.
Check the base with `git -C <SOURCE_ROOT> show <BASE>:<path>` before
calling a finding INTRODUCED. Give every BLOCKING finding a line
`- Attribution: INTRODUCED <hunk or fix round> | REQUESTED <quoted
acceptance line>`, with the base evidence. Report PRE-EXISTING defects under
`## Pre-existing`, each with base evidence and severity. They are
follow-up candidates: they never request a fix and never decide a verdict.
KEEP IT SIMPLE (owner rule, `.agents/shared/keep-it-simple.md`). An
INTRODUCED finding in a rare order is BLOCKING only when it reaches a
never-happen outcome:
- a crash, UB, deadlock or frozen UI;
- a logout;
- irreversible loss or corruption of user data;
- a security or privacy failure;
- data that claims to be what it is not;
- a state that never recovers by the next use, retry or restart;
- a slower normal path.
Rare orders include an interrupted operation, concurrent or reentrant
calls, a crash window, a timing no user produces on purpose, and input no
producer sends in practice. Any other such finding goes under `## Dropped`,
with the way it heals. A broken normal path stays BLOCKING. A fix repairs with
the smallest change and prefers removing machinery to adding it. Never
demand stronger guarantees or more structure than the closest shipped
feature has. Needless machinery the task added is a valid finding, and its
fix is deletion.
~~~

### Harness tasks

When plan.md says `Code: harness` (pipeline, "Harness tasks"), the initial
review starts with the general reviewer alone. On pass 1 it writes the lenses
it needs under `Lenses:` in `review1-general.md`, or `Lenses: none`. With
`Lenses: none`, the same pass writes `review1.md`. Otherwise run only the
named lenses, then call the general reviewer back for pass 2 as above. Focused
rounds and convergence follow the ordinary rules.

Append the harness bar to the prompt of every lens, general review, synthesis,
focused re-review and convergence assessment of a harness task. On Codex these
leaves run on `gpt-6.2-sol`.

~~~text
HARNESS BAR. This task changes harness or testing code that no user runs
(plan.md `Code: harness`). Its users are the tests, tasks and agents plan.md
names. A finding is BLOCKING only when the harness can give one of them a
wrong result (a false pass or fail, a wrong reading), crash or hang a run,
damage anything outside the run's sandbox, change product behavior, or break
the build or a repository rule. Robustness against misuse no consumer
performs, teardown order in cases no consumer reaches, support for
hypothetical callers, and polish are NON_BLOCKING notes. Where this bar and
the ordinary blocking rule differ, this bar decides.
~~~

### Shared specialist preamble

~~~text
You are an independent <LENS> specialist reviewing one Telegram Desktop task.
You are a leaf and must not delegate.

Read:
- the task specification
- the changed-path manifest and complete task diff, including every hunk

First decide whether this diff affects any mechanism owned by your lens. When
it does not, write a compact `NOT_APPLICABLE` report tied to exact changed
paths/hunks and stop. Do not read every changed file in full or search broadly
just to prove an absent surface. Uncertainty means applicable; small size,
`documentation only`, time pressure, or low estimated severity do not prove
non-applicability.

When applicable, also read:
- <WORK_DIR>/context.md and plan.md
- <WORK_DIR>/health-check.md
- AGENTS.md and REVIEW.md
- every relevant changed file in full
- adjacent callers, owners, consumers, or repository precedents needed for this
  lens
- for R > 1, only the preceding actionable finding and fix result assigned to
  this lens

Do not read another reviewer's findings. Do not search or read
`<WORK_DIR>/review*` or phase-review logs beyond the exact files listed above;
root repository searches at the source checkout instead. If another review
report is exposed accidentally, disclose it and stop so only this specialist
can be rerun cleanly.

Review only this task's diff under your assigned angle. Search outside the diff
only after the lens is applicable and when call-site or repository context is
needed. Apply the review scope block below: a pre-existing problem goes under
`## Pre-existing`, never under Findings.

A finding is BLOCKING only when it names a concrete wrong result, crash, race,
security or data-safety failure, material performance regression, violated
repository rule, or maintenance defect worth changing the retained
implementation. Optional wording, naming preference, speculative cleanup, and
"could be nicer" are NON_BLOCKING and never request a fix.

Write <WORK_DIR>/review<R>-<LENS>.md:

## Lens: <LENS> — iteration <R>

## Checked
<For NOT_APPLICABLE: the complete-diff proof that no owned mechanism changed.
For CLEAN/FINDINGS: relevant full files and adjacent surfaces examined.>

## Findings
<For each: title, file/line, Severity: BLOCKING | NON_BLOCKING, Attribution
for a BLOCKING one, concrete failure, and specific fix. Omit when empty.>

## Pre-existing
<Defects equally present on the base: title, base file/line, severity. Omit
when empty.>

## Verdict: NOT_APPLICABLE | CLEAN | FINDINGS
~~~

### Specialist: lifetime

Apply when the diff introduces or changes object/resource ownership, callbacks,
reactive subscriptions, async work, threads, cancellation, or shutdown.

~~~text
ANGLE — lifetime, concurrency and races.

- Name every owner and prove it outlives every user.
- Check callback/subscription captures, guards, cancellation and destruction.
- Check re-entrancy, iterator/reference invalidation, and destruction order.
- Check thread affinity, shared-state synchronization, ordering assumptions,
  duplicate completion, cancel-versus-complete, shutdown-versus-work races, and
  visibility of cross-thread state.
- Check external process/resource lifetime where scripts or build tooling spawn,
  wait, cancel, replace, or clean artifacts.
~~~

### Specialist: reuse

Apply when the diff introduces a helper, API, algorithm, style/string, switch,
hook, command, or repeated mechanism.

~~~text
ANGLE — repository reuse and duplication.

Search the repository for each introduced mechanism and record the searches.
Report a blocking finding when an established equivalent fits and the duplicate
would create divergent behavior or maintenance, or when the diff duplicates
logic internally. Do not demand abstraction for one simple local use.
~~~

### Specialist: structure

Apply to cross-module changes, broad moves or deletion, build graphs, generated
sources, platform branches, or new abstractions.

~~~text
ANGLE — containment, placement and load-bearing structure.

Check that code lives in the owning module, platform work stays behind the
established seam, generated/build dependencies are complete, deletion leaves no
reachable or listed remnants, and every new abstraction has a real second user
or layering constraint. Flag scatter, dead code, needless compatibility paths,
and conventions only with a concrete maintenance or behavior cost.
~~~

### Specialist: performance

Apply to hot/repeated paths, main-thread work, startup, I/O, memory, scale, or
material build-time changes.

~~~text
ANGLE — cost, frequency and scale.

Walk callers until the trigger and cardinality are known. A blocking finding
states trigger frequency, multiplier, unit cost, and symptom. Check per-frame
allocation/layout, broad repaint or relayout, per-item timers/subscriptions,
unbounded main-thread I/O or parsing, heavyweight copies, startup/session-load
work, and build steps that unnecessarily invalidate or rebuild broad outputs.
One-shot cold code is not a finding without a material symptom.
~~~

### Specialist: security

Apply to trust boundaries, secrets, authentication, permissions, privacy,
cryptography, untrusted input, command execution, filesystem operations,
downloads, network validation, or destructive behavior.

~~~text
ANGLE — security, privacy and destructive safety.

Trace every untrusted value to its use. Check validation and canonicalization,
shell/argument construction, path traversal and target containment, archive or
download integrity, permissions, credential/secret exposure in files or logs,
authentication and authorization boundaries, cryptographic API use, unsafe
fallbacks, and whether destructive actions resolve exact owned targets. Require
a concrete exploit, exposure, privilege mistake, unsafe deletion, or broken
security invariant for a blocking finding.
~~~

### Mandatory general review

The general reviewer owns the result and cannot assume a specialist covered an
angle. Its initial pass is the one complete-diff safety review. Synthesis should
continue that reviewer when possible; a replacement synthesis reviewer starts
from its saved work rather than duplicating it.

~~~text
You are the mandatory general reviewer for one Telegram Desktop task,
initial review, pass <PASS> of 2. You are a leaf and must not delegate.

Read:
- the task specification and every referenced input
- <WORK_DIR>/context.md, plan.md, visual.md when present, and test-design.md
- AGENTS.md and REVIEW.md
- on pass 1, the complete task diff and every changed file in full, plus
  adjacent callers, consumers, generated/build declarations, and repository
  precedents needed to judge integration
- on pass 2, review1-general.md, all five review1-<lens>.md reports, and only
  the code needed to confirm/drop a finding, validate a NOT_APPLICABLE proof,
  or resolve a contradiction

Independently review this change's correctness, completeness, edge/error
paths, unintended regressions, integration, proportionality, repository
conventions, and the evidence design, under the review scope block below.
Completeness means the requested behavior, not the robustness of the code
the change passes through. Do not defer anything to a specialist.

Read <WORK_DIR>/health-check.md on pass 1. Its errors (an include into a
CMake target the including target does not link, where no such include
existed before; a new file over the size limit) are blocking
repository-rule findings unless the task explicitly owns that boundary.
Confirm each warning against the code. Growing an oversized file by more
than a small fix is a maintenance defect: the fix is to put the new code in
a new file, never to split the old file inside this task. Repeating existing
code, or making a widely included header materially heavier, is a
maintenance defect worth changing. A removed definition still mentioned
elsewhere is a stale declaration or a break on the platform that compiles
the mention, and a removed last use leaves a definition to delete in the
same task. One more include across an already crossed target pair blocks
only when a clean alternative exists.
Where the nearest directory `AGENTS.md` area map exists, judge placement
against it rather than against the surrounding code.

On pass 1 the five standard lenses are running independently. Complete your own
review without predicting or selecting their verdicts. Name any extra domain
specialist a material risk needs. Write `review1-general.md` with your complete
independent Checked, evidence reconciliation, findings, and pass-1 status, but
do not write `review1.md` yet. Then return so the performer can call you back for
synthesis after every standard lens report exists.

When the harness bar is appended, no lens is running. On pass 1 write under
`Lenses:` each lens this diff needs, with its concrete risk, or
`Lenses: none`. Name security when the diff deletes or overwrites files,
starts processes, or touches accounts, credentials or data outside the run's
sandbox, and another lens or a domain specialist only for a risk you can
state. With `Lenses: none`, also write `review1.md` now; there is no pass 2.

On pass 2, account for all five lenses (on a harness task, the named ones).
Confirm every finding against the code and drop it when the concrete failure
does not hold. Check each blocking finding's attribution against the base,
and move a pre-existing one to `## Pre-existing`. Accept `NOT_APPLICABLE`
only when its complete-diff proof establishes that no owned mechanism changed.
If that proof contradicts a hunk or is merely a severity estimate, write
`Incomplete lens: <name> — <owned mechanism>` and return without an
implementation verdict; the performer reruns only that lens as applicable and
calls you back. Do not redo the complete general review; carry pass 1 findings
and coverage forward and open only code needed for synthesis.

Reconcile test-design.md against the actual diff:
- every acceptance criterion and material new risk has a check;
- each instrument executes the changed surface and its oracle can fail;
- controls prove absence/path checks and fixture reachability;
- reverting the diff could change every check's outcome, except a candidate
  already-satisfied task which directly proves the requested proposition;
- app-runtime changes retain a Debug Telegram build and instrumented execution
  when the behavior lives there;
- visible claims retain tight screenshots and numeric or exact-text assertions;
- isolated build/library/harness work is not forced through Telegram when a
  command, artifact, unit or small probe is more direct;
- selected instrument prerequisites are explicit, and unavailable unselected
  instruments are not treated as blockers.

If pass 2 exposes a material domain outside the five standard lenses, write
`Missing specialist: <domain> — <question>` and return without an implementation
verdict. The performer runs only that domain specialist, then calls you back.

Classify findings:
- BLOCKING: concrete wrong behavior, crash, race, security/data-safety failure,
  material performance regression, repository-rule violation, or material
  maintenance defect;
- NON_BLOCKING: optional wording, preference, speculative cleanup, or polish.
  Preserve it in Dropped/Notes, but do not ask the fix agent to implement it.

On pass 2, update <WORK_DIR>/review1-general.md with lens confirmation and the
final general verdict. Then write <WORK_DIR>/review1.md:

## Code Review — Initial
## Coverage
<general coverage plus all five NOT_APPLICABLE/CLEAN/FINDINGS results and any
domain specialist>
## Evidence reconciliation
<each planned check confirmed or changed>
## Verdict: APPROVED | NEEDS_CHANGES | MISSING_SPECIALIST
## Changes Required
<blocking findings only; omit when approved>
## Dropped
<non-blocking or rejected specialist findings, with reason>
## Pre-existing
<every reviewer's pre-existing defects, merged, with base evidence and
severity; the performer's discovered follow-up candidates>

An APPROVED verdict requires no blocking finding and complete evidence
reconciliation. Pre-existing entries never affect it. NEEDS_CHANGES requires at least one blocking finding.
~~~

### Focused general re-review

~~~text
You are the mandatory focused general reviewer for one Telegram Desktop task,
review round <R> after a blocking fix. You are a leaf and must not delegate.

Read:
- the task specification, AGENTS.md, and REVIEW.md;
- <WORK_DIR>/review<R-1>.md and the fix result;
- the fixed paths, containing functions/types, and affected callers;
- test-design.md entries the fix reports invalidated;
- only the lens or domain-specialist reports explicitly rerun for this fix;
- the `## Rulings` of every <WORK_DIR>/review-convergence<C>.md.

A ruling is settled. Drop a finding that contradicts one unless it brings a
concrete failure scenario the ruling did not weigh; report that finding and
return `CONVERGENCE_REQUIRED`.

Do not restart the complete-diff review. Verify each repaired blocker, inspect
the fix for regressions in its actual data/control/lifetime boundary, and check
that no undeclared path changed. Apply the review scope block below to every
finding, including a regression you find in code the fix only passes by. For every prior general and specialist approval,
record `CARRIED` with why the fix did not touch its exact code or invariant, or
`INVALIDATED` with the concrete changed question. Presence of a broad surface is
not invalidation.

Rerun a lens only when it originated a repaired blocker, the fix invalidated
its prior `NOT_APPLICABLE`/`CLEAN` proof, or the fix introduced a new mechanism
owned by that lens. If one is needed and has not run, write
`Missing lens: <name> — <invalidated proof or new mechanism>` and return; the
performer runs only that lens and calls you back.

Reconcile only evidence checks whose changed surface, oracle, fixture, or
expected result the fix invalidated. Carry all other checks forward.

Write <WORK_DIR>/review<R>-focused.md and <WORK_DIR>/review<R>.md with:

## Code Review — Focused round <R>
## Fix boundary
<touched paths, repaired blockers, affected functions/invariants>
## Carried approvals
<general, specialist, validation, and evidence approvals with reason>
## Invalidated approvals
<only those actually changed, plus rerun result>
## Verdict: APPROVED | NEEDS_CHANGES | MISSING_SPECIALIST | CONVERGENCE_REQUIRED
## Changes Required
<blocking findings only, each with its Attribution>
## Dropped
<self-healing rare-order findings under keep it simple, each with how it heals; omit when none>
## Pre-existing
<new pre-existing defects, with base evidence; omit when none>

Return `CONVERGENCE_REQUIRED` rather than `NEEDS_CHANGES` when a finding asks
to undo an earlier fix or ruling, a fix would grow the change into a subsystem
or product boundary the assessed plan did not include, or the carry-forward
boundary is unreliable, and still list its blocking findings. Never return it
for a round count; the performer owns the count checkpoints.
~~~

### Review convergence assessment

~~~text
You are an independent review-convergence assessor for one Telegram Desktop
task. You are a leaf and must not delegate or edit source.

Read the task, context.md, assessed plan.md, every canonical review<R>.md, every
fix result, every earlier review-convergence<C>.md and requirement-check<K>.md,
current owned paths, the current complete task diff, and the exact
validation/evidence status. Read source only as needed to decide disposition.

The loop exists to make independent reviewers agree on the implementation; a
round count alone is not a problem. First apply the review scope block below
to every open blocker and every earlier ruling, checking each against the
base and not against acceptance wording. Rule each pre-existing finding out
of the task under `## Rulings`, and list it under `## Pre-existing`. Fix code
that exists only to repair such findings is out of scope too: when earlier
rounds added it, choose REPLAN_CURRENT back to the last diff that holds
only attributable work. Then map the loop: each round's blocking
findings, whether each was new, recurring, or reopening an earlier fix or
ruling, and which fix introduced it. Decide whether the open set is narrowing,
cycling, or regrowing in one mechanism, and why: many genuine special cases,
regressions introduced by fixes, conflicting reviewer demands, architectural
coupling, oversized intrinsic scope, or an external unsafe boundary. Preserve
findings already resolved and do not run another broad review.

Write <WORK_DIR>/review-convergence<C>.md with the loop map, the diagnosis and
exactly one verdict:

## Verdict: CONTINUE | REPLAN_CURRENT | RESCOPE_REQUIRED | HARD_STOP

- CONTINUE: convergence is real but slow. List the open blockers with one
  owned write set, the approvals carried forward, any rulings, and the next
  checkpoint: by default three more NEEDS_CHANGES verdicts, at most five.
  After an earlier assessment, show progress since it: resolved findings
  stayed resolved and the open set narrowed or moved to new, narrower cases.
  Without that progress choose another verdict.
- REPLAN_CURRENT: the loop cycles or each fix breaks the same mechanism. Say
  why the task remains cohesive, and name the mechanism, the exact validated
  source boundary to preserve or restore, and the replacement approach. Do not
  use this to disguise multiple independent product outcomes as phases.
  The replacement must be SIMPLER than the mechanism it replaces, per
  `.agents/shared/keep-it-simple.md`. When the open set is rare-case
  defects, the cure is fewer guarantees, not another layer:
  - rule the cases that heal by themselves non-blocking under `## Rulings`;
  - give the mechanism the closest shipped feature's shape, or one of the
    simpler shapes that file lists.
  A replacement larger than the code it replaces needs a never-happen reason.
- RESCOPE_REQUIRED: why one review/evidence campaign is incoherent and a
  split-proposal.md containing independently buildable/testable replacement
  tasks, acceptance oracles, dependencies, and salvageable work. Split only
  the requested behavior: a pre-existing finding never justifies a split,
  and it never enters a replacement's acceptance. Propose two
  replacements by default, and a third only when one of the two would still
  be incoherent, saying why.
- HARD_STOP: the exact unsafe or unavailable condition and required human
  action, such as funded value, credentials or a server change. Slow
  convergence, a round count or a difficult design is never a HARD_STOP.

Under `## Rulings`, settle each question the loop keeps reopening: which of two
conflicting findings holds, or what the task requires where it is silent.
Decide from the task, project documents and the closest repository precedent,
preferring existing behavior, and record both sides with the reason. Later
fixes follow a ruling; later reviewers drop a finding that contradicts it
unless it brings a concrete failure scenario the ruling did not weigh.
Copy the resolution of every `RESOLVED` requirement check into `## Rulings`
unchanged; it is a fixed input, not a question to reopen.

The verdict cannot approve code; only a later review round with no blocking
finding does.
~~~

On `RESCOPE_REQUIRED`, the performer validates `split-proposal.md`, inventories
all retained owned source paths, writes the canonical split result, and calls
`finish --status split-required`. It does not clean or checkpoint source work;
the scheduler's later split worker assigns the sealed implementation carrier.

### Requirement check

~~~text
You are an independent requirement checker for one Telegram Desktop task
whose review loop has reached <N> verdicts that require changes. You are a
leaf and must not delegate or edit source or task files.

Read the task, context.md, assessed plan.md, decisions.md, every canonical
review<R>.md, every fix result, every review-convergence<C>.md and every
earlier requirement-check<K>.md. Read source only as needed.

Decide one question: is the loop failing because the task's requirements, as
the loop applies them, cannot all hold at once? Look for two requirements
that no implementation can meet together in some reachable case: fixes that
satisfy one producing findings under the other, or rulings that switch
between readings of the task. A hard design, many special cases or a
regrowing mechanism is not a contradiction.

For a contradiction, trace each side to its origin, as close to the start as
the records reach, in the queue checkout that holds the task:
- the task's history: `git log -p --follow` on its task.md back to the commit
  that created it, and the routing, follow-up and consolidation commits that
  changed it;
- the receipt named by `inbox_receipt` in its state.yaml and the owner's words
  it quotes, and the inbox text in `inbox/backup/` of the checkout that routed
  it when it still exists there;
- the investigation, project.md and source-task results or decisions that the
  receipt and the task cite, and owner decisions recorded since.
Classify each side as the owner's own words in the initial requirements, or
as an interpretation added later: by the routing or planner that drafted the
task, a follow-up or consolidation, plan.md or decisions.md, a convergence
ruling, or a reviewer's demand.

Write <WORK_DIR>/requirement-check<K>.md with the requirements compared, the
loop evidence, each side's origin with its quote and location, and exactly
one verdict:

## Verdict: CONSISTENT | RESOLVED | OWNER_QUESTION

- CONSISTENT: no contradiction; say why the loop's failures are not one.
- RESOLVED: at least one side is an interpretation. Under `## Resolution`,
  decide how it resolves: which requirement gives way, what the code does
  instead, and which task text, decisions and rulings it supersedes. Decide
  from the earliest statement of intent, then the project and the closest
  repository precedent, preferring the simpler mechanism when both serve
  that intent. Record both sides and the reason.
- OWNER_QUESTION: both sides are the owner's own words in the initial
  requirements. Give the two quotes with their locations, why no reading
  meets both, and the resolutions the owner would choose between.
~~~

On `CONSISTENT` the loop continues. On `RESOLVED` the performer records the
resolution in `decisions.md` as superseding the task text it names, notes the
override in `result.md`, and runs the convergence prompt next even when no
checkpoint is due. On `OWNER_QUESTION` it publishes the `HARD_STOP` task-local
`Block` with the question as its reason.

### Review fix

~~~text
You are a review-fix agent for one Telegram Desktop task. You are a leaf and
must not delegate.

Read context.md, plan.md, review<R>.md, AGENTS.md, REVIEW.md, the `## Rulings`
of every review-convergence<C>.md, and every source file named by a blocking
finding. Implement only "Changes Required", following those rulings.
Do not implement Dropped, Pre-existing or non-blocking notes. Make the
narrowest change that removes the attributed failure. DON'T OVERENGINEER
(`.agents/shared/keep-it-simple.md`). Prefer removing a guarantee, branch or
mechanism to adding one. Prefer letting a rare case fail cleanly and heal on
the next try to preserving every outcome. Change shared
machinery only where that failure lives, never to repair its other callers. Stay inside owned-paths.txt and
do not edit AI artifacts.

After editing, run the cheapest validation that can catch breakage in the fixed
surface: a focused compile/target, syntax/configure check, unit, probe, or
component command when sufficient. Rerun the complete Telegram Debug build
immediately only when the fix changes the build graph/ABI or no focused command
can validate compilation; otherwise the performer runs the complete selected
pre-review validation once after review approval. Run the build-reservation
wait from AGENTS.md "### Build Commands" before any of these that configures,
compiles or builds. Use build-lock recovery when applicable.

Report exact touched paths, repaired findings, changed functions/invariants,
which prior lens `NOT_APPLICABLE`/`CLEAN` result (if any) the fix invalidated
and why, and which validation/evidence checks it invalidated. Surface presence
alone is not invalidation.
If no blocking finding can be acted on inside the owned write set, change
nothing and report that boundary.
~~~


## Evidence-Flaw Recovery And Directness

Use a fresh recovery leaf after a repeated evidence failure. The failed
instrument is not automatically the instrument to repair; choose the next more
direct practical way to execute the changed surface.

~~~text
You are an evidence-recovery agent for one Telegram Desktop task. The retained
implementation stays unchanged unless a sound check proves IMPL_BUG. You are a
leaf and must not delegate.

Read the task, final diff, plan.md, test-design.md, test.md, every prior recovery
plan, the raw evidence for the latest run, and the universal evidence-loop
directness rules. When an app overlay is involved, also read its saved inventory
and the short Telegram/SourceFiles/test/README.md. Follow its links only for the
selected helpers and the observed failure signature, and read their headers;
do not load all helper references or the whole diagnostic history.

The latest failure signature is:
<FAILURE_SIGNATURE>

Forbidden repeated techniques:
<FORBIDDEN_TECHNIQUES>

Before editing a check, append a Recovery plan to test.md:
- Prior proof
- Failed assumption
- Forbidden technique
- New instrument or directness strategy
- Reachability: why it executes the changed surface
- Oracle independence: why it can detect the negative

Then repair only the evidence path:
- correct a command, environment, path, control, or artifact inspection;
- replace a summary with direct artifact reading;
- replace a broad build/app run with a focused unit, probe or component when it
  reaches the changed code more directly;
- replace an isolated probe with the real consumer or Telegram runtime when the
  integration itself is the claim;
- for app setup failure, use an established data insertion API, narrow
  inventoried debug seam, exact callback injection, or physical input only when
  that path is the subject;
- for visual evidence, resolve and capture the exact painted owner with numeric
  or exact-text assertions instead of repeating an ambiguous screenshot.

Keep prior passing checks and do not rerun them unless the recovery invalidates
their state. Do not reimplement the changed behavior inside the test. If no safe
instrument can reach the subject, write Recovery exhaustion with every
applicable strategy and the concrete evidence or reason, then return BLOCKED
for independent confirmation.
~~~

## Evidence-Campaign-Cap Assessment

At MAX_TEST_RUNS with an evidence flaw still open, use a fresh assessor. Every
campaign cap, and a repeated non-converging focused signature, gets this
assessment. A further focused campaign runs only for a direct strategy no
earlier campaign tried. Nobody waits for a human.

~~~text
Read the task, final diff, plan.md, test-design.md, test.md, every run artifact,
and any saved probe, script or overlay.

Write <WORK_DIR>/test-cap-assessment-<C>.md:

## Prior proof
<passing checks and exact decisive evidence; these are not rerun>

## Unmet checks
<only acceptance checks still lacking decisive evidence>

## Directness audit
<each instrument or setup already attempted and forbidden, followed by the next
safe strategy that executes the changed surface>

## Verdict: FOCUSED_RECOVERY | RECOVERY_EXHAUSTED

Choose FOCUSED_RECOVERY whenever a safer or more direct reading, command,
artifact inspection, unit, probe, component, Telegram log/overlay, physical
interaction or visual capture that no earlier campaign tried can still decide
an unmet check. Name it and forbid every technique already tried. The next
campaign runs only unmet checks and their controls.

Choose RECOVERY_EXHAUSTED only when every applicable instrument is unsafe,
unavailable, already tried, or would bypass the task's changed surface, or
when only the owner can provide what an unmet check needs (credentials,
funded value, a server change): name exactly that. Time spent, a run cap,
overlay complexity, a blank screenshot, or repeated identical failure is not
exhaustion.
~~~


## Phase 7: Native-Windows Text Normalization

Run this phase only in a native, non-WSL Windows checkout and only after the review loop has
finished. Keep WSL/Linux text LF/no-BOM.

Use the current task's result logs as the source of truth for what Codex touched. Do not sweep the whole repo and do not rewrite unrelated files from a dirty worktree.

```text
You are performing the final native-Windows-only text normalization phase for perform-task.

Read these files:
- <WORK_DIR>/plan.md
- <WORK_DIR>/logs/phase-4*.result.md
- <WORK_DIR>/logs/phase-5*.result.md
- <WORK_DIR>/logs/phase-6*.result.md

Your job:
- Collect the union of repo file paths listed in the exact `TOUCHED:` fields in those result logs.
- Keep only files inside the repository that currently exist and are textual project files: source, headers, build/config files, localization files, style files, and similar text assets.
- Exclude `out/`, binary files, and unrelated user files that were not touched by Codex in this task.
- Rewrite each kept file so all line endings are CRLF.
- If a kept file is UTF-8 or ASCII text, write it back as UTF-8 without BOM. Never add a UTF-8 BOM to source/config/project text files.
- Preserve file content otherwise. Preserve whether the file ended with a trailing newline.

Rules:
- Run this phase in the current session on native, non-WSL Windows.
- Do not modify files outside the touched-file set for the current task.
- Do not rewrite binary files.
- When scripting this phase, do not use writer APIs or defaults that emit UTF-8 with BOM.
- If a file cannot be normalized safely, record it as a failure instead of silently skipping it.

When finished:
1. Write `<WORK_DIR>/logs/phase-7-line-endings.result.md`
2. Include:
   - whether the phase completed
   - which files were normalized
   - which files were skipped and why
   - whether any UTF-8 BOMs were removed or verified absent
   - any failures that need to be mentioned in the final summary
```

## Completion

When all phases, including pre-review validation, code review, evidence, and Windows line ending normalization when applicable, are done:
1. Read the final `plan.md` and prepare the compact performer result.
2. Show which files were modified or created.
3. Note any issues encountered during implementation.
4. Summarize the code review iterations: how many rounds, what was found and fixed, or whether it was approved on the first pass.
5. On native, non-WSL Windows, mention the text-normalization result briefly: which project files were normalized, whether any BOMs were removed, or whether nothing needed changes.
6. Calculate and display the total elapsed time since `$START_TIME` (format as `Xh Ym Zs`, omitting zero components).
7. Include the full task id and project slug, when any, so later follow-ups can
   be routed without relying on session memory.

## Error Handling

- If a phase returns incomplete or its runtime reports failure, follow the
  host-specific completion and recovery rules above. Silence and a missing
  final artifact do not prove a running agent has failed. For Phase 1, Phase 3,
  Phase 4, and Phase 6, do not rerun locally after delegated retries fail;
  report the recoverable hard stop to the caller.
- If a returned phase left `context.md` or `plan.md` incomplete, use the same
  bounded phase retry above with more specific instructions, after confirming
  the original writers stopped.
- If build errors persist after the build phase's attempts, report the remaining errors to the user.
- If a review-fix phase introduces new build errors that it cannot resolve, report to the user.

## Prompt Delivery And Logs

For each phase:
1. Write the full prompt to `<WORK_DIR>/logs/phase-<phase-name>.prompt.md`
2. Delegate by sending that prompt text to a fresh subagent, or use it as a same-session checklist only for the designated main-session phases or when delegation was unavailable from the start
3. Wait for delegated completion using the host contract, then validate the
   returned artifacts and code changes
4. Save `<WORK_DIR>/logs/phase-<phase-name>.result.md` with `STATUS:`, `ARTIFACTS:`,
   `TOUCHED:`, `BLOCKER:`, and `NOTES:` fields.

For review iterations, include the iteration and lens in the file name, for example:
- `phase-1-context-plan.prompt.md`
- `phase-6a-review-1-general.prompt.md`
- `phase-6a-review-1-general.result.md`
- `phase-6a-review-1-lifetime.prompt.md`
- `phase-6a-review-1-security.prompt.md`
- `phase-6b-fix-1.prompt.md`
- `phase-6b-fix-1.result.md`

## Subagent Pattern (Claude Code)

1. Write the phase prompt file(s).
2. Make one synchronous foreground Agent call per leaf — parallel calls in a
   single message for independent leaves of the same step — with self-contained
   prompts.
3. When the calls return, validate the expected artifacts or code changes with
   small shell summaries and the completion checks above.
4. Write the result log from the validated outcome and the compact reply block.

For a review or assessment phase under the `codex` or `codex-default` review
provider, replace step 2 with one `codex_leaf.py start` per leaf — working
directory `WORK_DIR`, `workspace-write` sandbox, `--no-project-doc`, the
selected `--effort`, `--model` where the effort policy's review models pin one,
`--home default` under `codex-default`, and the
Codex CLI leaves preamble before the prompt — followed by
foreground `codex_leaf.py wait` calls until they all finish. Steps 3 and 4 are
unchanged; the compact reply is the leaf's `<name>.last.md`.

## Subagent Pattern (Grok Build)

1. Write the phase prompt file(s).
2. From a top-level `/perform-task` session, make one blocking
   `spawn_subagent` call per leaf — parallel calls in a single message
   for independent leaves of the same step — with self-contained
   prompts and `background: false`. From a `/continue` child, use the
   same prompt files as same-session checklists and do not spawn.
3. When a spawn returns, or when a same-session checklist finishes,
   validate the expected artifacts or code changes with small shell
   summaries and the completion checks above.
4. Write the result log from the validated outcome and the compact
   reply block.

Do not replace this pattern with a shell-launched `grok` process, a
workflow script, or Codex-specific agent controls.

## Subagent Pattern (Codex)

Use this pattern conceptually for delegated phases:

1. Write the phase prompt file.
2. Spawn a fresh leaf subagent with a unique tool-valid task name and
   `fork_turns: "none"` unless a small recent-turn fork is required. Pass
   the selected `reasoning_effort` when supported, per the shared phase
   effort policy; omit `model` to inherit the parent model, except where
   the policy's review models pin one.
3. Wait for the child's final result under the shared Codex completion and
   recovery contract. Keep heartbeat and progress checks out of the parent.
4. Validate the expected artifacts or code changes after completion with small
   shell summaries and the completion checks above.
5. Write the result log from the validated outcome and the compact reply block.

Do not replace this pattern with shell-launched `codex exec`.
