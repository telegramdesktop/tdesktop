"""Diff-time checks: the ratchet a change must pass, and move-only proof.

The ratchet compares a change with its own base, so it needs no stored
baseline: oversized files may not grow beyond a small fix, new files may not start oversized,
a new include may not cross a target boundary, a header may not get much
heavier to rebuild, added code may not repeat code that already exists, a
removed definition may not leave mentions behind, and a removed use may not
leave a definition nothing uses."""
from collections import Counter, namedtuple
from pathlib import Path
import re
import subprocess

import clones
import cmake_model
import cpp_text
import harness
import includes
import metrics
from report import LIMITS, file_limit
from sources import LANG_FILE, LIB_PREFIX, git, wanted


HUNK = re.compile(r'^@@ -(\d+)(?:,\d+)? \+(\d+)(?:,\d+)? @@')
SCAFFOLDING = re.compile(
    r'^(#include .*|#pragma once|namespace [\w:]+ \{|\} // namespace.*|'
    r'namespace \{|\{|\}|\};|(class|struct) \w+;|public:|private:|protected:|'
    r'using [\w:]+ = [\w:<>, *&]+;|using namespace [\w:]+;|'
    r'[\w/.-]+\.(cpp|h|mm|style|cmake)|'
    r'This file is part of.*|the official desktop application.*|'
    r'For license and copyright.*|https://github.com/.*LEGAL|/\*|\*/|)$')
BUILD_SHARE = 0.002
GROWTH_TOLERANCE = 20
GITLINK_MODE = '160000'
PREFIXES = re.compile(r'^(\[\[nodiscard\]\] |static |inline )+')
DEFAULTS = re.compile(r'([\w>*&] [*&]?\w+) = [^,(){}]+(?=[,)])')
CONTROL = ('if ', 'for ', 'while ', 'switch ', 'return ', '} else')
DECLARATION = re.compile(r'^(?!return )[\w:<>*&\[\], ]+ [*&]?~?\w+\(')
NOT_TYPE = r'(?!(?:return|co_return|else|case|throw|new|delete|co_await|not|and|or)\b)'
TOKEN = re.compile(r"\.?[0-9](?:[eEpP][+-]|[\w.]|'\w)*|([A-Za-z_]\w*)")
TYPE_BEFORE = re.compile(r'(?:\[\[\w+\]\]|<>|::|[\w\s])*[*&]*')
CODE_WORDS = frozenset('''
    auto bool break case catch char class const constexpr continue default
    delete double else enum explicit false float for friend if inline int long
    mutable namespace new noexcept nullptr operator override private protected
    public return short signed sizeof static struct switch template this throw
    true try typedef typename union unsigned using virtual void volatile while
    final int64 uint64 int32 uint32 float64 QString const_cast static_cast
    reinterpret_cast dynamic_cast std base not_null crl rpl
'''.split())


def code_path(path):
    return wanted(path) and path.endswith(
        cpp_text.EXTENSIONS_TU + cpp_text.EXTENSIONS_HEADER)


def tracked_path(path):
    """Code plus the files that define what code names: styles and keys."""
    return code_path(path) or (wanted(path) and path.endswith('.style')) or path == LANG_FILE


# Where a change lives and how to ask Git about it: the superproject, or one
# changed `Telegram/lib_*` submodule, whose paths get `prefix` prepended.
Side = namedtuple('Side', 'repo base scope prefix')


def untracked(repo, scope='Telegram', prefix=''):
    raw = git(repo, 'ls-files', '--others', '--exclude-standard', '--',
              scope).decode('utf-8', 'replace')
    return [prefix + path for path in raw.splitlines() if tracked_path(prefix + path)]


def unread_reason(checkout, pin, staged):
    """Why `check` cannot read a changed submodule, or None. `git -C` in a
    folder without `.git` would answer for the superproject instead."""
    if staged:
        return '--staged sees only its pin; check without --staged'
    if not (checkout / '.git').exists():
        return 'it has no checkout here'
    if pin:
        try:
            git(checkout, 'cat-file', '-e', pin + '^{commit}')
        except subprocess.CalledProcessError:
            return f'its base pin {pin[:10]} is unavailable locally'
    return None


