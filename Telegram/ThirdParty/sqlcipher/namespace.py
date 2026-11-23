import re
import sys
from pathlib import Path


tokens = re.compile(
    r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|'
    r'\b(?:sqlite3\w*|sqlcipher\w*|xoshiro_next)\b',
    re.DOTALL,
)
source, destination = map(Path, sys.argv[1:])
destination.mkdir(parents=True, exist_ok=True)
for name in ("sqlite3.c", "sqlite3.h"):
    contents = (source / name).read_text(encoding="utf-8")
    transformed = tokens.sub(
        lambda match: ("tdesktop_" if match[0][0].isalpha() else "") + match[0],
        contents,
    )
    (destination / name).write_text(transformed, encoding="utf-8")
