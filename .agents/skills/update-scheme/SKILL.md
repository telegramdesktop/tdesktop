---
name: update-scheme
description: Update Telegram/SourceFiles/mtproto/scheme/api.tl from the in-development API scheme endpoint, whose URL and bearer token are local secrets. Use when the user asks to update, refresh or pull the API scheme or layer, or to check whether a newer one is out.
---

# Update the API scheme

Fetch the in-development scheme and write it into
`Telegram/SourceFiles/mtproto/scheme/api.tl`. Run every command from the
repository root. When running in Claude Code, read
`.claude/commands/update-scheme.md` for that host's substitutions.

## Secrets

The endpoint URL and its bearer token never enter the repository, a command
line or the conversation. Each machine keeps them in one file each:

- `~/.claude-secrets/api-scheme.url`, the base URL; the script adds the
  `layer` query parameter
- `~/.claude-secrets/api-scheme.token`, the bare token without `Bearer`

Never print, `cat`, echo or quote either file, and never put either value in
a tool argument. Only the script reads them. When a file is missing, stop and
tell the user to create it on this machine; never ask them to paste a value
into the conversation.

## The layer

The endpoint serves a scheme for any layer number, so only the user knows
which layer is in development. Once a layer is deployed its scheme in
`api.tl` must not change. Take the layer from the request. When the request
names none, ask, offering the layer after the one `api.tl` has now; never
default to refreshing the layer `api.tl` already has.

## Steps

1. Run `python3 .agents/skills/update-scheme/scripts/update_scheme.py
   --layer N` (`python` on Windows). Add `--check` when the request only
   asks what changed. The script refuses a layer lower than the one `api.tl`
   has. It fetches with curl, checks that the response is a TL scheme and
   appends the `// LAYER N` line the endpoint leaves out. It writes `api.tl`
   with the checkout's existing line endings and prints the layer change and
   the added, removed and changed constructors and methods.
   - Exit 1: setup or fetch error. Report the message.
   - Exit 2: the response is not a scheme of the requested layer. Rerun with
     `--save-response <scratch path>`, inspect that file and report what came
     back. Change the script only when the user agrees the format changed.
2. Read `git diff -- Telegram/SourceFiles/mtproto/scheme/api.tl`. A diff that
   rewrites most of the file, or removes much that no new feature explains,
   means the response is wrong: report it, restore the file and stop.
3. For each removed or changed name, search the sources for its generated
   identifiers: `MTP_name` and `MTPDname` for a constructor, and
   `MTPnamespace_Method` for a method, so `messages.sendMessage` becomes
   `MTPmessages_SendMessage`. Those call sites will need updates to build.
4. Report the layer and, in plain terms, what is new or changed, plus the
   call sites from step 3. Do not build, fix call sites or commit unless the
   request asks for it. A commit has no body; its subject is
   `Update API scheme to layer N.` when the layer changed and
   `Update API scheme on layer N.` when it did not.