def changed_submodules(repo, base, staged):
    """(root, base pin or None, unread reason or None) of each top-level
    `Telegram/lib_*` gitlink that differs from `base`, as `sources.from_ref()`
    selects them; `--ignore-submodules=none` also lists one whose only change
    is an untracked file, which a plain diff leaves out."""
    args = ['diff', '--raw', '--no-abbrev', '--no-renames', '--ignore-submodules=none']
    args += ['--cached', base] if staged else [base]
    raw = git(repo, *args, '--', LIB_PREFIX + '*').decode('utf-8', 'replace')
    result = []
    for line in raw.splitlines():
        meta, _, root = line.partition('\t')
        old_mode, new_mode, old_oid = meta[1:].split()[:3]
        if GITLINK_MODE in (old_mode, new_mode) and root.count('/') == 1:
            pin = old_oid if old_mode == GITLINK_MODE else None
            result.append((root, pin, unread_reason(Path(repo) / root, pin, staged)))
    return result


def sides(repo, base, staged):
    """The superproject, then each changed submodule `check` can read, with
    the commit its working tree is compared with: its pin at `base`, or the
    empty tree when the change adds it, so that all of its files are new."""
    result = [Side(repo, base, 'Telegram', '')]
    for root, pin, reason in changed_submodules(repo, base, staged):
        if reason is None:
            checkout = Path(repo) / root
            start = pin or git(checkout, 'hash-object', '-t', 'tree', '--stdin',
                               data=b'').decode().strip()
            result.append(Side(checkout, start, '.', root + '/'))
    return result


def located(repo, base, path):
    """(repo, commit, path) to ask Git for `path` at `base`: a file inside a
    checked out `Telegram/lib_*` gitlink lives in that submodule at its pin."""
    parts = path.split('/', 2)
    if path.startswith(LIB_PREFIX) and len(parts) == 3:
        root = '/'.join(parts[:2])
        checkout = Path(repo) / root
        if (checkout / '.git').exists():
            fields = git(repo, 'ls-tree', base, '--', root).decode().split()
            if fields[1:2] == ['commit']:
                return checkout, fields[2], parts[2]
    return repo, base, path


def changed(repo, base, staged):
    """(status letter, path) of changed code, style and language files;
    without `staged`, untracked files count as added, so a change is seen
    before its commit."""
    result = []
    for side in sides(repo, base, staged):
        args = ['diff', '--name-status', '--no-renames']
        args += ['--cached', side.base] if staged else [side.base]
        raw = git(side.repo, *args, '--', side.scope).decode('utf-8', 'replace')
        for line in raw.splitlines():
            status, _, path = line.partition('\t')
            path = side.prefix + path
            if tracked_path(path):
                result.append((status[0], path))
        if not staged:
            result += [('A', path) for path in untracked(side.repo, side.scope, side.prefix)]
    return result


def diff_lines(repo, base, staged):
    """{path: (removed lines, added lines)} over the changed files; each
    removed line is (its number in the base, its text)."""
    result = {}
    for side in sides(repo, base, staged):
        args = ['diff', '-U0', '--no-color', '--no-renames']
        args += ['--cached', side.base] if staged else [side.base]
        raw = git(side.repo, *args, '--', side.scope).decode('utf-8', 'replace')
        path = None
        number = 0
        for line in raw.splitlines():
            if line.startswith('--- '):
                path = side.prefix + line[6:] if line.startswith('--- a/') else None
                continue
            if line.startswith('+++ '):
                path = side.prefix + line[6:] if line.startswith('+++ b/') else path
                continue
            hunk = HUNK.match(line)
            if hunk:
                number = int(hunk.group(1))
                continue
            if not path or not tracked_path(path) or not line or line[0] not in '+-':
                continue
            entry = result.setdefault(path, ([], []))
            if line[0] == '-':
                entry[0].append((number, line[1:]))
                number += 1
            else:
                entry[1].append(line[1:])
        if not staged:
            for path in untracked(side.repo, side.scope, side.prefix):
                text = (Path(repo) / path).read_text(encoding='utf-8', errors='replace')
                result[path] = ([], text.split('\n'))
    return result


