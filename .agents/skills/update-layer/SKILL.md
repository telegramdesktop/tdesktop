---
name: update-layer
description: Move the in-development API layer branch onto the current branch, refresh its scheme from the endpoint with placeholder build fixes, start or refresh the next layer's branch when features moved there, and rebase and force-push every project branch built on them. Use when the user asks to update, rebase or move the layer branches, or says features moved to the next layer.
---

# Update the layer branches

The owner keeps an in-development API layer N on the branch `layerN` in
`private`. On top of the base branch it carries the owner's commits
"Update API scheme to layer N." and "Fix build after API scheme update to
layer N.", then client commits that belong to no project. Project branches sit
on top of it. One run moves all of that onto the current base:

1. `layerN` is rebased onto the base, its scheme is refreshed, and the build
   is fixed with placeholders.
2. When features moved to layer N+1, `layerN+1` holds that layer's scheme on
   top of `layerN`.
3. Every project branch moves onto `layerN`, or onto `layerN+1` when it uses
   the API that moved.

The request gives N, says whether features moved to N+1, and may name project
branches that are not on the layer yet but should move onto it. The base is the
branch checked out when the run starts, usually `alpha`. When running in Claude
Code, read `.claude/commands/update-layer.md` for that host's substitutions.

## Rules

- `git fetch private --prune` first. Before rewriting anything, record the
  fetched tip of every branch the run will push. Every push is
  `--force-with-lease=<branch>:<recorded tip>`, so a commit someone pushed
  meanwhile is never overwritten. When a lease fails, stop and report it.
- Nothing is pushed until both layer branches build. Then the layer branches
  are pushed, then the project branches.
- Never rewrite checkout mirrors (`ai-<checkout tag>`), `wip/*`, `backup/*`,
  `private-canary`, `alpha` or `dev`. A deployed layer's scheme never changes:
  refresh only layers the request names.
- Resolve conflicts as `.agents/skills/rebase/SKILL.md` describes, by the
  intent of both sides. Never drop a hunk to make a commit apply.
- Commits get no body. The scheme and build-fix commits keep the subjects
  above. Fixups keep the original commit's author.

## Steps

1. **Layer N.** Check out `layerN`. Reset it to `private/layerN` when the
   local branch has no commits of its own, and rebase it onto the base.
2. **Scheme N.** Run the `update-scheme` skill's script with `--layer N` and
   commit the result with `git commit --fixup=<the "Update API scheme to layer
   N." commit>`.
3. **Build fix N.** Regenerate the scheme and run a full build. For each error
   the scheme caused, make the smallest placeholder change, never feature work:
   - New arguments: `MTP_flags(0)`, and empty `MTPlong()`, `MTPint()` or
     `MTPstring()` values with the field name in a comment.
   - An exhaustive `.match()` that meets a new constructor: handle it the way
     that code handles unsupported data.
   Commit with `--fixup=<the "Fix build after API scheme update to layer N."
   commit>`. When the branch has no such commit, make it right after the
   scheme commit. Then run `git -c sequence.editor=: rebase -i --autosquash
   <base>` and build again until the build is clean.
4. **Layer N+1**, only when features moved:
   - If `private/layerN+1` exists, rebase its own commits onto the new
     `layerN`, refresh its scheme with `--layer N+1` and fix the build as in
     steps 2–3, with N+1 in the subjects.
   - Otherwise create `layerN+1` from `layerN`. Refresh its scheme with
     `--layer N+1`, commit it as "Update API scheme to layer N+1.", then fix
     the build as in step 3, as the commit "Fix build after API scheme update
     to layer N+1.".
5. **Plan.** Before any push, run `python3
   .agents/skills/update-layer/scripts/layer_plan.py --layer N`. Add `--next`
   when `layerN+1` exists, and `--also <branch>...` for the branches the
   request names. It finds the project branches that carry a version of the
   layer's scheme commit, keeps stacked branches on their parent, and assigns
   each one to `layerN+1` when it uses API that moved there. It skips mirrors
   and other branches the rules exclude. It lists the commits to replay
   without the old layer commits and their copies. Read the whole plan. Fix by
   hand, or ask the user about, anything marked `MERGES`, `CONFLICT` or
   `USES REMOVED API`, and any branch that uses changed names.
6. **Push the layers.** `git push --force-with-lease=layerN:<old tip> private
   layerN`, and push `layerN+1` the same way, or with `-u private layerN+1`
   when it is new.
7. **Project branches.** Replay them in a temporary worktree outside the
   repository, so the checkout's build stays valid: `git worktree add --detach
   <path> <target>`. For each branch in the plan's order:
   1. Run `git checkout --detach <new tip of its target>`.
   2. Run `git cherry-pick <commits>` and resolve any conflicts.
   3. Push with `git push --force-with-lease=<branch>:<old tip> private
      HEAD:refs/heads/<branch>`.
   A stacked branch goes onto its parent's new tip. Remove the worktree at the
   end. Project branches are not built. Their owners build them.
8. **Report.** For each branch, give the old and new tips and the layer it is
   on. Also report the build fixes, the conflicts and how they were resolved,
   the skipped branches and why, and anything left for the user. Notes outside
   this repository, such as the AI queue's project files, may now name a stale
   layer. Mention them; do not edit them.
