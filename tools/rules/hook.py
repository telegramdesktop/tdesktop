#!/usr/bin/env python3
"""Refuse what the house rules ban: as an edit hook, or --staged."""
import ast
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
SOURCES = (".cpp", ".h", ".mm", ".cxx")
TEXT_SUFFIXES = SOURCES + (".c", ".cc", ".hpp", ".m", ".cmake", ".txt",
    ".py", ".sh", ".bat", ".ps1", ".json", ".yaml", ".yml", ".toml",
    ".style", ".strings", ".tl", ".qrc", ".xml")
LICENSE = "This file is part of "
HARNESS = "/SourceFiles/test/"
PLATFORM_CPP = ("_win.cpp", "_mac.cpp", "_linux.cpp", "_posix.cpp",
    "_unix.cpp", "_freebsd.cpp", "_wayland.cpp", "_x11.cpp")
LAW_FIXTURES = "tools/rules/laws/fixtures/"
LANG_STRINGS = "Telegram/Resources/langs/lang.strings"
PLURAL_ENTRY = re.compile(
    r'\s*"(\w+#(?:zero|one|two|few|many|other))"\s*=\s*"((?:[^"\\]|\\.)*)"\s*;')
SQLCIPHER_GENERATED_HEADER = "Telegram/ThirdParty/sqlcipher/sqlite3.h"
URL = re.compile(r"https?://")
PLAIN_LINES = 2
CPP_TOKEN = re.compile(
    r'(?P<comment>//(?:[^\r\n]|(?<=\\)\r?\n)*|/\*[\s\S]*?(?:\*/|\Z))'
    r'|(?P<literal>R"(?P<delimiter>[^ ()\\\t\v\f\r\n]{0,16})'
    r'\([\s\S]*?\)(?P=delimiter)"'
    r'|"(?:[^"\\\r\n]|\\(?:\r\n|[\s\S]))*"'
    r"|'(?:[^'\\\r\n]|\\(?:\r\n|[\s\S]))*')"
    r"|\b\d[\w.]*(?:'[\w.]+)*")
QRECT_METHOD = re.compile(r"\b(?:bottomLeft|bottomRight|center|topRight)\b")
QT_TIMER = re.compile(r"\bQTimer\b")
QUOTED_INCLUDE = re.compile(r'\s*#\s*include\s*(?=\0)')
QT_TIMER_HEADER = re.compile(r'"(?:[^"\n]*/)?QTimer"')
QT_TIMER_DIAGNOSTIC = "QTimer is banned -- use base::Timer from base/timer.h."
LINUX_MACRO = re.compile(r"\bQ_OS_LINUX\b")
LINUX_SUGGESTION = (
    "Q_OS_LINUX excludes BSD and other Unix platforms. For all platforms"
    " except Windows and macOS, use #if !defined Q_OS_WIN && !defined Q_OS_MAC.")
INEFFECTIVE_HINT = re.compile(r"\bQt\s*::\s*(ImhDate|ImhTime)\b")
HINT_SUGGESTION = (
    "Use Qt::ImhDigitsOnly | Qt::ImhNoPredictiveText for numeric date and time"
    " fields. See .agents/shared/input-method-hints.md.")
STYLE_DURATION = re.compile(r"\b(\w*Duration)\s*:\s*[+-]?(?:\d+(?:\.\d*)?|\.\d+)\s*;")
STYLE_DURATION_SUGGESTION = (
    "Define animation durations as constexpr auto kName = crl::time(N);"
    " in the .cpp file's anonymous namespace.")
MIDDLE_DOT = "\u00B7"
MIDDLE_DOT_DIAGNOSTIC = (
    r"Replace literal U+00B7 with \u00B7 in C++ string or character literals."
    " In a raw string, concatenate an ordinary literal containing the escape.")
ALPHA_SETTER = re.compile(r"(?:[.]|->)\s*(setAlphaF?)\s*\(")
ALPHA_SUGGESTION = (
    "For a QColor copy, consider const auto tinted = anim::with_alpha(color, factor)."
    " It multiplies the existing alpha. Keep the setter if you need to replace"
    " the alpha or mutate the original color.")