def base_text(repo, base, path):
    repo, base, path = located(repo, base, path)
    try:
        return git(repo, 'show', f'{base}:{path}').decode('utf-8', 'replace')
    except subprocess.CalledProcessError:
        return None


def added_hunks(repo, base, staged, path):
    repo, base, path = located(repo, base, path)
    args = ['diff', '-U0', '--no-color']
    args += ['--cached', base] if staged else [base]
    raw = git(repo, *args, '--', path).decode('utf-8', 'replace')
    hunk = []
    number = 0
    for line in raw.splitlines():
        match = HUNK.match(line)
        if match:
            number = int(match.group(2))
            continue
        if line.startswith('+') and not line.startswith('+++'):
            hunk.append((number, line[1:]))
            number += 1
    return hunk


def check(tree, base='HEAD', staged=False, strict=False):
    """Returns (errors, warnings) as lists of strings."""
    errors = []
    warnings = [
        f'{root}: changed, but not read: {reason}.'
        for root, _, reason in changed_submodules(tree.repo, base, staged) if reason
    ]
    model = cmake_model.build(tree.files)
    graph = includes.IncludeGraph(tree, model)
    costs = None
    added_code = []
    crossings = []
    for status, path in changed(tree.repo, base, staged):
        if status == 'D' or not code_path(path):
            continue
        head = tree.files.get(path)
        if head is None:
            continue
        before = base_text(tree.repo, base, path)
        head_lines = head.count('\n') + 1
        limit = file_limit(path)
        if before is None:
            if head_lines > limit:
                errors.append(f'{path}: new file starts at {head_lines} lines (limit {limit}).')
        else:
            base_lines = before.count('\n') + 1
            if head_lines > limit and head_lines - base_lines > GROWTH_TOLERANCE:
                message = (f'{path}: grows {base_lines} -> {head_lines} lines while over '
                           f'the {limit}-line limit; put the new code in a new file.')
                (errors if strict else warnings).append(message)
            grown_classes(path, before, head, warnings)
        base_includes = set()
        if before is not None:
            base_includes = {
                graph.resolve(path, include)
                for _, include in cpp_text.includes(before)
            }
        source = model.target_of(path)
        fresh = []
        for number, target in graph.edges.get(path, ()):
            if target in base_includes:
                continue
            fresh.append(target)
            owner = model.crossed(source, target)
            if owner:
                crossings.append((path, number, target, source, owner))
        if fresh and cpp_text.is_header(path):
            if costs is None:
                costs = graph.costs()
            heavier(path, fresh, graph, costs, warnings)
        hunks = added_hunks(tree.repo, base, staged, path)
        if not hunks and before is None:
            hunks = list(enumerate(head.split('\n'), 1))
        added_code.append((path, hunks))
    if crossings:
        new = {(path, target) for path, _, target, _, _ in crossings}
        existing = {}
        for item in graph.layering():
            if (item['path'], item['include']) not in new:
                pair = (item['from'], item['to'])
                existing[pair] = existing.get(pair, 0) + 1
        for path, number, target, source, owner in crossings:
            count = existing.get((source, owner), 0)
            if count:
                warnings.append(
                    f'{path}:{number}: includes {target} of target {owner}, which '
                    f'{source} does not link ({count} such includes already exist).')
            else:
                errors.append(
                    f'{path}:{number}: includes {target} of target {owner}, '
                    f'which {source} does not link.')
    for copy in clones.copied_from(added_code, tree.files):
        message = (f'{copy["path"]}:{copy["start"]}-{copy["end"]}: repeats '
                   f'{copy["lines"]} lines of {copy["source"]["path"]}:'
                   f'{copy["source"]["start"]}; reuse or promote it instead.')
        (errors if strict else warnings).append(message)
    for name, places in stranded(tree, base, staged):
        where = ', '.join(f'{path}:{number}' for path, number in places[:5])
        more = f' and {len(places) - 5} more' if len(places) > 5 else ''
        warnings.append(
            f'{name}: definition removed but still mentioned at {where}{more}; '
            f'remove what is left, or keep it if code this host does not '
            f'compile calls it.')
    for name, places in orphaned(tree, base, staged):
        where = ', '.join(f'{path}:{number}' for path, number in places[:5])
        warnings.append(
            f'{name}: the change removed its last use; only its definition '
            f'remains at {where}; remove it too.')
    return errors, warnings


