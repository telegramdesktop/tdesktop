#!/usr/bin/env python3
"""Plan how project branches move onto rebuilt layer branches.

Run from the repository root after the local layer branches are rebuilt
and before they are pushed, so <remote>/layer<N> still names the old tip.

For every project branch in replay order it prints the old tip, what the
branch goes onto (a layer branch or its parent project branch) and the
commits to cherry-pick, oldest first. Copies of the old layer commits, and
commits the base already has, are left out.
"""

import argparse
import pathlib
import re
import subprocess
import sys

SKIP_EXACT = {'HEAD', 'alpha', 'dev', 'private-canary'}
SKIP_PREFIXES = ('wip/', 'backup/')
LAYER_BRANCH = re.compile(r'^layer\d+$')
SCHEME = 'Telegram/SourceFiles/mtproto/scheme/api.tl'
ENTRY = re.compile(r'^([A-Za-z_][\w.]*)#[0-9a-f]+\b.*?=\s*([\w.<>]+)\s*;',
                   re.MULTILINE)


def git(*args, stdin=None):
    result = subprocess.run(
        ['git', *args],
        input=stdin,
        capture_output=True,
        text=True,
        encoding='utf-8',
        errors='replace')
    if result.returncode != 0:
        sys.exit(f'git {" ".join(args)} failed: {result.stderr.strip()}')
    return result.stdout


def lines(*args):
    return [line for line in git(*args).splitlines() if line]


def is_ancestor(a, b):
    return subprocess.run(
        ['git', 'merge-base', '--is-ancestor', a, b],
        capture_output=True).returncode == 0


def patch_ids(commits):
    if not commits:
        return {}
    shown = git('show', '--no-color', '--format=commit %H', *commits)
    result = {}
    for line in git('patch-id', '--stable', stdin=shown).splitlines():
        patch, commit = line.split()
        result[commit] = patch
    return result


def subject(commit):
    return git('log', '-1', '--format=%s', commit).strip()


def scheme_entries(ref):
    text = git('show', f'{ref}:{SCHEME}').replace('\r\n', '\n')
    return {m.group(1): m.group(0) for m in ENTRY.finditer(text)}


def tokens(name):
    # Generated identifiers of a TL name: constructors give MTP_x and
    # MTPDx, methods and types give MTPns_Name.
    flat = name.replace('.', '_')
    ns, _, last = name.rpartition('.')
    capital = last[:1].upper() + last[1:]
    return {
        f'MTP_{flat}',
        f'MTPD{flat}',
        f'MTP{ns.replace(".", "_")}_{capital}' if ns else f'MTP{capital}',
    }


def project_slugs(root):
    projects = root.parent / 'ai-tdesktop' / 'projects'
    if not projects.is_dir():
        return None
    return {p.name for p in projects.iterdir() if p.is_dir()}


def skip_reason(name, slugs):
    if name in SKIP_EXACT:
        return 'not a project branch'
    if name.startswith(SKIP_PREFIXES):
        return 'side branch'
    if LAYER_BRANCH.match(name):
        return 'layer branch'
    if name.startswith('ai-') and (slugs is None or name not in slugs):
        return 'checkout mirror'
    return None


def added_lines(commits):
    if not commits:
        return ''
    diff = git('show', '--no-color', '--format=', *commits, '--', '.',
               f':!{SCHEME}')
    return '\n'.join(l for l in diff.splitlines() if l.startswith('+'))


def used(names, text):
    found = set()
    for name in names:
        for token in tokens(name):
            if re.search(rf'\b{re.escape(token)}\b', text):
                found.add(name)
    return sorted(found)