ZERO_TIMER = re.compile(
    r"(?:[.]\s*|->\s*)call(?:Once|Each)"
    r"|\b(?:base\s*::\s*(?:call|fn)_delayed|QTimer\s*::\s*singleShot|startTimer)\b")
ZERO_INTEGER = r"0+(?:[uU](?:ll|LL|[lL])?|(?:ll|LL|[lL])[uU]?)?"
ZERO_TIMEOUT = re.compile(
    rf"\s*\(\s*(?:{ZERO_INTEGER}|0+ms|"
    rf"crl\s*::\s*time\s*(?:\{{\s*(?:{ZERO_INTEGER})?\s*\}}"
    rf"|\(\s*{ZERO_INTEGER}\s*\)))\s*[,)]")
ZERO_TIMER_DIAGNOSTIC = (
    "Replace the 0 ms timer with crl::on_main, Ui::PostponeCall, or InvokeQueued.")


def clang_source(path):
    return path.startswith("Telegram/SourceFiles/") and path.endswith((".cpp", ".h"))


def product_source(path):
    relative = path.replace("\\", "/").removeprefix(ROOT.replace("\\", "/") + "/")
    return (path.endswith(SOURCES)
        and relative != SQLCIPHER_GENERATED_HEADER
        and not relative.startswith(LAW_FIXTURES))


def banned():
    """Name and replacement of every entry in CustomFunctions."""
    with open(os.path.join(ROOT, ".clang-tidy"), encoding="utf-8") as stream:
        return re.findall(r"\^::(\w+)\$,([^,;]+),", stream.read())


def lexical_views(text):
    literals_masked, code_only, previous = [], [], 0
    for token in CPP_TOKEN.finditer(text):
        if token["literal"] is None and token["comment"] is None:
            continue
        start, end = token.span()
        gap = text[previous:start]
        fragment = token.group()
        if token["literal"] is not None:
            masked = re.sub(r"[^\r\n]", "\0", fragment)
            literals_masked.extend((gap, masked))
        else:
            masked = re.sub(r"[^\r\n]", " ", fragment)
            literals_masked.extend((gap, fragment))
        code_only.extend((gap, masked))
        previous = end
    suffix = text[previous:]
    return "".join(literals_masked) + suffix, "".join(code_only) + suffix


def uses_qtimer(line, code):
    include = QUOTED_INCLUDE.match(code)
    return QT_TIMER.search(code) or (
        include and QT_TIMER_HEADER.match(line, include.end()))


def first_changed_line(code, changed, start, end):
    first = code.count("\n", 0, start) + 1
    last = first + code.count("\n", start, end)
    return min(changed.intersection(range(first, last + 1)), default=None)


def zero_timer_lines(code, added_lines):
    changed = set(added_lines)
    for method in ZERO_TIMER.finditer(code):
        timeout = ZERO_TIMEOUT.match(code, method.end())
        if timeout is None:
            continue
        number = first_changed_line(code, changed, method.start(), timeout.end())
        if number:
            yield number


def comment_start(body):
    """Offset of the first comment marker outside literals, or -1."""
    found = [at for at in (body.find("//"), body.find("/*")) if at >= 0]
    return min(found) if found else -1


def comment_text(line):
    """What a moved comment keeps: its text, not the code beside it."""
    at = comment_start(lexical_views(line)[0])
    return line[at:].strip() if at >= 0 else line.strip()


def classify(body, inside):
    """("full" | "tail" | None, inside a /* */ block after this line)."""
    if inside:
        return "full", "*/" not in body
    at = comment_start(body)
    if at < 0:
        return None, False
    opens = body[at:].startswith("/*") and "*/" not in body[at + 2:]
    code = body[:at].strip()
    if code == "}" or code.startswith("#"):
        return None, opens  # a closer or directive may carry its label
    return ("tail" if code else "full"), opens