CLASS_HEAD = re.compile(
    r'^(?:template\s*<.*>\s*)?(?:class|struct|union|enum(?:\s+class)?)\s+'
    r'(?:\[\[[^\]]*\]\]\s*)?([\w:]+)')
STYLE_DEFINITION = re.compile(r'^(\w+)\s*:', re.M)
LANG_DEFINITION = re.compile(r'^"(\w+?)(?:#\w+)?"\s*=', re.M)


def definitions(text, path=''):
    """(short name, qualifier or None) of column-0 functions and classes, of
    top-level styles in a `.style` file, or of keys in the language file."""
    if path == LANG_FILE:
        return {(name, None) for name in LANG_DEFINITION.findall(text)}
    if path.endswith('.style'):
        return {(name, None) for name in STYLE_DEFINITION.findall(text)}
    result = set()
    for item in cpp_text.functions(text):
        parts = item.name.split('::')
        result.add((parts[-1], parts[-2] if len(parts) > 1 else None))
    return result | {(item.name, None) for item in cpp_text.classes(text)}


def without_comments(line):
    """`line` without its `//` comment. A `//` inside a literal, as in a web
    address, hides the rest of that literal and the text of the later ones,
    but not the code after it."""
    cut = line.find('//')
    if cut < 0:
        return line

    def code(match):
        literal = match[0]
        if literal.startswith(('//', '/*')):
            return ''
        if match.end() <= cut:
            return literal
        return line[match.start():cut] + literal[-1]

    return harness.NON_CODE.sub(code, line)


def mention_line(path, line):
    """The part of `line` that can name something: all but its `//` comment,
    or in the language file only the key, because the rest is prose."""
    if path != LANG_FILE:
        return without_comments(line)
    key = LANG_DEFINITION.match(line)
    return f'"{key[1]}" =' if key else ''


def mention_lines(path, text):
    """`mention_line()` of every line, block comments blanked too, numbering
    preserved. A text of the language file may hold a `/*`."""
    lines = text.split('\n') if path == LANG_FILE else cpp_text.code_lines(text)
    return [mention_line(path, line) for line in lines]


def identifiers(text):
    """Names in `text`, in order; letters inside a numeric literal such as
    `1e-4`, `0x1F`, `10ull` or `0.5f` belong to the number."""
    return [name for name in TOKEN.findall(text) if name]


def else_branch(lines, index):
    """Whether lines[index] is a ternary's else-branch `: value`. REVIEW.md
    starts continuation lines with their operator, so walking back over blank
    and deeper lines, and over lines of the same depth that start with other
    punctuation (a closing bracket, an operator, a string), reaches the
    `? value` line of the same depth; a constructor initializer reaches its
    signature, which starts with a name, instead."""
    line = lines[index]
    if not line.lstrip().startswith(':'):
        return False
    depth = len(line) - len(line.lstrip())
    for above in reversed(lines[:index]):
        code = above.strip()
        level = len(above) - len(above.lstrip())
        if not code or level > depth:
            continue
        if level < depth:
            return False
        if code[0] == '?':
            return True
        if code[0] == '_' or code[0].isalnum():
            return False
    return False


