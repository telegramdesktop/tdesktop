import re
import subprocess
import sys
from pathlib import Path


PREFIX = "[git-hook] "
HOOK_PATHS = (":(top)tools/rules/", ":(top)tools/clangtidy/compile_db.py")


def validate(message):
    contents = message.read_text(encoding="utf-8")
    if re.search(r"\bfolders?\b", contents, re.IGNORECASE):
        print("commit-msg: Are you sure this change is about folders and "
            "not chat filters? If it is about chat filters, rephrase the "
            "commit message to use 'chat filter' or 'chat filters'.",
            file=sys.stderr)
    if re.search(r"\bavatar\b", contents, re.IGNORECASE):
        print("commit-msg: use 'userpic' instead of 'avatar' in the commit message.",
            file=sys.stderr)
        return 1
    result = subprocess.run(["git", "diff", "--cached", "--quiet",
        "--no-ext-diff", "--no-textconv", "--no-renames", "--", *HOOK_PATHS])
    if result.returncode != 1:
        return result.returncode
    if contents.startswith(PREFIX):
        return 0
    print("commit-msg: subject must start with [git-hook] followed by a "
        "space when the commit changes Git hook files.", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(validate(Path(sys.argv[1])))