def blocks(numbered, syntax_lines):
    """Comment blocks as (line number, lines): runs of whole-line
    comments, and every trailing comment on its own."""
    out, run, first, previous, inside = [], [], 0, None, False
    for number, line in numbered:
        gap = previous is not None and number != previous + 1
        was = inside and not gap
        kind, inside = classify(syntax_lines[number - 1], was)
        if run and (gap or kind != "full"):
            out.append((first, run))
            run = []
        if kind == "full" or (kind == "tail" and inside):
            first = first if run else number
            run.append(line)
            if was and not inside:
                out.append((first, run))  # a closed /* */ ends its block
                run = []
        elif kind == "tail":
            out.append((number, [line]))
        previous = number
    if run:
        out.append((first, run))
    return out


def fault(block):
    """Why this comment block breaks the rule, or None."""
    if any(LICENSE in line for line in block):
        return None
    if any(URL.search(line) for line in block):
        return None
    return ("a comment is one line; longer only to carry a reference URL"
        if len(block) > 1 else None)


def written(payload):
    """The text this call put into the file, across all the edit shapes."""
    tool = payload.get("tool_input") or {}
    parts = [tool.get("new_string") or "", tool.get("content") or ""]
    parts += [edit.get("new_string") or ""
        for edit in tool.get("edits") or []]
    return "\n".join(parts)


def replaced(payload, path):
    """What was there before, so moved code is not read as freshly written."""
    tool = payload.get("tool_input") or {}
    parts = [tool.get("old_string") or ""]
    parts += [edit.get("old_string") or ""
        for edit in tool.get("edits") or []]
    if tool.get("content"):
        # Relative to the file, so a submodule answers for its own files.
        parts.append(subprocess.run(
            ["git", "show", "HEAD:./" + os.path.basename(path)],
            cwd=os.path.dirname(path) or ".", capture_output=True,
            text=True).stdout)
    return "\n".join(parts)


def check_edit(payload, path):
    text = written(payload)
    syntax, code = lexical_views(text)
    found = [(name, into) for name, into in banned()
        if re.search(r"\b" + name + r"\s*\(", code)]
    for name, into in found:
        print(f"{name} is banned in this repository -- write {into} instead.",
            file=sys.stderr)
    if MIDDLE_DOT in text:
        found.append(True)
        print(MIDDLE_DOT_DIAGNOSTIC, file=sys.stderr)
    if any(uses_qtimer(line, masked)
            for line, masked in zip(text.split("\n"), code.split("\n"))):
        found.append(True)
        print(QT_TIMER_DIAGNOSTIC, file=sys.stderr)
    was = replaced(payload, path)
    numbers = enumerate(text.split("\n"), 1)
    for _, block in ([] if HARNESS in path
            else blocks(numbers, syntax.split("\n"))):
        why = fault(block)
        if why and "\n".join(block) not in was:
            found.append(True)
            print(f"{len(block)}-line comment: {why}.", file=sys.stderr)
    if not found:
        return 0
    print(f"The rules live in .clang-tidy and AGENTS.md. Fix"
        f" {os.path.basename(path)} now, before anything else.",
        file=sys.stderr)
    return 2


def staged_changes(source=product_source):
    # No cwd: the hook answers for the repository it was invoked in.
    diff = subprocess.check_output([
        "git", "-c", "core.quotePath=true", "diff", "--cached", "-U0", "-M",
        "--no-color", "--no-ext-diff", "--no-textconv",
        "--src-prefix=a/", "--dst-prefix=b/", "--ignore-submodules=all",
    ], encoding="utf-8", errors="surrogateescape")
    path, number, added, dropped, in_hunk = "", 0, {}, set(), False
    deletion_lines = {}
    for line in diff.split("\n"):
        if line.startswith("diff --git "):
            path, in_hunk = "", False
        elif not in_hunk and line.startswith("+++ "):
            name = line[4:].rstrip("\t")
            if name.startswith('"'):
                name = os.fsdecode(ast.literal_eval("b" + name))
            path = name[2:] if name.startswith("b/") else ""
        elif line.startswith("@@"):
            in_hunk = True
            start, count = re.search(r"\+(\d+)(?:,(\d+))?", line).groups()
            number = int(start) - 1
            if source(path) and count == "0":
                deletion_lines.setdefault(path, set()).update(
                    (max(1, int(start)), int(start) + 1))
        elif in_hunk and line.startswith("-"):
            dropped.add(comment_text(line[1:]))
        elif in_hunk and line.startswith(" "):
            number += 1
        elif in_hunk and line.startswith("+"):
            number += 1
            if source(path) or path.endswith(".style") or path == LANG_STRINGS:
                added.setdefault(path, []).append((number, line[1:]))
    return added, dropped, deletion_lines