def defines(path, line, name, branch=False):
    """Whether this mention of `name` declares or defines it rather than
    using it: its key in the language file, its entry in a `.style` file, or
    a declaration, definition or constructor initializer in code. A `branch`
    line is a ternary's else-branch (see `else_branch()`), whose leading
    `: Name(` calls Name instead of initializing it."""
    escaped = re.escape(name)
    if path == LANG_FILE:
        return re.match(r'\s*"' + escaped + r'(?:#\w+)?"\s*=', line) is not None
    if path.endswith('.style'):
        return re.match(r'\s*' + escaped + r'\s*:', line) is not None
    before, *after = re.split(r'\b' + escaped + r'\b', line)
    before = cpp_text.plain_templates(before)
    if len(after) == 1 and TYPE_BEFORE.fullmatch(before):
        line = before + name + after[0]
    stripped = line.strip()
    if re.match(r'[,:]\s*' + escaped + r'\s*[({]', stripped):
        return not branch
    if not line[:1].isspace():
        head = CLASS_HEAD.match(line)
        if head:
            return head.group(1).split('::')[-1] == name
        if '(' in line.split('=')[0]:
            declared = cpp_text.definition_name(line)
            return declared is not None and declared.split('::')[-1] == name
        return metrics.declares(line, re.compile(r'\b' + escaped + r'\b'))
    typed = (r'^' + NOT_TYPE + r'(?:\[\[nodiscard\]\]\s*)?'
             r'(?:(?:static|virtual|inline|explicit|constexpr|mutable|const)\s+)*'
             r'[\w:<>*&,\[\] ]+\s[*&]?')
    if re.match(typed + escaped + r'\(', stripped):
        return True
    return re.match(
        typed + escaped + r'(?:\s*=\s*[^;]*|\s*\{[^;]*\}|\[[^\]]*\])?;$',
        stripped) is not None


def orphaned(tree, base, staged):
    """Names the removed lines used whose only remaining mentions in the tree
    are their own definitions or declarations: a function, field, class,
    style or language key the change left without a user."""
    removed = Counter()
    added = Counter()
    used = set()
    for path, (minus, plus) in diff_lines(tree.repo, base, staged).items():
        before = None
        for number, line in minus:
            line = mention_line(path, line)
            names = set(identifiers(line))
            removed.update(names)
            branch = False
            if line.lstrip().startswith(':'):
                before = before or mention_lines(path, base_text(tree.repo, base, path))
                branch = else_branch(before, number - 1)
            used |= {name for name in names if not defines(path, line, name, branch)}
        for line in plus:
            added.update(identifiers(mention_line(path, line)))
    candidates = {
        name for name, count in removed.items()
        if count > added.get(name, 0) and name in used and len(name) >= 4
        and name not in CODE_WORDS and not metrics.UNUSED_EXEMPT.search(name)
    }
    if not candidates:
        return []
    files = {}
    for path, text in tree.files.items():
        if not tracked_path(path):
            continue
        for name in set(identifiers(text)) & candidates:
            files.setdefault(name, []).append(path)
    result = []
    for name in sorted(candidates):
        paths = files.get(name, [])
        if not paths or len(paths) > 3:
            continue
        pattern = re.compile(r'\b' + re.escape(name) + r'\b')
        places = []
        for path in paths:
            lines = mention_lines(path, tree.files[path])
            for number, line in enumerate(lines, 1):
                if not pattern.search(line):
                    continue
                branch = else_branch(lines, number - 1)
                if not defines(path, line, name, branch) or 'override' in line:
                    places = None
                    break
                places.append((path, number))
            if places is None:
                break
        if places:
            result.append((name, places))
    return result


def platform_only(path):
    name = path.rsplit('/', 1)[-1]
    return ('/platform/' in path or path.endswith('.mm')
            or any(f'_{os}.' in name or name.startswith(f'{os}_')
                   for os in ('win', 'mac', 'linux')))


TYPE_HEAD = re.compile(
    r'(?<!// )\b(?:(?:namespace|enum|class|struct|union|using|concept)\b[^;{>]*'
    r'|typedef\b[^;]*)')
NAMESPACE = re.compile(
    r'(?<!// )\bnamespace\b((?:/\*(?s:.*?)\*/|//.*|"[^"\n]*"|(?!\bnamespace\b)[^;{])*)')


