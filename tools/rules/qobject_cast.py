#!/usr/bin/env python3
import re
import subprocess
import sys

from hook import LAW_FIXTURES, SOURCES, lexical_views, staged_changes


EXTENSIONS = SOURCES + (".cc", ".hh", ".hpp", ".hxx", ".ipp", ".inl", ".inc")
GUIDANCE = {
    "qobject_cast": "Pass the typed object explicitly.",
    "dynamic_cast": (
        "Improve the architecture. Move the operation to the owning type, "
        "expose it through an interface, or pass the typed dependency "
        "explicitly. Do not substitute an unchecked cast."),
}
CAST = re.compile(r"\b(?:" + "|".join(GUIDANCE) + r")\b")


def cpp_source(path):
    return path.lower().endswith(EXTENSIONS) and not path.startswith(LAW_FIXTURES)


def main():
    added, _, _ = staged_changes(cpp_source)
    failed = False
    for path, lines in added.items():
        if not cpp_source(path):
            continue
        candidates = [number for number, line in lines if CAST.search(line)]
        if not candidates:
            continue
        text = subprocess.check_output(["git", "cat-file", "blob", ":" + path],
            encoding="utf-8", errors="surrogateescape")
        _, code = lexical_views(text)
        masked = code.split("\n")
        for number in candidates:
            for cast in dict.fromkeys(CAST.findall(masked[number - 1])):
                print(f"{path}:{number}: New {cast} uses are forbidden. "
                    f"{GUIDANCE[cast]}", file=sys.stderr)
                failed = True
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
