---
description: Rebase the API layer branches onto the current branch, refresh their schemes and move the project branches
argument-hint: <layer N> [features moved to N+1] [also <branch>...]
allowed-tools: Bash, PowerShell, Read, Edit, Write, Grep, Glob, AskUserQuestion, TodoWrite
---

# Update the Layer Branches

Read `.agents/skills/update-layer/SKILL.md` completely and follow it.

Claude Code substitutions:

- Run scripts with the `Bash` tool: `python` on Windows, `python3`
  elsewhere.
- Run full builds with `Bash` and `run_in_background`, and wait for the
  notification instead of polling.
- Put the temporary worktree in the session scratchpad.
- Track the branches with `TodoWrite`, one item per branch.
- Ask with `AskUserQuestion` only about plan entries the skill marks for the
  user.

Request: $ARGUMENTS
