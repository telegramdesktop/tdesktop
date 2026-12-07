# WSL checkout opened from Windows

Read on demand from `AGENTS.md` "### WSL checkout opened from Windows": before
working in a checkout opened through a `\\wsl.localhost\...` UNC path, and
before starting a WSL build from Windows.

This checkout may be opened in Codex Desktop through the Windows UNC path
`\\wsl.localhost\{distro}\home\{user}\Telegram\tdesktop`, while the real Linux
path is `/home/{user}/Telegram/tdesktop`. Treat it as a WSL/Linux checkout
first, not as a native Windows checkout.

## Commands and paths

- Prefer running repository-aware commands through WSL:

```powershell
wsl.exe -d {distro} --cd /home/{user}/Telegram/tdesktop -- <command>
```

- PowerShell can read and write files through the UNC path, but native Windows
  tools may see different ownership, path, executable, or line-ending behavior
  than Linux tools.
- Git from PowerShell over `\\wsl.localhost\...` can fail with
  `detected dubious ownership`. Use WSL Git instead. Do not change global Git
  `safe.directory` settings unless the user explicitly asks for that.
- Keep path styles matched to the shell. Use
  `/home/{user}/Telegram/tdesktop/...` with WSL commands, and quoted
  `\\wsl.localhost\{distro}\home\{user}\Telegram\tdesktop\...` paths with
  native Windows commands. Avoid passing UNC paths to Linux tools or Linux
  paths to native Windows tools unless the tool explicitly supports them.
- If a command behaves strangely from the PowerShell UNC working directory,
  retry the same command through
  `wsl.exe -d {distro} --cd /home/{user}/Telegram/tdesktop -- ...` before
  concluding the repository or command is broken.
- Recursive searches and repo inspection are usually faster and more faithful
  through WSL, for example
  `wsl.exe -d {distro} --cd /home/{user}/Telegram/tdesktop -- rg ...`.

## Builds

- Do not assume the WSL host has the build toolchain installed directly. In
  this setup, WSL may not have `cmake`, while Windows may have `cmake`, and the
  configured `out/` tree may still target the Linux Docker toolchain. Do not
  run native Windows `cmake --build out` against a Linux/Docker build tree.
- Existing build outputs may be Linux binaries, for example
  `out/Debug/Telegram` as an ELF executable, not `Telegram.exe`. Verify the
  build tree before assuming which platform produced it.
- For WSL/Linux builds, use the Docker build entry point from the repository
  root: `Telegram/build/docker/centos_env/build_debug.sh`, after the
  build-reservation wait from `AGENTS.md` "### Build Commands". The Docker
  daemon must be reachable from WSL; checking `docker info` is fine, but do not
  start a build unless the user asked for one. From Windows, run both through
  a login shell, so the wait sees the `TDESKTOP_WINDOWS_BUILD_WAIT` export; a
  plain `wsl.exe ... -- <command>` does not read the startup file that holds
  it:

```powershell
wsl.exe -d {distro} --shell-type login --cd /home/{user}/Telegram/tdesktop -- python3 .agents/skills/process-inbox/scripts/workspace.py build-wait
wsl.exe -d {distro} --shell-type login --cd /home/{user}/Telegram/tdesktop -- Telegram/build/docker/centos_env/build_debug.sh
```

## Windows build reservation

On a Windows machine the build reservation is the native Windows one. A WSL
checkout exports `TDESKTOP_WINDOWS_BUILD_WAIT` once, in the startup file a
login shell reads (for Bash, the first readable file of `~/.bash_profile`,
`~/.bash_login`, `~/.profile`, in Bash's login order), as the absolute WSL
path of an executable shim (the path alone, run without a shell) that `exec`s
a native Windows Python with the absolute Windows path of a native checkout's
`.agents\skills\process-inbox\scripts\workspace.py` and `build-wait`. When that
checkout's sibling `ai-tdesktop` is not the one the timing campaigns use, the
shim also sets the Windows `AI_TDESKTOP_ROOT` and passes it through `WSLENV`
with `/w` (the commented line):

```sh
#!/bin/sh
# export AI_TDESKTOP_ROOT='WINDOWS_AI_TDESKTOP_ROOT' WSLENV="${WSLENV:+$WSLENV:}AI_TDESKTOP_ROOT/w"
exec "/mnt/DRIVE/PYTHON_DIR/python.exe" 'WINDOWS_SOURCE_ROOT\.agents\skills\process-inbox\scripts\workspace.py' build-wait
```

`build-wait` in WSL runs the shim first, then its own check; when the setting
is missing or unusable or the shim fails, it prints a diagnostic and goes on.

## Line endings

- Be careful with text file line endings. In a WSL/Linux checkout, files
  should remain LF-only unless the file already uses another convention. CRLF
  finishing applies only to native, non-WSL Windows runs/checkouts. Do not let
  PowerShell or Windows tools silently rewrite WSL files to CRLF. If a file
  becomes mixed, normalize it back to the convention appropriate for the
  current checkout, without adding a UTF-8 BOM.
- When using the local `perform-task` skill from this WSL checkout, keep
  external AI task artifacts and edited project text files LF-only. Treat its
  Windows text-normalization phase as not applicable to WSL, except to record
  that line endings were checked and kept LF/no-BOM. Run CRLF normalization
  only in a native, non-WSL Windows checkout.
