---
name: canary
description: Build up a new private-canary from origin/dev, private/alpha, the API layer branch up to a given layer and every live non-experimental project branch, stacked one on another, then force-push it. Use when the user asks to build up, rebuild or refresh private-canary, for example "build up a new private-canary with features up to layer 239".
---

# Build up private-canary

`private-canary` is a throwaway integration branch: the base, then the own
commits of `private/alpha`, of the highest `private/layer<K>` with K at most
the requested layer, and of every live project branch, one project after
another. A project marked `experimental: true` in its ai-tdesktop
`projects/<slug>/project.yaml` is left out, and so is a project whose branch
carries a layer above the requested one. Branches that are not live projects
never enter. Nothing but `private-canary` is rewritten. When running in
Claude Code, read `.claude/commands/canary.md` for that host's substitutions.

The request gives the layer N ("features up to layer 239"); without one, use
the highest `layer<K>` branch on `private`. The base is `origin/dev` unless
the request names another. Refreshing a layer's scheme is not part of this
skill: when the request also asks for it, run `update-layer` or
`update-scheme` first, push the layer branch, and only then build the canary
from it.

## Steps

1. **Fetch.** `git fetch private --prune` and `git fetch origin`. Record the
   tip of `private/private-canary`.
2. **Plan.** From the main checkout, where the submodules are checked out:

   ```bash
   python3 .agents/skills/canary/scripts/canary_plan.py plan --layer N \
     --out <scratch>/canary.txt
   ```

   Read the report: the stack, what was left out and why, and the submodule
   pins. A pin marked `DIVERGED` needs a merge commit in that submodule; ask
   the owner before going on. Show the owner the stack and the left-out list
   only when something looks wrong, such as a project left out for a layer
   it should not need.
3. **Stack.** In a temporary detached worktree at the base (never the main
   checkout, which may hold a task), cherry-pick the planned commits in
   order:

   ```bash
   git worktree add --detach <scratch>/canary origin/dev
   git -C <scratch>/canary cherry-pick --empty=drop $(cat <scratch>/canary.txt)
   ```

   Resolve each conflict by the intent of both sides, as
   `.agents/skills/rebase/SKILL.md` describes: the stacked projects are
   independent, so the usual answer keeps both changes. Earlier canaries met
   most of the same conflicts; compare the resolved file with the same file
   in the old `private/private-canary`. Never drop a hunk to make a commit
   apply. Continue with `GIT_EDITOR=true git cherry-pick --continue`.
4. **Check.** In the worktree:

   ```bash
   python3 .agents/skills/canary/scripts/canary_plan.py check --layer N
   ```

   It fails on an old canary commit that is neither in the new one, nor in
   the base, nor in a branch the plan left out, and on conflict markers.
   A missing commit is either a plan bug or a commit that landed under
   another subject: read it before going on. The canary workflow builds the
   pushed branch; build locally only when the owner asks.
5. **Push.** `git push --force-with-lease=private-canary:<recorded tip>
   private HEAD:refs/heads/private-canary`, then remove the worktree. When
   the lease fails, someone pushed meanwhile: stop and report it.

## Report

The base and layer, each stacked branch with its commit count, everything
left out with its reason, every conflict with how it was resolved, the
submodule pins the canary moves, and the old and new canary tips (the old tip
is the undo path).