def staged_text_paths():
    changes = subprocess.check_output([
        "git", "diff", "--cached", "--numstat", "-z", "--diff-filter=AMT",
        "--no-renames", "--no-ext-diff", "--no-textconv", "--ignore-submodules=all",
    ])
    for entry in changes.split(b"\0")[:-1]:
        added, _, name = entry.split(b"\t", 2)
        path = os.fsdecode(name)
        if added != b"-" or path.endswith(TEXT_SUFFIXES):
            yield path


def unpaired_staged_sources():
    changes = subprocess.check_output([
        "git", "diff", "--cached", "--name-status", "-z", "--diff-filter=AD",
        "--no-renames", "--ignore-submodules=all",
    ]).split(b"\0")
    candidates = set()
    for status, name in zip(changes[::2], changes[1::2]):
        path = os.fsdecode(name)
        if status == b"A" and path.endswith(".cpp"):
            candidates.add(path)
        elif status == b"D" and path.endswith(".h"):
            candidates.add(path[:-2] + ".cpp")
    candidates = {path for path in candidates if product_source(path)
        and not path.startswith("Telegram/SourceFiles/tests/test_")
        and not path.endswith(PLATFORM_CPP) and "/platform/" not in "/" + path}
    if not candidates:
        return []
    indexed = set(os.fsdecode(subprocess.check_output([
        "git", "ls-files", "--cached", "-z",
    ])).split("\0"))
    return sorted(path for path in candidates
        if path in indexed and path[:-4] + ".h" not in indexed)