def enum_mentions(tree, gone, name, places):
    """Counter of the `places` of a removed free function's `name` that can
    only name an enum: where C++ takes a type and never a function, and
    `Enum::name` when `Enum` lists it and names no namespace in the tree or
    in `gone`, the base texts of the changed files. Words on a line with
    `define` may be macros and prove nothing; `namespace` there refuses every
    `Enum::name`. Lines with a literal, of a directive or closing a block
    comment never count."""
    name = re.escape(name)
    texts = {}
    for path in {path for path, _ in places if code_path(path)}:
        text = tree.files[path]
        lines = text.split('\n')
        if not re.search(r'R"[^\s()\\]*\(', text):
            texts[path] = '\n'.join(
                '(' if re.search(r"""^\s*#|["']""", line) or '*/' in whole
                or above.rstrip().endswith('\\') else line.rstrip()
                for line, whole, above in zip(mention_lines(path, text), lines, [''] + lines))
    tag = rf'\benum class {name}\b'
    listed = (rf'\benum class (\w+)(?: : \w+)? \{{(?:[\w\s,]*,)?\s*({name})\s*'
              r'(?:,[\w\s,]*)?\}')
    tagged = any(re.search(tag, text) for text in texts.values())
    enums = [(path, enum) for path in texts for enum in re.finditer(listed, texts[path])]
    if not tagged and not enums:
        return Counter()
    macros, scopes = set(), set()
    for text in gone + [text for path, text in tree.files.items() if code_path(path)]:
        text = text.replace('\\\n', '')
        macros.update(identifiers(' '.join(re.findall(r'\bdefine\b.*', text))))
        scopes.update(identifiers(' '.join(NAMESPACE.findall(text))))
    enums = [(path, enum) for path, enum in enums if enum[1] not in scopes
             and macros.isdisjoint(['namespace'] + identifiers(enum[0]))]
    forms = [
        rf'(?<=;\n)[ \t]*((?:\w+::)+{name}) (\w+) = \1\(\);',
        tag,
        rf'\b{name}(?=::\w)',
        rf'\b{name}(?= ([a-z_]\w*)(?:[,);]| = |\(\) const))',
        rf'\b(?:static_cast<|using \w+ = )(?:\w+::)*{name}(?=[>;])',
    ] if tagged and name not in macros else []
    if enums:
        owners = '|'.join({enum[1] for _, enum in enums})
        forms.append(rf'(?:&[\s\w:(]*)?\b(?:{owners})::{name}\b(?![\s)]*[(<])')
    found = {(path, enum.start(2)) for path, enum in enums}
    for path in texts if forms else ():
        for form in re.finditer('|'.join(forms), texts[path]):
            if form[0][0] != '&' and macros.isdisjoint(form.groups()):
                found |= {(path, form.start() + word.start())
                          for word in re.finditer(rf'\b{name}\b', form[0])}
    return Counter((path, texts[path].count('\n', 0, offset) + 1) for path, offset in found)


MACRO = re.compile(
    r'(?=\bdefine\b(?:[ \t\v\f]|/\*(?:(?!\*/)(?s:.))*\*/)+(\w+)'
    r'((?:/\*(?s:.*?)\*/|[^\n])*))')


def local_mentions(tree, gone, name, places):
    """Places where a removed const method's name can only be a variable.
    Every base occurrence must be a plain const declarator. Macros can rewrite
    either form or provide an alternate spelling for a removed overload."""
    escaped = re.escape(name)
    word = re.compile(rf'\b{escaped}\b')
    declarator = re.compile(
        rf'[ \t]*\w+(?:::\w+)* (?:\w+::)*{escaped}\(\) const(?:;| \{{)')
    proof_words = set()
    for text in gone:
        for line in text.splitlines():
            count = len(word.findall(line))
            if count:
                if count != 1 or not declarator.fullmatch(line):
                    return Counter()
                proof_words.update(re.findall(r'\w+', line))
    if not proof_words:
        return Counter()

    local = re.compile(
        rf"""[ \t]+(?:(?:const )?auto {escaped} = [^;*/"'\\]+;"""
        rf'|\w+(?:\.|->)\w+\((?:[\w:.]+, )*{escaped}(?:, [\w:.]+)*\);)')
    found = {}
    for path in {path for path, _ in places if code_path(path)}:
        above = ''
        for number, line in enumerate(tree.files[path].split('\n'), 1):
            if local.fullmatch(line) and not above.rstrip().endswith('\\'):
                found[path, number] = set(re.findall(r'\w+', line))
            above = line
    if not found:
        return Counter()

    macros = set()
    for text in gone + [text for path, text in tree.files.items() if code_path(path)]:
        spliced = re.sub(r'\\[ \t\v\f\r]*\n', '', text)
        for macro, body in MACRO.findall(spliced):
            if word.search(body):
                return Counter()
            macros.add(macro)
    if not macros.isdisjoint(proof_words):
        return Counter()
    return Counter(place for place, words in found.items() if macros.isdisjoint(words))


