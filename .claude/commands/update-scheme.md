---
description: Update api.tl from the in-development API scheme endpoint
argument-hint: [layer N] [check]
allowed-tools: Bash, Read, Grep, Glob, Edit, AskUserQuestion
---

# Update the API Scheme

Read `.agents/skills/update-scheme/SKILL.md` completely and follow it.

Claude Code substitutions:

- Run the script with the `Bash` tool: `python` on Windows, `python3`
  elsewhere.
- When the request names no layer, ask with `AskUserQuestion`: the layer
  after the one `api.tl` has as the first option, and a refresh of the
  current layer as the second, noting it is only for a layer not yet
  deployed.
- Save a raw response only into the session scratchpad.

Request: $ARGUMENTS
