#!/usr/bin/env python3
"""Compile the actual preview cleanup lambda with GCC and pinned GSL.

This standalone component check uses synthetic label doubles, not an app UI.
Only run against a trusted local source tree and toolchain.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


_CORRECT = "for (const auto &row : *rowLabels)"
_OLD = "for (const auto row : *rowLabels)"
_PREFIX = r"""
#include <gsl/pointers>
#include <cassert>
#include <string>
#include <vector>
using QString = std::string;
struct FlatLabel {
  QString text = "present", name = "present", description = "present";
  bool hidden = false;
  void setText(QString s) { text = s; }
  void setAccessibleName(QString s) { name = s; }
  void setAccessibleDescription(QString s) { description = s; }
  void hide() { hidden = true; }
};
int main() {
  FlatLabel first, second, moreLabel;
  std::vector<gsl::not_null<FlatLabel *>> rows{&first, &second};
  const auto rowLabels = &rows;
  const auto more = &moreLabel;
"""
_SUFFIX = r"""
  clearRows();
  assert(rows.empty() && moreLabel.hidden);
  for (const auto *row : {&first, &second}) {
    assert(row->hidden && row->text.empty() && row->name.empty()
           && row->description.empty());
  }
  clearRows();
  assert(rows.empty() && moreLabel.hidden);
}
"""


def _run(args, directory, env, timeout):
    return subprocess.run(
        [str(arg) for arg in args], cwd=directory, env=env,
        capture_output=True, check=False, timeout=timeout,
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
    )


def _sha(data):
    return hashlib.sha256(data).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--gsl-include", type=Path, required=True)
    parser.add_argument("--gcc", type=Path, required=True)
    args = parser.parse_args()
    source = args.source.resolve(strict=True).read_bytes()
    text = source.decode("utf-8").replace("\r\n", "\n")
    matches = re.findall(
        r"const auto clearRows = \[=\] \{.*?\};(?=\n\s*const auto hide = \[=\])",
        text, flags=re.DOTALL,
    )
    if len(matches) != 1 or matches[0].count(_CORRECT) != 1:
        raise SystemExit("Expected exactly one corrected cleanup loop")
    gcc = args.gcc.resolve(strict=True)
    gsl = args.gsl_include.resolve(strict=True)
    if not (gsl / "gsl" / "pointers").is_file():
        raise SystemExit("Expected the local GSL include directory")
    env = os.environ.copy()
    env["LC_ALL"] = "C"
    env["PATH"] = str(gcc.parent) + os.pathsep + env.get("PATH", "")
    cases = []
    with tempfile.TemporaryDirectory(prefix="gift-row-check-") as temp:
        directory = Path(temp)
        for name, body in (("old", matches[0].replace(_CORRECT, _OLD)),
                           ("fixed", matches[0])):
            code = (_PREFIX + body + _SUFFIX).encode("utf-8")
            (directory / "check.cpp").write_bytes(code)
            executable = directory / ("check.exe" if os.name == "nt" else "check")
            compiled = _run(
                [gcc, "-std=c++20", "-Wall", "-Wextra",
                 "-Werror=range-loop-construct", "-O0", "-I", gsl,
                 "check.cpp", "-o", executable.name], directory, env, 90,
            )
            diagnostics = compiled.stdout + compiled.stderr
            if name == "old":
                if (compiled.returncode == 0
                        or b"range-loop-construct" not in diagnostics
                        or b"creates a copy" not in diagnostics):
                    raise SystemExit("Expected original GCC range-loop diagnostic")
            else:
                if compiled.returncode != 0:
                    raise SystemExit(diagnostics.decode("utf-8", errors="replace"))
                result = _run([executable], directory, env, 15)
                if result.returncode != 0:
                    raise SystemExit("Cleanup assertions failed")
            cases.append({
                "case": name, "inputSha256": _sha(code),
                "compileExit": compiled.returncode,
                "cleanupAssertionsPassed": name == "fixed",
            })
    print(json.dumps({
        "status": "passed", "sourceSha256": _sha(source),
        "pythonVersion": sys.version.split()[0],
        "pythonSha256": _sha(Path(sys.executable).read_bytes()),
        "cases": cases, "scope": "extracted lambda; synthetic label doubles",
    }, separators=(",", ":")))


if __name__ == "__main__":
    main()