def stranded(tree, base, staged):
    """Functions and classes whose definitions the change removed, with every
    remaining mention in the tree, when nothing defines the name any more.
    Platform files are scanned too, so this catches what a local build misses.
    A removed method counts only mentions in platform files and in files
    naming its class, because method names repeat across unrelated classes
    and locals. A removed method does not count `local_mentions()`, a removed
    free function `enum_mentions()`."""
    before = set()
    after = set()
    gone = []
    other = set()
    for status, path in changed(tree.repo, base, staged):
        old = base_text(tree.repo, base, path)
        if old is not None:
            before |= definitions(old, path)
            if code_path(path):
                gone.append(old)
                other.update(identifiers(' '.join(TYPE_HEAD.findall(old))))
                other |= {item.name for item in cpp_text.classes(old)}
            else:
                other |= {name for name, _ in definitions(old, path)}
        if status != 'D' and path in tree.files:
            after |= definitions(tree.files[path], path)
    kept = {name for name, _ in after}
    owners = {}
    for name, owner in before:
        if name not in kept:
            owners.setdefault(name, set()).add(owner)
    if not owners:
        return []
    pattern = re.compile(r'\b(' + '|'.join(map(re.escape, sorted(owners))) + r')\b')
    mentions = {}
    still_defined = set()
    for path, text in tree.files.items():
        if not tracked_path(path):
            continue
        if not pattern.search(text):
            continue
        still_defined |= {name for name, _ in definitions(text, path)} & owners.keys()
        relevant = {
            name for name, qualifiers in owners.items()
            if None in qualifiers or platform_only(path)
            or any(q in text for q in qualifiers)
        }
        for number, line in enumerate(mention_lines(path, text), 1):
            for match in pattern.finditer(line):
                if match.group(1) in relevant:
                    mentions.setdefault(match.group(1), []).append((path, number))
    for name in mentions.keys() - still_defined - other:
        if owners[name] == {None}:
            unrelated = enum_mentions(tree, gone, name, mentions[name])
        elif None not in owners[name]:
            unrelated = local_mentions(tree, gone, name, mentions[name])
        else:
            continue
        left = Counter(mentions[name]) - unrelated
        mentions[name] = list(left.elements())
    return sorted(
        (name, places) for name, places in mentions.items()
        if places and name not in still_defined)


def grown_classes(path, before, head, warnings):
    old = {c.name: c for c in cpp_text.classes(before)}
    for item in cpp_text.classes(head):
        prior = old.get(item.name)
        if (item.methods >= LIMITS['class_methods']
                and prior is not None and item.methods > prior.methods):
            warnings.append(
                f'{path}:{item.start}: class {item.name} grows to '
                f'{item.methods} methods; extract a collaborator instead.')


def heavier(path, fresh, graph, costs, warnings):
    reach = costs['reach'].get(path, 0)
    if not reach:
        return
    kept = {path}
    for _, target in graph.edges.get(path, ()):
        if target not in fresh:
            kept |= graph.closure(target)
    grown = set(kept)
    for target in fresh:
        grown |= graph.closure(target)
    added = sum(graph.tree.lines(p) for p in grown - kept)
    work = added * reach
    if work >= BUILD_SHARE * costs['total']:
        warnings.append(
            f'{path}: new includes add ~{added} header lines to {reach} units '
            f'(~{work / costs["total"]:.1%} of build work); forward-declare '
            f'or move the include into the .cpp.')