def staged():
    try:
        unpaired = unpaired_staged_sources()
        if unpaired:
            for path in unpaired:
                print(f"{path}: Stage the matching header {path[:-4]}.h.",
                    file=sys.stderr)
            return 1
        added, dropped, deletion_lines = staged_changes()
        paths = list(staged_text_paths())
    except subprocess.CalledProcessError as error:
        return error.returncode
    for path in deletion_lines:
        added.setdefault(path, [])
    if any(product_source(path) for path in added):
        try:
            from cpp_layout import MAX_COLUMNS, TAB_WIDTH, layout_errors, line_width
        except ImportError:
            requirements = os.path.join(HERE, "requirements.txt")
            print(f'Install the C++ parser with: python3 -m pip install -r'
                f' "{requirements}"', file=sys.stderr)
            return 1
    plain, bad = 0, 0
    clang_sources = {}
    geometry_sources = {}
    for path in paths:
        blob = subprocess.run(["git", "cat-file", "blob", ":" + path], stdout=subprocess.PIPE)
        if blob.returncode:
            return blob.returncode
        try:
            text = blob.stdout.decode("utf-8")
        except UnicodeDecodeError:
            text = None
        if text is None or text.startswith("\ufeff") or "\0" in text:
            print(f"{path}: Save as UTF-8 without BOM.", file=sys.stderr)
            bad += 1
            continue
        if path not in added:
            continue
        lines = added[path]
        syntax, code = lexical_views(text)
        added_lines = [number for number, _ in lines]
        if path.endswith(".style"):
            changed = set(added_lines)
            for match in STYLE_DURATION.finditer(code):
                number = first_changed_line(code, changed, *match.span())
                if number:
                    print(f"{path}:{number}: warning: {match[1]}."
                        f" {STYLE_DURATION_SUGGESTION}", file=sys.stderr)
            continue
        code_lines = code.split("\n")
        if path == LANG_STRINGS:
            for number, line in lines:
                if not code_lines[number - 1].strip():
                    continue
                entry = PLURAL_ENTRY.match(line)
                if entry and "{count}" not in entry[2]:
                    print(f"{path}:{number}: warning: {entry[1]} is missing {{count}}."
                        " Use a separate non-plural key for exactly 1.", file=sys.stderr)
            continue
        if path.startswith("Telegram/SourceFiles/"):
            candidates = {number for number in added_lines
                if QRECT_METHOD.search(code_lines[number - 1])}
            if candidates:
                geometry_sources[path] = (candidates, blob.stdout)
        deleted = deletion_lines.get(path, ())
        if clang_source(path):
            clang_sources[path] = (set(added_lines).union(deleted), blob.stdout)
        warnings = set()
        errors = layout_errors(blob.stdout, added_lines, path, deleted, warnings=warnings)
        for number, message in sorted(set(errors)):
            print(f"{path}:{number}: {message}", file=sys.stderr)
            bad += 1
        for number, message in sorted(warnings):
            print(f"{path}:{number}: warning: {message}", file=sys.stderr)
        for number in zero_timer_lines(code, added_lines):
            print(f"{path}:{number}: {ZERO_TIMER_DIAGNOSTIC}", file=sys.stderr)
            bad += 1
        changed = set(added_lines)
        for hint in INEFFECTIVE_HINT.finditer(code):
            number = first_changed_line(code, changed, *hint.span())
            if number:
                print(f"{path}:{number}: warning: Qt::{hint[1]} has no effect."
                    f" {HINT_SUGGESTION}", file=sys.stderr)
        for setter in ALPHA_SETTER.finditer(code):
            number = code.count("\n", 0, setter.start(1)) + 1
            if number in changed:
                print(f"{path}:{number}: warning: {setter[1]}()."
                    f" {ALPHA_SUGGESTION}", file=sys.stderr)
        for number, line in lines:
            if MIDDLE_DOT in line:
                print(f"{path}:{number}: {MIDDLE_DOT_DIAGNOSTIC}", file=sys.stderr)
                bad += 1
            if uses_qtimer(line, code_lines[number - 1]):
                print(f"{path}:{number}: {QT_TIMER_DIAGNOSTIC}", file=sys.stderr)
                bad += 1
            if LINUX_MACRO.search(code_lines[number - 1]):
                print(f"{path}:{number}: warning: {LINUX_SUGGESTION}", file=sys.stderr)
            width = line_width(line)
            if width > MAX_COLUMNS:
                print(f"{path}:{number}: {width} columns (limit {MAX_COLUMNS},"
                    f" tab width {TAB_WIDTH}). Wrap the line.", file=sys.stderr)
                bad += 1
        for name, into in banned():
            for number in added_lines:
                if re.search(r"\b" + name + r"\s*\(", code_lines[number - 1]):
                    print(f"{path}:{number}: {name} is banned -- write"
                        f" {into} instead.", file=sys.stderr)
                    bad += 1
        for number, block in ([] if HARNESS in "/" + path
                else blocks(lines, syntax.split("\n"))):
            if any(LICENSE in one for one in block):
                continue
            if all(comment_text(one) in dropped for one in block):
                continue
            why = fault(block)
            if why:
                print(f"{path}:{number}: {why}.", file=sys.stderr)
                bad += 1
            elif len(block) == 1:
                plain += 1
    if plain > PLAIN_LINES:
        print(f"this commit adds {plain} comment lines; {PLAIN_LINES} is the"
            " budget.", file=sys.stderr)
        bad += 1
    if bad:
        return 1
    from clang_style import check_staged
    return check_staged(clang_sources, geometry_sources)


def main():
    if "--staged" in sys.argv:
        return staged()
    try:
        payload = json.load(sys.stdin)
    except (ValueError, OSError):
        return 0
    path = ((payload.get("tool_response") or {}).get("filePath")
        or (payload.get("tool_input") or {}).get("file_path") or "")
    return check_edit(payload, path) if product_source(path) else 0


if __name__ == "__main__":
    sys.exit(main())
