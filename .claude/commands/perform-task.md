---
description: Implement one existing AI task by short name or full id
allowed-tools: Read, Write, Edit, Glob, Grep, Bash, Agent, AskUserQuestion, TodoWrite
---

# Perform One AI Task

Read `.claude/ai-workflow-adapter.md` and
`.agents/skills/perform-task/SKILL.md` completely. Follow the shared skill with
the Claude adapter's delegation and text-handling substitutions. Resolve, start
or resume, implement, verify, and publish only the named task. Do not
continue with other queue work, route discoveries, or consolidate pending tasks
afterward; those post-result phases belong to the `continue` scheduler.
If assessment or review convergence proves the task intrinsically broad,
publish the shared `split-required` result with retained source state and stop;
do not create its replacement tasks in this command.

Apply the shared pipeline's conditional `[ai] ` commit-subject rule exactly;
decide it per commit, require it only when all changes and the purpose are
exclusively AI workflow or infrastructure, and forbid it for product or mixed
commits.

Before `start`, `retry`, or resuming, run the shared
`workspace.py project-switch --project <slug> --task <id>` for the task's project unless
the `continue` scheduler says it already did; the owner never switches
branches by hand. When it refuses uncommitted changes of unknown origin, ask
the owner with `AskUserQuestion` in an interactive invocation, or return the
refusal to the scheduler in a delegated one.

Apply the shared source-lineage gate before Phase 1 and pass explicit source
task requirements to `start` or `retry`. A pre-Phase-1 mismatch never
publishes a Block: in a delegated invocation return the clean routing stop to
the scheduler, in a direct one bring the existing commits to the project
branch yourself, as the shared `continue` skill's "Bring in missing
prerequisites" describes, and start the task. A mismatch first established
after Phase 1 publishes the shared clean task-local Block; it never becomes a
cherry-pick, rebase, merge, backport, or branch-sync operation inside the
started task.

Delegate phases with synchronous foreground Agent calls per the adapter; leaf
phase agents receive self-contained prompts and are not told to read the
adapter. Use the Agent tool for delegation; do not start Claude subprocesses
through Bash. Reviews and assessments run as Codex CLI leaves per the
adapter's review and assessment provider, in the `work` Codex home unless
the arguments below ask for `codex-default` or for your own model, or a
scheduler prompt names another `Review provider:`; such a choice is not part
of the task name.

Task short name or full id, optionally followed by a review provider choice:

```text
$ARGUMENTS
```
