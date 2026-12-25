---
description: Build up a new private-canary from dev, alpha, the layer branch and the non-experimental project branches
argument-hint: [up to layer N] [base <branch>]
allowed-tools: Bash, PowerShell, Read, Edit, Write, Grep, Glob, AskUserQuestion
---

# Build Up private-canary

Read `.agents/skills/canary/SKILL.md` completely and follow it.

Claude Code substitutions:

- Run the script with the `Bash` tool: `python` on Windows, `python3`
  elsewhere.
- Put the plan file and the temporary worktree in the session scratchpad.
- Ask with `AskUserQuestion` only about what the skill marks for the owner.

Request: $ARGUMENTS