def moves(repo, base, head=None, staged=False):
    """Whether a change only moves code: every removed line reappears among
    added lines, every added line is a removed line or scaffolding, and
    inside a moved function the lines keep their order."""
    args = ['diff', '-U0', '--no-color', '--no-renames']
    if staged:
        args += ['--cached', base]
    elif head:
        args += [base, head]
    else:
        args += [base]
    raw = git(repo, *args, '--', 'Telegram').decode('utf-8', 'replace')
    removed = {}
    added = {}
    runs = {}
    blocks = []
    source = None
    block = None
    for line in raw.splitlines():
        if line.startswith('--- '):
            source = line[6:] if line.startswith('--- a/') else None
            continue
        if line.startswith('+++ '):
            continue
        if line.startswith('@@'):
            block = None
            continue
        if not line or line[0] not in '+-':
            continue
        text = comparable(line[1:])
        if line[0] == '-':
            removed[text] = removed.get(text, 0) + 1
            runs.setdefault(source, []).append(text)
        else:
            added[text] = added.get(text, 0) + 1
            if block is None:
                block = []
                blocks.append(block)
            block.append((line[1:], text))
    if not staged and not head:
        for path in untracked(repo):
            lines = (Path(repo) / path).read_text(
                encoding='utf-8', errors='replace').split('\n')
            block = [(line, comparable(line)) for line in lines]
            blocks.append(block)
            for _, text in block:
                added[text] = added.get(text, 0) + 1
    novel = []
    lost = []
    moved = 0
    for text, count in added.items():
        moved += min(count, removed.get(text, 0))
        extra = count - removed.get(text, 0)
        if extra > 0 and not SCAFFOLDING.match(text):
            novel.append((text, extra))
    for text, count in removed.items():
        extra = count - added.get(text, 0)
        if extra > 0 and not SCAFFOLDING.match(text):
            lost.append((text, extra))
    declarations = [
        (text, count) for text, count in novel if declaration_like(text)
    ]
    substantive = [item for item in novel if item not in declarations]
    positions = {}
    for name, run in runs.items():
        for index, text in enumerate(run):
            positions.setdefault(text, []).append((name, index))
    for block in blocks:
        text = out_of_order(block, positions)
        if text is not None:
            substantive.append(('order changed at: ' + text, 1))
    return {
        'moved_lines': moved,
        'novel_lines': sum(count for _, count in novel),
        'declaration_lines': sum(count for _, count in declarations),
        'substantive_novel': substantive,
        'lost': lost,
        'move_only': not substantive and not lost,
    }


def out_of_order(block, positions):
    """The first moved line of an added block that does not follow the
    previous one in its source. Only lines removed exactly once count, and a
    new source position may start only at a column-0 line or after a blank
    line or a closing brace, so whole functions and groups may be reordered
    but adjacent statements may not."""
    run = None
    at = -1
    previous = ''
    for raw, text in block:
        boundary = (not raw[:1].isspace() or not previous.strip()
                    or previous.strip() in ('}', '};'))
        previous = raw
        places = positions.get(text, ())
        if (len(places) != 1 or SCAFFOLDING.match(text)
                or (DECLARATION.match(text) and text.endswith(';'))):
            continue
        name, index = places[0]
        if run == name and index > at:
            at = index
            continue
        if run is not None and not boundary:
            return text
        run, at = name, index
    return None


def comparable(line):
    """A moved definition may shed `static`/`[[nodiscard]]` and default
    arguments to its new declaration; compare without them."""
    text = ' '.join(line.split())
    text = PREFIXES.sub('', text)
    if (text.endswith((') {', ')', ',', ');', ') const {', ') const;'))
            and not text.startswith(CONTROL)):
        text = DEFAULTS.sub(r'\1', text)
    return text


def declaration_like(text):
    return (text.endswith((';', ',', '(')) and '{' not in text
            and '=' not in text and not text.startswith('return'))