def main():
    parser = argparse.ArgumentParser(
        description='Plan the project branch moves for a layer update.')
    parser.add_argument('--layer', type=int, required=True)
    parser.add_argument(
        '--next',
        action='store_true',
        help='the local branch layer<N+1> exists and takes moved features')
    parser.add_argument('--base', default='alpha')
    parser.add_argument('--remote', default='private')
    parser.add_argument(
        '--also',
        nargs='*',
        default=[],
        help='project branches to move that do not carry the layer yet')
    args = parser.parse_args()

    root = pathlib.Path(git('rev-parse', '--show-toplevel').strip())
    n = args.layer
    remote = args.remote
    layer = f'layer{n}'
    next_layer = f'layer{n + 1}'
    old_tip = git('rev-parse', f'{remote}/{layer}').strip()
    if is_ancestor(layer, f'{remote}/{layer}'):
        sys.exit(f'{remote}/{layer} already has the local {layer}; '
                 'plan before pushing the layer branches.')

    layer_subject = re.compile(
        r'^(Update API scheme (to|on) layer|'
        rf'Fix build after API scheme update to layer) ({n}|{n + 1})\.$')
    old_layer = lines('rev-list', '--no-merges', old_tip, '--not',
                      args.base)
    old_patches = set(patch_ids(old_layer).values())

    marker = f'Update API scheme to layer {n}.'
    marked = [
        c for c in lines('log', f'--remotes={remote}', '--not', args.base,
                         '--format=%H', '--fixed-strings', f'--grep={marker}')
        if subject(c) == marker]
    candidates = set()
    for commit in marked:
        for ref in lines('for-each-ref', '--format=%(refname:short)',
                         '--contains', commit, f'refs/remotes/{remote}'):
            candidates.add(ref[len(remote) + 1:])
    slugs = project_slugs(root)
    skipped = {}
    branches = []
    for name in sorted(candidates) + [b for b in args.also
                                      if b not in candidates]:
        reason = None if name in args.also else skip_reason(name, slugs)
        if reason:
            skipped[name] = reason
        else:
            branches.append(name)

    tips = {b: git('rev-parse', f'{remote}/{b}').strip() for b in branches}
    parents = {}
    for b in branches:
        below = [a for a in branches
                 if a != b and tips[a] != tips[b]
                 and is_ancestor(tips[a], tips[b])]
        if below:
            parents[b] = max(
                below,
                key=lambda a: int(git('rev-list', '--count', tips[a])))

    names_next = removed = changed = []
    if args.next:
        now = scheme_entries(layer)
        after = scheme_entries(next_layer)
        names_next = sorted(after.keys() - now.keys())
        changed = sorted(k for k in now.keys() & after.keys()
                         if now[k] != after[k])
    old_entries = scheme_entries(old_tip)
    now_all = scheme_entries(next_layer if args.next else layer)
    removed = sorted(old_entries.keys() - now_all.keys())

    plan = {}
    for b in branches:
        commits = lines('rev-list', '--reverse', '--no-merges',
                        '--right-only', '--cherry-pick',
                        f'{args.base}...{tips[b]}')
        merges = lines('rev-list', '--merges', tips[b], '--not', args.base)
        if b in parents:
            inherited = set(lines('rev-list', tips[parents[b]]))
            commits = [c for c in commits if c not in inherited]
        ids = patch_ids(commits)
        commits = [c for c in commits
                   if ids.get(c) not in old_patches
                   and not layer_subject.match(subject(c))]
        text = added_lines(commits)
        plan[b] = {
            'commits': commits,
            'merges': merges,
            'next': used(names_next, text),
            'changed': used(changed, text),
            'removed': used(removed, text),
        }

    def target(b):
        if b in parents:
            return parents[b]
        return next_layer if plan[b]['next'] else layer

    def layer_of(b):
        return layer_of(parents[b]) if b in parents else target(b)

    order = []
    while len(order) < len(branches):
        for b in branches:
            if b not in order and (b not in parents or parents[b] in order):
                order.append(b)

    print(f'Old {remote}/{layer}: {old_tip[:10]}; base: {args.base}')
    for b in order:
        p = plan[b]
        print(f'\n{b}: old {tips[b][:10]}, onto {target(b)} '
              f'(ends on {layer_of(b)}), {len(p["commits"])} commits')
        if p['merges']:
            print(f'  MERGES, replay by hand: {" ".join(p["merges"])}')
        if p['next']:
            print(f'  uses layer {n + 1} only: {", ".join(p["next"])}')
        if b in parents and plan[b]['next'] and layer_of(b) != next_layer:
            print(f'  CONFLICT: needs layer {n + 1} but its parent '
                  f'stays on {layer}')
        if p['changed']:
            print(f'  uses names changed in layer {n + 1}: '
                  f'{", ".join(p["changed"])}')
        if p['removed']:
            print(f'  USES REMOVED API: {", ".join(p["removed"])}')
        for c in p['commits']:
            print(f'  {c} {subject(c)}')
    for name, reason in sorted(skipped.items()):
        print(f'\nskipped {name}: {reason}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
